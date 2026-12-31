#!/usr/bin/env python3
# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""The first console test of "install directly", step by step, for a person at the console (in Portuguese).

  guided.py <PS5 address> <package.pkg>

It serves the package from this computer, asks the console to install it four times and writes everything to
one log file:
  1. the server goes quiet for 60 s halfway          does the install wait for it?
  2. the server stops for 60 s and starts again      does the install come back by itself?
  3. as 1, for 300 s
  4. the server refuses the rest of the file         which status word holds the error code (0x3C or 0xA0)?
"""
import argparse
from datetime import datetime
from pathlib import Path
import socket
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import content_id  # noqa: E402
import serve  # noqa: E402

HERE = Path(__file__).resolve().parent
MIB = 1024 * 1024


class Log:
    def __init__(self, path):
        self.path = path
        self.file = open(path, "a", buffering=1, encoding="utf-8")
        self.lock = threading.Lock()

    def note(self, kind, text):
        with self.lock:
            self.file.write(f"{datetime.now().isoformat(timespec='milliseconds')} {kind} {text}\n")

    def say(self, text=""):
        print(text, flush=True)
        if text:
            self.note("tela", text)

    # serve.State writes its JSON lines here.
    def write(self, line):
        self.note("servidor", line.rstrip("\n"))


class Host:
    """The package on this computer's network address; it can stop and come back at the same address."""

    def __init__(self, log, package, bind, port, **faults):
        self.state = serve.State(HERE, None, files={"/teste.pkg": package}, echo=False, **faults)
        self.state.log_file = log
        self.bind, self.port, self.server = bind, port, None
        self.start()

    def start(self):
        for attempt in range(20):
            try:
                self.server = serve.Server((self.bind, self.port), self.state)
                break
            except OSError:
                if attempt == 19:
                    raise
                time.sleep(0.5)
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, args=(0.1,), daemon=True).start()

    def stop(self):
        if self.server:
            self.server.shutdown()
            self.server.server_close()
            self.state.hang_up()
            self.server = None


class Install:
    """One request to the loader; `lines` keeps what the console answered."""

    def __init__(self, log, ip, port, elf, url, cid, name):
        self.log = log
        self.stage, self.done, self.total, self.result, self.errors = "", 0, 0, None, (0, 0)
        self.last_raw = None
        self.moved = time.monotonic()
        self.connection = socket.create_connection((ip, port), timeout=10)
        self.connection.settimeout(None)
        self.connection.sendall(elf + f"PKI2\n{url}\n{cid}\n{name}\n\ndump\n".encode())
        log.note("pedido", f"PKI2 {url} {cid}")
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        pending = b""
        try:
            while True:
                data = self.connection.recv(65536)
                if not data:
                    break
                pending += data
                while b"\n" in pending:
                    line, pending = pending.split(b"\n", 1)
                    self.take(line.decode(errors="replace"))
        except OSError as error:
            self.log.note("console", f"conexão encerrada: {error}")
        if self.result is None:
            self.result = "sem resposta final"

    def take(self, line):
        self.log.note("console", line)
        words = line.split()
        if line.startswith("p ") and len(words) >= 3:
            done = int(words[1])
            if done != self.done:
                self.moved = time.monotonic()
            self.done, self.total = done, int(words[2])
            self.stage = words[3] if len(words) > 3 else ""
        elif line.startswith("e ") and len(words) == 3:
            self.errors = (int(words[1], 16), int(words[2], 16))
        elif line.startswith("raw ") and not line.startswith("raw error"):
            self.last_raw = bytes.fromhex(words[1])
        elif line == "ok" or line.startswith("fail "):
            self.result = line

    def close(self):
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.connection.close()


def follow(log, install, limit, quiet):
    """Shows progress until the install ends; False when nothing moved for `quiet` seconds."""
    shown = 0
    while install.result is None:
        time.sleep(0.2)
        if time.monotonic() - shown >= 5:
            shown = time.monotonic()
            percent = 100 * install.done / install.total if install.total else 0
            print(f"   {percent:5.1f}%  {install.stage or 'preparando'}", flush=True)
        if time.monotonic() - install.moved > quiet:
            log.say(f"   Nada andou por {quiet:.0f} s. Parando de esperar.")
            return False
        if limit and install.done >= limit:
            return True
    return True


