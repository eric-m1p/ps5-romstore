# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""The companion service's host (native/service) as a desktop process, end to end: the launcher's answers,
the exclusive lock, packaged files, timers, downloads, extraction and what survives a kill. It does not
cover the payload loader or any console call."""
import http.server
import json
import os
from pathlib import Path
import signal
import stat
import subprocess
import sys
import tempfile
import threading
import time
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_service  # noqa: E402
from ca_bundle import ca_bundle  # noqa: E402
from common import ROOT, app_config  # noqa: E402
from rar_worker import build_host as build_rar_host  # noqa: E402

APP = ROOT / "tools/tests/service-app"
DATA = bytes(range(256)) * (16 * 1024 * 1024 // 256)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    served = 0
    guard = threading.Lock()

    def log_message(self, *_): pass

    def do_GET(self):
        slow = self.path.startswith("/slow")
        start, end = 0, len(DATA) - 1
        ranged = self.headers.get("Range")
        if ranged:
            first, _, last = ranged.removeprefix("bytes=").partition("-")
            start, end = int(first), min(int(last or end), end)
        self.send_response(206 if ranged else 200)
        self.send_header("Content-Length", str(end - start + 1))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", '"fixed"')
        if ranged: self.send_header("Content-Range", f"bytes {start}-{end}/{len(DATA)}")
        self.end_headers()
        try:
            for at in range(start, end + 1, 65536):
                chunk = DATA[at:min(at + 65536, end + 1)]
                self.wfile.write(chunk)
                with Handler.guard: Handler.served += len(chunk)
                if slow: time.sleep(0.1)
        except OSError: pass


class Server(http.server.ThreadingHTTPServer):
    def handle_error(self, *_): pass  # A killed client resets its connections.


def until(check, what, seconds=20):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = check()
        if value: return value
        time.sleep(0.02)
    raise AssertionError(f"timed out: {what}")


class Service:
    def __init__(self, binary, root):
        self.root = root
        self.folder = root / "data/ps5-react/PPSA99999/service"
        self.process = subprocess.Popen([str(binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        env={**os.environ, "PS5_REACT_SERVICE_ROOT": str(root)})
        self.commands = 0

    def answer(self):
        """The launcher's side: sends the request, reads to the final line, then hangs up."""
        self.process.stdin.write(b"PRS1\n")
        self.process.stdin.flush()
        for line in self.process.stdout:
            line = line.decode().rstrip("\n")
            if not line.startswith("log "): break
        else: line = "closed"
        rest = self.process.stdout.read()
        assert rest == b"", rest
        self.process.stdin.close()
        self.process.stdout.close()
        return line

    def load(self, name):
        path = self.folder / f"{name}.json"
        return json.loads(path.read_text()) if path.exists() else None

    def call(self, command, **args):
        self.commands += 1
        name = f"reply-{self.process.pid}-{self.commands}"
        (self.folder / "command.tmp").write_text(json.dumps({"id": name, "name": command, "args": args}))
        (self.folder / "command.tmp").rename(self.folder / "command.json")
        return until(lambda: self.load(name), command)


