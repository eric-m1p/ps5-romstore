# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""A stand-in for the console's package installer, and for the payload loader that reaches it.

`Installer` reads a package over HTTP in the order measured on real consoles (Pandora stream and install
spec): the first four bytes, the first 64 KiB several times, the .crc that must not exist, a PS5 package's
end early, then large consecutive ranges on two connections, and a PS5 package's second 64 KiB block last.
It waits `patience` seconds for a silent server, asks again from the first missing byte, and gives up after
`tries` failures in a row or at once on a 503. How long a real console waits is not known.

`Loader` answers on a local port as elfldr running pkg-installer.elf does, for the PKI2 and PKI3 requests.
"""
import http.client
import socket
import struct
import threading
import time
from urllib.parse import urlsplit

QUERY = "?&product=0287&serverIpAddr=127.0.0.1&r=00000001"
MIB = 1024 * 1024


def make_package(path, size, platform="ps4", content_id="UP0001-CUSA04286_00-PANDORATEST00000", seed=1):
    """A file with a package's header and recognizable bytes: every 8 bytes name their own offset."""
    header = bytearray(0x80000 + 0x1000 if platform == "ps5" else 0x1000)
    cnt = 0
    if platform == "ps5":
        header[:4] = b"\x7fFIH"
        cnt = 0x80000
        struct.pack_into("<Q", header, 0x58, cnt)
    header[cnt:cnt + 4] = b"\x7fCNT"
    header[cnt + 0x40:cnt + 0x40 + 36] = content_id.encode()
    with open(path, "wb") as out:
        out.write(header)
        at = len(header)
        while at < size:
            count = min(MIB, size - at)
            block = struct.pack("<%dQ" % (count // 8 + 1), *range(at * seed, (at + (count // 8 + 1) * 8) * seed, 8 * seed))
            out.write(block[:count])
            at += count
    return content_id


class Failure(Exception):
    def __init__(self, code):
        super().__init__(f"0x{code:08X}")
        self.code = code


class Installer:
    def __init__(self, url, reference, platform="ps4", chunk=16 * MIB, tail=3 * MIB, patience=60.0, tries=5,
                 content_id="UP0001-CUSA04286_00-PANDORATEST00000", keep_alive=True):
        parts = urlsplit(url)
        self.host, self.port, self.path = parts.hostname, parts.port, parts.path
        self.reference, self.platform, self.chunk, self.tail = reference, platform, chunk, tail
        self.patience, self.tries, self.content_id, self.keep_alive = patience, tries, content_id, keep_alive
        self.lock = threading.Condition()
        self.stage, self.error, self.total = "queued", 0, 0
        self.covered = []  # Ranges written, as [first, end).
        self.wrong = 0
        self.requests = []
        self.paused = self.cancelled = False
        self.connections = {}
        self.thread = threading.Thread(target=self.run, daemon=True)

    # What a person does in the Downloads list.
    def pause(self):
        with self.lock:
            self.paused = True
            self.stage = "paused"
            for connection in self.connections.values():
                if connection.sock:
                    try:
                        connection.sock.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass

    def resume(self):
        with self.lock:
            self.paused = False
            self.stage = "transferring"
            self.lock.notify_all()

    def cancel(self):
        self.pause()
        with self.lock:
            self.cancelled = True
            self.stage = "none"
            self.lock.notify_all()

    @property
    def done(self):
        with self.lock:
            return sum(end - first for first, end in self.covered)

    def start(self):
        self.thread.start()
        return self

    def wait(self, timeout=60):
        self.thread.join(timeout)
        return self.stage

    def cover(self, first, end):
        with self.lock:
            merged = []
            for a, b in sorted(self.covered + [(first, end)]):
                if merged and a <= merged[-1][1]:
                    merged[-1][1] = max(b, merged[-1][1])
                else:
                    merged.append([a, b])
            self.covered = [tuple(item) for item in merged]

    def fetch(self, lane, first, last):
        """Bytes first..last on `lane`'s connection, asked again from the first missing byte."""
        at, failures = first, 0
        while at <= last:
            with self.lock:
                while self.paused and not self.cancelled:
                    self.lock.wait()
                if self.cancelled:
                    raise Failure(0)
                connection = self.connections.get(lane)
                if connection is None:
                    connection = self.connections[lane] = http.client.HTTPConnection(self.host, self.port, timeout=self.patience)
            before = at
            code = 0x80B22408
            try:
                connection.request("GET", self.path + QUERY, headers={"Range": f"bytes={at}-{last}", "User-Agent": "libhttp/13.60 (PlayStation 5)"})
                response = connection.getresponse()
                self.requests.append((lane, at, last, response.status))
                if response.status == 503:
                    raise Failure(0x80B22503)
                if response.status != 206:
                    code = 0x80B22000 | int(str(response.status), 16)
                    response.read()
                    raise OSError(f"HTTP {response.status}")
                span, total = response.getheader("Content-Range").split(" ")[1].split("/")
                if span != f"{at}-{last}":
                    raise Failure(0x80B211CD)
                self.total = int(total)
                while at <= last:
                    data = response.read(min(256 * 1024, last - at + 1))
                    if not data:
                        break
                    with open(self.reference, "rb") as file:
                        file.seek(at)
                        if file.read(len(data)) != data:
                            self.wrong += 1
                    self.cover(at, at + len(data))
                    at += len(data)
                if not self.keep_alive or response.getheader("Connection") == "close":
                    self.drop(lane)
            except Failure:
                raise
            except (OSError, http.client.HTTPException):
                self.drop(lane)
            if at <= last and not self.paused:
                failures = 0 if at > before else failures + 1
                if failures >= self.tries:
                    raise Failure(code)
                time.sleep(0.05)

    def drop(self, lane):
        with self.lock:
            connection = self.connections.pop(lane, None)
        if connection:
            connection.close()

    def run(self):
        try:
            self.stage = "transferring"
            self.fetch(0, 0, 3)
            for _ in range(3):
                self.fetch(0, 0, 65535)
            self.check_crc()
            size = self.total
            if self.platform == "ps5":
                self.fetch(0, 0x80000, 0x80000 + 65535)
                body, end = 786432, size - self.tail
                self.fetch(0, end, size - 1)
            else:
                body, end = 7340032, size
                self.fetch(0, 65536, min(body, size) - 1)
            grid = iter(range(body, end, self.chunk))
            errors = []

            def lane(number):
                try:
                    while not errors:
                        with self.lock:
                            first = next(grid, None)
                        if first is None:
                            return
                        self.fetch(number, first, min(first + self.chunk, end) - 1)
                except Failure as error:
                    errors.append(error)

            lanes = [threading.Thread(target=lane, args=(number,), daemon=True) for number in (0, 1)]
            for item in lanes:
                item.start()
            for item in lanes:
                item.join()
            if errors:
                raise errors[0]
            if self.platform == "ps5":
                self.fetch(0, 65536, 786431)
            self.stage = "promoting"
            time.sleep(0.05)
            self.stage = "playable" if self.done == size and not self.wrong else "error"
        except Failure as error:
            if not self.cancelled:
                self.error, self.stage = error.code, "error"
        finally:
            for lane in list(self.connections):
                self.drop(lane)

    def check_crc(self):
        connection = http.client.HTTPConnection(self.host, self.port, timeout=self.patience)
        connection.request("GET", self.path.rsplit("/", 1)[0] + "/" + self.content_id + ".crc" + QUERY)
        status = connection.getresponse().status
        connection.close()
        if status != 404:
            raise Failure(0x80B211CD)


def status_block(installer, error_offset):
    raw = bytearray(0x300)
    stage = installer.stage.encode()
    raw[:len(stage)] = stage
    struct.pack_into("<QQQ", raw, 0x20, installer.done, 0, installer.total)
    struct.pack_into("<I", raw, error_offset, installer.error)
    return bytes(raw)


class Loader:
    """One install at a time, as the console's own; `error_offset` is where its status keeps the error."""

    def __init__(self, reference, error_offset=0xA0, poll=0.05, prepare=0.0, refuse=0, knows_cancel=True, drops=0, **installer):
        self.reference, self.error_offset, self.poll, self.prepare = reference, error_offset, poll, prepare
        self.refuse, self.knows_cancel, self.options = refuse, knows_cancel, installer
        self.drops = drops  # Watching helpers that die after one line, as in rest mode.
        self.installer = None
        self.commands = []
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self.accept, daemon=True).start()

    def close(self):
        self.listener.close()

    def accept(self):
        while True:
            try:
                connection, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self.serve, args=(connection,), daemon=True).start()

    def serve(self, connection):
        with connection:
            try:
                data = b""
                while not (b"PKI2\n" in data and data.split(b"PKI2\n", 1)[1].count(b"\n") >= 5) and \
                      not (b"PKI3\n" in data and data.split(b"PKI3\n", 1)[1].count(b"\n") >= 3):
                    piece = connection.recv(65536)
                    if not piece:
                        return
                    data += piece
                say = lambda text: connection.sendall(text.encode() + b"\n")
                if b"PKI3\n" in data:
                    self.pki3(data.split(b"PKI3\n", 1)[1].decode().split("\n"), say)
                else:
                    self.pki2(data.split(b"PKI2\n", 1)[1].decode().split("\n"), say)
            except OSError:
                pass

    def begin(self, url):
        self.installer = Installer(url, self.reference, **self.options).start()
        return self.installer

    def errors(self, installer):
        return (installer.error, 0) if self.error_offset == 0x3C else (0, installer.error)

    def pki2(self, lines, say):
        self.commands.append(("pki2", lines[0]))
        say("ready")
        installer = self.begin(lines[0])
        say("started " + lines[1])
        shown = None
        while True:
            time.sleep(self.poll)
            raw = status_block(installer, self.error_offset)
            if raw != shown:
                say("raw " + raw.hex())
                shown = raw
            if installer.error:
                say("e %08x %08x" % self.errors(installer))
            say(f"p {installer.done} {installer.total} {installer.stage}")
            if installer.stage == "playable":
                return say("ok")
            if installer.stage == "error":
                return say("fail %08x The install failed." % self.errors(installer)[0])

    def pki3(self, lines, say):
        command, target = lines[0], lines[1]
        self.commands.append((command, target))
        say("ready")
        if command == "cancel":
            if not self.knows_cancel:
                return say("fail 00000000 This firmware has no cancel call.")
            if self.installer:
                self.installer.cancel()
            return say("ok")
        if command == "install":
            url, content_id = target.split(" ")
            end = time.monotonic() + self.prepare
            while time.monotonic() < end:
                time.sleep(0.05)
                say("wait")
            if self.refuse:
                return say("fail %08x The console refused the package." % self.refuse)
            self.begin(url)
            say("started " + content_id)
        gone = 0
        while True:
            time.sleep(self.poll)
            installer = self.installer
            if installer is None or installer.stage == "none":
                gone += 1
                if gone >= 3:
                    return say("gone")
                say("wait")
                continue
            if installer.error:
                say("e %08x %08x" % self.errors(installer))
            say(f"p {installer.done} {installer.total} {installer.stage} {int(command == 'install')}")
            if self.drops and installer.stage == "transferring":
                self.drops -= 1
                return
            if installer.stage == "error":
                return say("fail %08x The install failed." % max(self.errors(installer)))