def ask(log, args, question):
    if args.yes:
        return ""
    print(question, flush=True)
    answer = input("> ").strip()
    log.note("resposta", f"{question} -> {answer}")
    return answer


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("ip")
    parser.add_argument("package", type=Path)
    parser.add_argument("--elf", type=Path, default=HERE / "pkg-installer.elf")
    parser.add_argument("--loader-port", type=int, default=9021)
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--host", help="This computer's address as the console sees it (found by itself)")
    parser.add_argument("--log", type=Path)
    parser.add_argument("--tests", default="1,2,3,4")
    parser.add_argument("--yes", action="store_true", help="Never ask: for the test of this script")
    parser.add_argument("--scale", type=float, default=1.0, help="Shortens every wait: for the test of this script")
    args = parser.parse_args(argv)
    package = args.package.expanduser().resolve()
    try:
        cid, kind = content_id.content_id(package)
    except (OSError, ValueError) as error:
        sys.exit(f"Esse arquivo não serve: {error}")
    elf = args.elf.read_bytes()
    size = package.stat().st_size
    path = args.log or Path.cwd() / datetime.now().strftime("resultado-%Y%m%d-%H%M%S.log")
    log = Log(path)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.connect((args.ip, 9))  # Sends nothing: it only picks the network card.
        host = args.host or probe.getsockname()[0]
    log.say(f"Pacote: {package.name} ({kind}, {size / 1e9:.2f} GB, {cid})")
    log.say(f"PS5: {args.ip}   Este computador: {host}   Registro: {path}")
    if size < 300 * MIB and not args.yes:
        log.say("Aviso: pacote pequeno. Com menos de 300 MB a pausa pode cair tarde demais; o ideal é 2 GB ou mais.")
    part = min(256 * MIB, size // 4)
    steps = {
        "1": ("servidor em silêncio por 60 s", {"stall_after": part, "stall_seconds": 60 * args.scale}),
        "2": ("servidor desligado por 60 s e religado", {}),
        "3": ("servidor em silêncio por 5 minutos", {"stall_after": part, "stall_seconds": 300 * args.scale}),
        "4": ("servidor recusa o resto do arquivo (o erro é esperado)", {"refuse_after": part}),
    }
    results = []
    for number in [item.strip() for item in args.tests.split(",") if item.strip()]:
        title, faults = steps[number]
        log.say()
        log.say(f"=== Teste {number}: {title} ===")
        ask(log, args, "O jogo NÃO pode estar instalado nem aparecer em Downloads: apague os dois no PS5. Pronto? Aperte Enter.")
        before = ask(log, args, "Quanto espaço livre o PS5 mostra em Configurações > Armazenamento? (pode deixar vazio)")
        server = Host(log, package, "127.0.0.1" if host == "127.0.0.1" else "0.0.0.0", args.port, **faults)
        url = f"http://{host}:{server.port}/teste.pkg"
        try:
            install = Install(log, args.ip, args.loader_port, elf, url, cid, "Teste Pandora")
        except OSError as error:
            server.stop()
            log.say(f"O carregador de ELF não respondeu em {args.ip}:{args.loader_port} ({error}).")
            log.say("Ligue o carregador (e o kstuff) no PS5 e rode de novo.")
            return 1
        quiet = (faults.get("stall_seconds", 60 * args.scale) + 180 * args.scale) or 180
        if number == "2":
            if follow(log, install, part, quiet) and install.result is None:
                log.say("   Desligando o servidor por 60 s.")
                server.stop()
                time.sleep(60 * args.scale)
                log.say("   Servidor de volta.")
                server.start()
                install.moved = time.monotonic()
        ended = follow(log, install, 0, quiet)
        log.note("estado", f"fim={install.result} etapa={install.stage} {install.done}/{install.total} erros=0x3C:{install.errors[0]:08x} 0xA0:{install.errors[1]:08x}")
        good = install.result == "ok"
        if number == "4":
            low, high = install.errors
            word = "0x3C" if low & 0x80000000 and not high & 0x80000000 else "0xA0" if high & 0x80000000 and not low & 0x80000000 else "indefinido"
            verdict = f"código do erro em {word} (0x3C={low:08X}, 0xA0={high:08X})"
        else:
            verdict = "passou" if good else f"não passou ({install.result or 'parado'}, etapa '{install.stage}')"
        log.say(f"   Resultado: {verdict}")
        if number == "2" and not good and not ended:
            ask(log, args, "Abra Downloads no PS5 e aperte Tentar novamente no jogo. Ele continuou de onde parou? (s/n)")
        after = ask(log, args, "Espaço livre agora? (pode deixar vazio)") if number != "4" else ""
        if good:
            opened = ask(log, args, "O jogo abre? (s/n)")
            verdict += f"; abre: {opened or 'não respondido'}"
        elif number == "4":
            ask(log, args, "Cancele o download do jogo em Downloads no PS5 e aperte Enter.")
        results.append(f"Teste {number} ({title}): {verdict}; espaço {before or '?'} -> {after or '?'}")
        install.close()
        server.stop()
    log.say()
    log.say("=== RESUMO ===")
    for line in results:
        log.say(line)
    log.say(f"Pronto. Mande este arquivo: {path}")
    log.file.close()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\nInterrompido. Se o jogo ficou em Downloads no PS5, cancele por lá.")
        sys.exit(130)