def main():
    app, config = app_config(APP)
    work = ROOT / ".build/service-test/app"
    binary = build_service.build_host(app, config, work, ca_bundle())
    build_rar_host(work / "rar-extract")
    server = Server(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_port}"
    started = []
    with tempfile.TemporaryDirectory(prefix="ps5-react-service-") as tmp:
        root = Path(tmp).resolve()
        for drive in ("data", "mnt/usb0"): (root / drive).mkdir(parents=True)

        def launch():
            started.append(Service(binary, root))
            return started[-1]
        try:
            first = launch()
            stale = first.folder / "runtime-0123456789abcdef"
            stale.mkdir(parents=True)
            (stale / "old.elf").write_bytes(b"x")
            assert first.answer() == "ready new"
            hello = first.load("hello")
            identity = hello.pop("identity")
            assert len(identity) == 64
            assert all(value is None for value in hello.pop("device").values())
            assert hello == {"os": "ps5", "headless": True, "renderer": [], "locale": "olá",
                             "locales": ["en.json", "pt-BR.json"], "folder": True, "catalog": False,
                             "escape": "error: fs.readFile /app0/../owner.lock: Path is not allowed",
                             "mounts": ["/data", "/mnt/usb0"], "free": True}, hello
            assert not stale.exists(), "another build's files are removed"
            assert (first.folder / f"runtime-{identity[:16]}/certs/cacert.pem").is_file()
            # The title may be another user: it must be able to write beside and over the service's files.
            assert stat.S_IMODE((first.folder / "hello.json").stat().st_mode) == 0o666
            assert stat.S_IMODE((first.folder / "data").stat().st_mode) == 0o777

            # A second start defers to the first, which goes on; the launcher hanging up ends neither.
            second = launch()
            assert second.answer() == "ready existing" and second.process.wait(10) == 0
            beat = until(lambda: first.load("beat"), "the first tick")["ticks"]
            until(lambda: first.load("beat")["ticks"] > beat + 3, "timers go on after an exception and a hang-up")
            assert first.process.poll() is None
            assert "requires a PS5" in first.call("startService")["error"]

            # Real work: a request, a download, and an extraction to a drive.
            assert first.call("request", url=f"{url}/small")["error"], "a body over the limit is refused"
            assert first.call("download", url=f"{url}/file", destination="/data/file.bin") == {"value": len(DATA)}
            assert (root / "data/file.bin").read_bytes() == DATA
            with zipfile.ZipFile(root / "data/game.zip", "w", zipfile.ZIP_DEFLATED) as package:
                for i in range(3): package.writestr(f"game/{i}.bin", DATA[:1024 * 1024])
            assert "value" in first.call("extract", sources=["/data/game.zip"], destination="/mnt/usb0/game")
            assert sorted(p.name for p in (root / "mnt/usb0/game").rglob("*.bin")) == ["0.bin", "1.bin", "2.bin"]

            # Killed halfway: the kernel frees the lock, and the next service resumes the file.
            first.call("start", url=f"{url}/slow", destination="/data/slow.bin")
            part, checkpoint = root / "data/slow.bin.part", root / "data/slow.bin.resume"
            # Written every five seconds: its last 16 bytes are the 1 MiB ranges, 1 once on disk.
            until(lambda: checkpoint.exists() and sum(checkpoint.read_bytes()[-16:]) >= 4, "a checkpoint with finished ranges")
            first.process.kill()
            first.process.wait()
            time.sleep(0.2)
            before = Handler.served
            third = launch()
            assert third.answer() == "ready new", "a dead owner leaves no lock"
            assert third.call("download", url=f"{url}/slow", destination="/data/slow.bin") == {"value": len(DATA)}
            assert (root / "data/slow.bin").read_bytes() == DATA and not part.exists()
            assert Handler.served - before < len(DATA) * 0.8, "what was on disk is not fetched again"

            # Stopping: by the script, and by a signal. Both leave the lock free.
            third.call("stop")
            assert third.process.wait(10) == 0
            fourth = launch()
            assert fourth.answer() == "ready new"
            fourth.process.send_signal(signal.SIGTERM)
            assert fourth.process.wait(10) == 0

            log = (first.folder / "service.log").read_text()
            assert "timer boom [link]" in log and "rejection boom token=[redacted]" in log and "service.js" in log, log
            assert "secret" not in log and "abc123" not in log and "127.0.0.1" not in log, "links stay out of the log"

            # A script that throws: the launcher hears why, and the lock is free again.
            (root / "data/break").touch()
            broken = launch()
            assert broken.answer() == "fail service.js: Error: told to break" and broken.process.wait(10) == 1
            (root / "data/break").unlink()

            # Nowhere to write: a reason, not a silent exit.
            blocked = Service(binary, root / "mnt/usb0/game/game/0.bin")
            started.append(blocked)
            assert blocked.answer().startswith("fail Cannot create the service folder: ") and blocked.process.wait(10) == 1
        finally:
            for service in started:
                if service.process.poll() is None: service.process.kill()
                service.process.wait()
            server.shutdown()
    print("PASS: service launch answers, exclusive lock, packaged files, timers, download, extraction, resume after a kill, stop and log redaction")


if __name__ == "__main__": main()
