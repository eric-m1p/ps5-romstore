# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""Installing a package from its link while it downloads (native/shared/range_relay.cpp and link_install.cpp),
in the real companion service as a desktop process: the console is tools/tests/fake_console.py, which reads in
the order measured on consoles and checks every byte, and the sources misbehave as real ones do. What a real
console does with it (how long it waits, rest mode, a game beside it) is not covered."""
from concurrent.futures import ThreadPoolExecutor
import http.client
import http.server
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent / "tests"))
import build_service  # noqa: E402
import fake_console  # noqa: E402
from ca_bundle import ca_bundle  # noqa: E402
from common import ROOT, app_config  # noqa: E402
from fake_console import MIB  # noqa: E402
from test_service import APP, Service, until  # noqa: E402

CONTENT_ID = "UP0001-CUSA04286_00-PANDORATEST00000"


class Source:
    """A file host. `fault(request number, first byte)` may return one of the names in `answer`."""

    def __init__(self, path):
        self.path, self.size = path, path.stat().st_size
        self.lock = threading.Lock()
        self.requests, self.open, self.peak, self.sent = [], 0, 0, 0
        self.fault = lambda number, first: None
        self.silent_until = 0.0
        self.limit = None        # Connections it serves at once; the rest get a 503.
        self.etag = lambda number: '"one"'
        self.wanted_header = None
        self.links = {"/file"}   # Links that work.
        self.pace = 0.0
        source = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def log_message(self, *_): pass
            def do_GET(self): source.answer(self)

        class Server(http.server.ThreadingHTTPServer):
            daemon_threads = True
            def handle_error(self, *_): pass

        self.server = Server(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.server.serve_forever, args=(0.05,), daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server.server_port}/file"

    def link(self, name):
        return self.url.rsplit("/", 1)[0] + name

    def close(self):
        self.server.shutdown()
        self.server.server_close()

    def reply(self, http_, status, body=b"", **headers):
        http_.send_response(status)
        for name, value in headers.items(): http_.send_header(name.replace("_", "-"), value)
        http_.send_header("Content-Length", str(len(body)))
        http_.end_headers()
        http_.wfile.write(body)

    def answer(self, http_):
        wanted = re.fullmatch(r"bytes=(\d+)-(\d+)", http_.headers.get("Range") or "")
        first, last = (int(wanted[1]), min(int(wanted[2]), self.size - 1)) if wanted else (0, self.size - 1)
        with self.lock:
            number = len(self.requests)
            self.requests.append((http_.path, first, last))
            self.open += 1
            self.peak = max(self.peak, self.open)
            busy = self.limit is not None and self.open > self.limit
        try:
            fault = self.fault(number, first)
            if http_.path == "/redirect": return self.reply(http_, 302, Location=self.link("/target"))
            if busy: return self.reply(http_, 503, Retry_After="1")
            if http_.path not in self.links: return self.reply(http_, 403)
            if self.wanted_header and http_.headers.get(self.wanted_header[0]) != self.wanted_header[1]: return self.reply(http_, 403)
            if isinstance(fault, int): return self.reply(http_, fault, Retry_After="1")
            if fault == "page": return self.reply(http_, 206, b"<html>expired</html>", Content_Type="text/html", Content_Range=f"bytes {first}-{first + 19}/{self.size}")
            whole = fault == "whole"
            if whole: first, last = 0, self.size - 1
            size = self.size + (1 if fault == "longer" else 0)
            http_.send_response(200 if whole else 206)
            http_.send_header("Content-Length", str(last - first + 1))
            http_.send_header("ETag", self.etag(number))
            http_.send_header("Content-Type", "application/octet-stream")
            if not whole: http_.send_header("Content-Range", f"bytes {first}-{last}/{size}")
            http_.end_headers()
            with open(self.path, "rb") as file:
                file.seek(first)
                left = last - first + 1
                while left:
                    while time.monotonic() < self.silent_until: time.sleep(0.02)
                    data = file.read(min(65536, left))
                    if fault == "short" and left <= (last - first + 1) // 2: http_.close_connection = True; return
                    http_.wfile.write(data)
                    left -= len(data)
                    with self.lock: self.sent += len(data)
                    if self.pace: time.sleep(self.pace)
        except OSError: pass
        finally:
            with self.lock: self.open -= 1


def build():
    app, config = app_config(APP)
    return build_service.build_host(app, config, ROOT / ".build/service-test/app", ca_bundle())


class LinkInstallTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.binary = os.environ.get("PS5_REACT_TEST_SERVICE") or build()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="ps5-react-links-")
        self.root = Path(self.tmp.name).resolve()
        (self.root / "data").mkdir()
        self.console = self.source = None
        self.services = []

    def tearDown(self):
        for service in self.services:
            if service.process.poll() is None: service.process.kill()
            service.process.wait()
        if self.console: self.console.close()
        if self.source: self.source.close()
        self.tmp.cleanup()

    def begin(self, size=48 * MIB + 12345, platform="ps4", **console):
        package = self.root / "game.pkg"
        fake_console.make_package(package, size, platform)
        self.source = Source(package)
        options = {"platform": platform, "chunk": 4 * MIB, "tail": 3 * MIB, "patience": 20.0, "content_id": CONTENT_ID, **console}
        self.console = fake_console.Loader(package, **options)
        return self.launch()

    def launch(self):
        os.environ["PS5_REACT_TEST_LOADER"] = str(self.console.port)
        service = Service(self.binary, self.root)
        self.services.append(service)
        self.assertEqual(service.answer(), "ready new")
        return service

    def install(self, service, url=None, headers=None, probe=None, **more):
        url = url or self.source.url
        probe = probe or service.call("probe", url=url, headers=headers)["value"]
        self.assertIn("contentId", probe, probe)
        tuning = {"windowBytes": 16 * MIB, "blockBytes": MIB, "connections": 6, "port": 0, **more.pop("tuning", {})}
        return probe, service.call("install", url=url, headers=headers, probe=probe, tuning=tuning, **more)["value"]

    def state(self, service):
        # The first poll comes 250 ms after the start.
        return {"delivered": 0, "buffered": 0, "window": 0, "waitingMs": 0, "status": "", "sourceGone": False, **service.call("state")["value"]}

    def finish(self, service, seconds=60):
        until(lambda: self.state(service)["ended"], "the install ends", seconds)
        return self.state(service)["ended"]

    def assert_whole(self, ended):
        self.assertEqual(ended, {"state": "completed"})
        installer = self.console.installer
        self.assertEqual((installer.stage, installer.wrong, installer.done), ("playable", 0, self.source.size))

    # ---- The console's side ----

    def test_both_packages_install_without_a_file(self):
        for platform in ("ps4", "ps5"):
            with self.subTest(platform):
                service = self.begin(platform=platform)
                probe, _ = self.install(service)
                self.assertEqual((probe["size"], probe["contentId"], probe["platform"], probe["update"]),
                                 (self.source.size, CONTENT_ID, platform, False))
                self.assert_whole(self.finish(service))
                self.assertEqual([command for command, _ in self.console.commands], ["install"])
                files = [path for path in self.root.rglob("*") if path.is_file() and path.stat().st_size > MIB]
                self.assertEqual([path.name for path in files], ["game.pkg"], "nothing of the package is written")
                self.assertLess(self.source.sent, self.source.size * 1.25, "ranges are not fetched over and over")
                self.tearDown(); self.setUp()

    def test_the_window_bounds_the_memory(self):
        service = self.begin(size=96 * MIB)
        self.install(service)
        peak = 0
        while not self.state(service)["ended"]:
            state = self.state(service)
            peak = max(peak, state["buffered"])
            self.assertLessEqual(state["window"], 16 * MIB)
        self.assertLessEqual(peak, 16 * MIB)
        self.assert_whole(self.state(service)["ended"])
        # A tail longer than the window, as a 121 GB package asked for in one range.
        self.tearDown(); self.setUp()
        service = self.begin(size=80 * MIB, platform="ps5", tail=40 * MIB)
        self.install(service)
        self.assert_whole(self.finish(service))

    def test_only_the_package_is_served_and_only_here(self):
        service = self.begin(size=64 * MIB)
        self.source.pace = 0.02
        _, token = self.install(service)
        self.assertRegex(token, "^[0-9a-f]{32}$")
        url = until(lambda: self.console.installer and f"{self.console.installer.host}:{self.console.installer.port}", "the hand-over")
        self.assertTrue(url.startswith("127.0.0.1:"))
        port = int(url.split(":")[1])
        self.assertLessEqual(len(f"http://127.0.0.1:9061/i/{token}.pkg"), 127)
        listening = subprocess.run(["lsof", "-nP", "-a", "-p", str(service.process.pid), "-iTCP", "-sTCP:LISTEN"], capture_output=True, text=True).stdout
        self.assertIn(f"127.0.0.1:{port}", listening)
        self.assertNotIn("*:", listening)

        def ask(method, path, **headers):
            connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            connection.request(method, path, headers=headers)
            answer = connection.getresponse()
            body = answer.read()
            connection.close()
            return answer, body
        self.assertEqual(ask("GET", "/")[0].status, 404)
        self.assertEqual(ask("GET", f"/i/{'0' * 32}.pkg")[0].status, 404)
        self.assertEqual(ask("GET", f"/i/{CONTENT_ID}.crc?&product=0287")[0].status, 404)
        self.assertEqual(ask("POST", f"/i/{token}.pkg")[0].status, 405)
        self.assertEqual(ask("GET", f"/i/{token}.pkg", Range=f"bytes={self.source.size}-")[0].status, 416)
        answer, body = ask("HEAD", f"/i/{token}.pkg?&product=0287&r=1")
        self.assertEqual((answer.status, int(answer.getheader("Content-Length")), body), (200, self.source.size, b""))
        self.assertTrue(answer.getheader("Date") and answer.getheader("Last-Modified"))
        answer, body = ask("GET", f"/i/{token}.pkg", Range="bytes=-16")
        self.assertEqual((answer.status, body), (206, self.source.path.read_bytes()[-16:]))
        self.source.pace = 0
        self.assert_whole(self.finish(service))
        with self.assertRaises(OSError): ask("GET", "/")
        log = (service.folder / "service.log").read_text()
        self.assertNotIn(token, log)
        self.assertNotIn("/file", log)

    def test_pause_and_cancel_on_the_console(self):
        service = self.begin(size=64 * MIB)
        self.source.pace = 0.01
        self.install(service)
        until(lambda: self.state(service)["delivered"] > 8 * MIB, "progress")
        self.console.installer.pause()
        until(lambda: self.state(service)["status"] == "paused", "the console's pause is mirrored")
        time.sleep(1.5)
        before = self.state(service)
        self.assertIsNone(before["ended"])
        self.assertEqual(before["waitingMs"], 0)
        self.console.installer.resume()
        until(lambda: self.state(service)["delivered"] > before["delivered"], "it goes on from there")
        self.console.installer.cancel()
        ended = self.finish(service)
        self.assertEqual((ended["state"], ended["code"], ended["submitted"]), ("failed", "gone", True))

    def test_cancelling_tells_the_truth(self):
        for knows, agreed in ((True, True), (False, False)):
            with self.subTest(knows):
                service = self.begin(size=64 * MIB, knows_cancel=knows)
                self.source.pace = 0.01
                self.install(service)
                until(lambda: self.state(service)["delivered"] > 4 * MIB, "progress")
                service.call("cancelInstall")
                ended = self.finish(service)
                self.assertEqual((ended["state"], ended["consoleCancelled"]), ("cancelled", agreed))
                self.assertEqual(self.console.commands[-1], ("cancel", CONTENT_ID))
                self.tearDown(); self.setUp()

    def test_cancelling_while_the_console_prepares_it(self):
        service = self.begin(prepare=30.0, knows_cancel=False)
        self.install(service)
        until(lambda: self.console.commands, "the hand-over")
        until(lambda: self.state(service)["state"] == "submitting" and self.state(service)["handed"], "submitting")
        service.call("cancelInstall")
        ended = self.finish(service)
        self.assertEqual((ended["state"], ended["submitted"], ended["handed"], ended["consoleCancelled"]), ("cancelled", False, True, False))

    def test_a_helper_that_dies_is_replaced_and_hands_nothing_over(self):
        service = self.begin(drops=3)
        self.source.pace = 0.05
        self.install(service)
        self.assert_whole(self.finish(service, 90))
        self.assertEqual([command for command, _ in self.console.commands], ["install", "watch", "watch", "watch"])

    def test_a_slow_hand_over_is_waited_for(self):
        service = self.begin(prepare=2.0)
        self.install(service)
        self.assertFalse(until(lambda: self.state(service)["state"] == "submitting" and self.state(service), "submitting")["submitted"])
        self.assert_whole(self.finish(service))

    def test_a_refusal_carries_the_consoles_code(self):
        service = self.begin(refuse=0x80B2116F)
        self.install(service)
        ended = self.finish(service)
        self.assertEqual((ended["code"], ended["result"], ended["submitted"]), ("refused", 0x80B2116F, False))
        self.assertIn("0x80B2116F", ended["message"])

    def test_an_error_is_read_from_either_word(self):
        for offset in (0x3C, 0xA0):
            with self.subTest(hex(offset)):
                service = self.begin(error_offset=offset, patience=0.5, tries=2)
                probe, _ = self.install(service)
                self.source.silent_until = time.monotonic() + 30
                ended = self.finish(service)
                self.assertEqual((ended["code"], ended["result"], ended["submitted"]), ("install", 0x80B22408, True))
                self.assertIn("status words", (service.folder / "service.log").read_text())
                self.tearDown(); self.setUp()

    def test_no_loader(self):
        service = self.begin()
        self.console.close()
        self.install(service)
        ended = self.finish(service)
        self.assertEqual((ended["code"], ended["submitted"]), ("loader", False))

    # ---- Restarts ----

    def test_a_killed_service_serves_the_same_install_again(self):
        service = self.begin(size=64 * MIB, tries=400, patience=5)
        self.source.pace = 0.01
        port = 19061
        probe, token = self.install(service, tuning={"port": port})
        until(lambda: self.state(service)["delivered"] > 12 * MIB, "progress")
        service.process.kill()
        service.process.wait()
        time.sleep(1)
        again = self.launch()
        self.source.pace = 0
        self.install(again, probe=probe, token=token, resume=True, tuning={"port": port})
        self.assert_whole(self.finish(again))
        self.assertEqual([command for command, _ in self.console.commands], ["install", "watch"], "never handed over twice")

    def test_a_resume_the_console_forgot(self):
        service = self.begin()
        probe = service.call("probe", url=self.source.url)["value"]
        self.install(service, probe=probe, resume=True)
        ended = self.finish(service)
        self.assertEqual((ended["state"], ended["code"]), ("failed", "gone"))
        self.assertEqual([command for command, _ in self.console.commands], ["watch"])

    def test_a_taken_port(self):
        import socket
        with socket.create_server(("127.0.0.1", 0)) as other:
            service = self.begin()
            self.install(service, tuning={"port": other.getsockname()[1]})
            ended = self.finish(service)
            self.assertEqual((ended["code"], ended["submitted"]), ("port", False))
            self.assertEqual(self.console.commands, [])

    # ---- Sources ----

    def test_a_link_that_expires_and_its_replacement(self):
        service = self.begin(size=64 * MIB)
        self.source.pace = 0.005
        self.install(service)
        until(lambda: self.state(service)["delivered"] > 8 * MIB, "progress")
        self.source.links = {"/fresh"}
        state = until(lambda: (lambda s: s["sourceGone"] and s)(self.state(service)), "the dead link is noticed")
        self.assertIn("403", state["sourceError"])
        asked = len(self.source.requests)
        time.sleep(1)
        self.assertLessEqual(len(self.source.requests) - asked, 2, "a dead link is not hammered")
        self.assertIsNone(self.state(service)["ended"], "the console is kept waiting, not failed")
        service.call("setSource", url=self.source.link("/fresh"))
        self.assert_whole(self.finish(service))

    def test_a_silent_source(self):
        service = self.begin(size=64 * MIB)
        self.source.pace = 0.005
        self.install(service)
        until(lambda: self.state(service)["delivered"] > 4 * MIB, "progress")
        self.source.silent_until = time.monotonic() + 4
        until(lambda: self.state(service)["waitingMs"] > 1000, "the wait is measured")
        self.assert_whole(self.finish(service))

    def test_a_busy_source_and_one_connection(self):
        service = self.begin(size=32 * MIB)
        self.source.limit = 1
        self.install(service)
        self.assert_whole(self.finish(service, 120))
        self.tearDown(); self.setUp()
        service = self.begin(size=32 * MIB)
        self.source.fault = lambda number, first: 429 if number % 5 == 4 else 500 if number % 7 == 6 else "short" if number % 6 == 5 else None
        self.install(service)
        self.assert_whole(self.finish(service, 120))

    def test_no_ranges_and_no_package(self):
        service = self.begin()
        self.source.fault = lambda number, first: "whole"
        self.assertEqual(service.call("probe", url=self.source.url)["value"]["code"], "range")
        self.source.fault = lambda number, first: "page"
        self.assertEqual(service.call("probe", url=self.source.url)["value"]["code"], "http")
        self.source.fault = lambda number, first: None
        answer = service.call("probe", url=self.source.link("/dead"))["value"]
        self.assertEqual((answer["code"], answer["httpStatus"]), ("http", 403))
        self.source.path.write_bytes(bytes(MIB))
        self.source.size = MIB
        self.assertEqual(service.call("probe", url=self.source.url)["value"]["code"], "package")
        self.assertEqual(service.call("probe", url="http://127.0.0.1:1/x")["value"]["code"], "network")

    def test_another_file_never_mixes_in(self):
        for swap in ("size", "bytes"):
            with self.subTest(swap):
                service = self.begin(size=64 * MIB)
                self.source.pace = 0.005
                self.install(service)
                until(lambda: self.state(service)["delivered"] > 8 * MIB, "progress")
                if swap == "size":
                    self.source.fault = lambda number, first: "longer"
                else:
                    other = self.root / "other.pkg"
                    fake_console.make_package(other, 64 * MIB, content_id="UP0001-CUSA04286_00-ANOTHERGAME00000", seed=3)
                    self.source.path, self.source.etag = other, lambda number: '"two"'
                ended = self.finish(service)
                self.assertEqual((ended["state"], ended["code"]), ("failed", "changed"))
                self.assertEqual(self.console.installer.wrong, 0, "no byte of the other file reached the console")
                self.tearDown(); self.setUp()

    def test_servers_that_name_the_same_file_differently(self):
        service = self.begin()
        self.source.etag = lambda number: f'"node-{number % 3}"'
        self.install(service)
        self.assert_whole(self.finish(service))

    def test_another_server_whose_start_cannot_be_read_is_no_other_file(self):
        service = self.begin(size=64 * MIB)
        self.source.pace = 0.005
        self.install(service)
        until(lambda: self.state(service)["delivered"] > 8 * MIB, "progress")
        # Another node answers with its own ETag, and fails the first times the file's start is read to compare.
        failures = [500, 503, "short"]
        self.source.etag = lambda number: '"node-2"'
        self.source.fault = lambda number, first: failures.pop(0) if first == 0 and failures else None
        self.assert_whole(self.finish(service, 90))
        self.assertEqual(failures, [], "the comparison was asked for again")

    def test_ranges_that_stop_working(self):
        service = self.begin(size=64 * MIB)
        self.source.pace = 0.005
        self.install(service)
        until(lambda: self.state(service)["delivered"] > 8 * MIB, "progress")
        self.source.fault = lambda number, first: "whole"
        until(lambda: self.state(service)["sourceGone"], "it is reported")
        self.source.fault = lambda number, first: None
        service.call("setSource", url=self.source.url)
        self.assert_whole(self.finish(service))

    def test_headers_redirects_and_the_speed_limit(self):
        service = self.begin(size=24 * MIB)
        self.source.wanted_header = ("Cookie", "session=abc")
        self.assertEqual(service.call("probe", url=self.source.url)["value"]["httpStatus"], 403)
        self.install(service, headers={"Cookie": "session=abc"})
        self.assert_whole(self.finish(service))
        self.assertNotIn("session=abc", (service.folder / "service.log").read_text())
        self.tearDown(); self.setUp()
        service = self.begin(size=24 * MIB)
        self.source.links = {"/target"}
        self.install(service, url=self.source.link("/redirect"))
        self.assert_whole(self.finish(service))
        self.assertLess(sum(path == "/redirect" for path, *_ in self.source.requests), 12, "the redirect is followed once, not for each block")
        self.tearDown(); self.setUp()
        service = self.begin(size=16 * MIB)
        service.call("rate", bytes=4 * MIB)
        began = time.monotonic()
        self.install(service)
        self.assert_whole(self.finish(service))
        self.assertGreater(time.monotonic() - began, 3, "the download speed limit holds here too")


def run_apart(names, jobs=4):
    """Each test in a process of its own, a few at a time: they mostly wait on slow sources. One build serves all."""
    env = {**os.environ, "PS5_REACT_TEST_SERVICE": str(build())}

    def one(name):
        began = time.monotonic()
        result = subprocess.run([sys.executable, __file__, f"LinkInstallTest.{name}"], env=env, capture_output=True, text=True)
        print(f"{'ok' if not result.returncode else 'FAILED'} {name} ({time.monotonic() - began:.1f} s)", flush=True)
        if result.returncode: print(result.stdout + result.stderr, flush=True)
        return result.returncode == 0

    with ThreadPoolExecutor(jobs) as pool:
        return all(list(pool.map(one, names)))


if __name__ == "__main__":
    if len(sys.argv) > 1:
        sys.exit(not unittest.main(exit=False, verbosity=1, argv=sys.argv).result.wasSuccessful())
    names = unittest.defaultTestLoader.getTestCaseNames(LinkInstallTest)
    if not names or not run_apart(names): sys.exit(1)
    print(f"PASS: {len(names)} tests, packages installed from their links, against a fake console and misbehaving sources")
