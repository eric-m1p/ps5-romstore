"""The PS4 fake package to game folder prototype (native/shared/fake_package.cpp) on crafted packages, and on a real
one given as an argument."""
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/tests"))
import fake_packages as fake

PATTERN = bytes(range(256)) * 512
NOISE = random.Random(1).randbytes(900_000)
GAME = {"eboot.bin": b"\x4f\x15\x3d\x1d" + PATTERN, "sce_module": {"libc.prx": b"module"},
        "sce_sys": {"keystone": b"key" * 32, "about": {"right.sprx": b"right"}},
        "data": {"noise.bin": NOISE, "zeros.bin": bytes(300_000), "empty": b"", "deep": {"er": {"file": PATTERN + b"end"}},
                 **{f"level{i:03}.dat": bytes([i]) * (i * 37) for i in range(200)}}}
ENTRIES = {"param.sfo": (0x1000, b"\0PSF" + bytes(60)), "icon0.png": (0x1200, b"\x89PNG icon"), "trophy/trophy00.trp": (0x1400, b"trophies"),
           "nptitle.dat": (0x402, b"secret")}


def files_of(tree, prefix=""):
    for name, value in tree.items():
        if isinstance(value, dict): yield from files_of(value, f"{prefix}{name}/")
        else: yield prefix + name, value


def main():
    prefix = subprocess.check_output(["brew", "--prefix", "openssl@3"], text=True).strip() if sys.platform == "darwin" else "/usr"
    library = f"{prefix}/lib/libcrypto.dylib" if sys.platform == "darwin" else "libcrypto.so"
    with tempfile.TemporaryDirectory(prefix="ps5-react-package-") as tmp:
        root = Path(tmp)
        client = root / "client"
        # Built as the app is, without exceptions, and with the sanitizers: every number in a package is untrusted.
        subprocess.run(["clang++", "-std=c++20", "-O1", "-g", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-I", ROOT / "native/shared", "-I", f"{prefix}/include",
                        ROOT / "tools/tests/fake_package_client.cpp", ROOT / "native/shared/fake_package.cpp", "-L", f"{prefix}/lib",
                        "-lcrypto", "-lz", "-o", client], check=True)

        def convert(name, content=None):
            package, folder = root / f"{name}.pkg", root / name
            if content is not None: package.write_bytes(content)
            done = subprocess.run([client, package, folder], capture_output=True, text=True, errors="replace", timeout=60)
            assert "Sanitizer" not in done.stderr and "runtime error" not in done.stderr, done.stderr[:2000]
            return done.stdout.split("\n"), folder

        expected = dict(files_of(GAME)) | {f"sce_sys/{name}": data for name, (_, data) in ENTRIES.items() if name != "nptitle.dat"}
        for name, options in {"deflated": {}, "stored": {"level": 0}, "plain": {"compress": False}, "newer": {"newer": True},
                              "wide": {"outer_block": 0x10000, "inner_block": 0x10000}}.items():
            out, folder = convert(name, fake.package(library, GAME, ENTRIES, encrypted_entry="nptitle.dat", **options))
            assert out[0] == "" and out[1] == "TEST00001", (name, out)
            written = {str(path.relative_to(folder)): path.read_bytes() for path in folder.rglob("*") if path.is_file()}
            assert written == expected, (name, {k for k in written.keys() | expected.keys() if written.get(k) != expected.get(k)})
            assert out[5].split() == ["nptitle.dat"]
            compressed, inflated = out[4].split()
            assert compressed == str(int(name != "plain")) and (int(inflated) > 0) == (name not in ("stored", "plain")), (name, out[4])
            assert os.access(folder / "eboot.bin", os.X_OK) and not os.access(folder / "sce_sys/param.sfo", os.X_OK)

        def refused(name, words, content=None):
            out, folder = convert(name, content)
            assert words in out[0], (name, out[0])
            assert name == "deflated" or not folder.exists()
            assert not Path(f"{folder}.converting").exists(), name
        good = (root / "deflated.pkg").read_bytes()
        refused("deflated", "already exists")
        refused("retail", "Not a fake package", fake.package(library, GAME, ENTRIES, passcode="A" * 32))
        refused("ps5", "Not a PS4 package", b"\x7fFIH" + good[4:])
        refused("cut", "cut short", good[:-0x20000])
        refused("update", "not a game", fake.package(library, {"data.bin": b"x"}, ENTRIES))
        refused("escape", "folders", fake.package(library, {**GAME, "..\\evil": b"x"}, ENTRIES))
        refused("entry", "outside its folder", fake.package(library, GAME, {**ENTRIES, "../../evil": (0x1201, b"x")}))
        refused("per-file", "one by one", fake.package(library, GAME, ENTRIES, inner_flag=True))
        generator = random.Random(5)
        small = fake.package(library, {"eboot.bin": b"x", "sce_sys": {"keystone": b"k"}}, ENTRIES)
        for i in range(60):
            broken = bytearray(small)
            for _ in range(generator.randrange(1, 5)):
                at = generator.choice((generator.randrange(0x480), 0x1000 + generator.randrange(512), generator.randrange(len(broken))))
                broken[at] = generator.randrange(256)
            convert(f"broken{i}", bytes(broken))
        for number, path in enumerate(sys.argv[1:]):
            real = root / f"real{number}"
            done = subprocess.run([client, path, real], capture_output=True, text=True, timeout=300)
            assert done.returncode == 0, done.stdout + done.stderr[:2000]
            assert (real / "eboot.bin").exists() and (real / "sce_sys/param.sfo").exists()
            print(f"real package: {done.stdout.split(chr(10))[1:5]}")
    print("PASS: fake packages to game folders: deflated, stored and plain images, scattered blocks, refusals, damaged packages")


if __name__ == "__main__":
    main()
