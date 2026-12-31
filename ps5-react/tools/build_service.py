# Copyright (C) 2026 Overdrive contributors
# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""pandora-service.elf: an app's service.js in the headless host (native/service), built as a payload for
the loader on 9021. Adapted from Overdrive's build_service.py.

The title's /app0 goes away when the app closes, so the ELF carries what the service reads there: the CA
bundle, the helper programs it starts and the app's locale files. The helpers are separate programs it
writes out and runs through the loader, as the app does with its own copies; UnRAR's code stays in
rar-extract. Other app resources (a catalog, say) are not packed: the ELF is sent whole at each start.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import subprocess
import sys

from common import ROOT, digest, resource_files, run
from rar_worker import depfile_inputs, up_to_date

ENTRY = "service.js"
OUTPUT = "pandora-service.elf"
HELPERS = ("browser-capture.elf", "pkg-installer.elf", "rar-extract.elf")
LOCALES = "i18n/locales/"
SHARED = ("host_api", "removals", "network", "network_api", "archives", "archive_preflight", "rar5_password",
          "archive_writer", "archive_api", "browser_capture_api", "package_api", "range_relay", "link_install", "link_api")


def assets(app_dir, config, certificates, helpers):
    """/app0 name -> file, for what the service may open there."""
    found = {"certs/cacert.pem": certificates, **{path.name: path for path in helpers}}
    for relative, path in resource_files(app_dir, config).items():
        if relative.as_posix().startswith(LOCALES): found[relative.as_posix()] = path
    return found


def write(path, content):
    """Keeps an unchanged file's time, so what includes it is not compiled again."""
    if not path.exists() or path.read_text() != content: path.write_text(content)


def generate(app_dir, embedded_react, files, work):
    """Bundles service.js and writes the sources that embed it and `files`; returns (assembly, identity)."""
    work.mkdir(parents=True, exist_ok=True)
    script = work / "service.bundle.js"
    run(["node", ROOT / "tools/bundle_service.mjs", embedded_react, app_dir / ENTRY, script], log=work / "bundle.log")
    blob, table, identity = bytearray(), [], hashlib.sha256(script.read_bytes())
    for name, path in sorted(files.items()):
        content = path.read_bytes()
        table.append(f"  {{{json.dumps(name)}, {len(blob)}, {len(content)}}},\n")
        identity.update(f"{name}\0{len(content)}\0".encode() + content)
        blob += content
    (work / "assets.bin").write_bytes(blob)
    write(work / "service.generated.hpp",
        "#pragma once\n#include <cstddef>\n"
        "struct ServiceAsset { const char* name; std::size_t offset, size; };\n"
        f"inline constexpr char kServiceIdentity[] = \"{identity.hexdigest()}\";\n"
        f"inline constexpr std::size_t kServiceBundleSize = {script.stat().st_size};\n"
        "inline constexpr ServiceAsset kServiceAssets[] = {\n" + "".join(table) + "};\n"
        "extern \"C\" const unsigned char kServiceBundle[], kServiceData[];\n")
    # QuickJS reads one byte past the script and wants it zero.
    symbols = "".join(
        f".globl {name}\n{name}:\n.incbin {json.dumps(str(path))}\n.byte 0\n.balign 16\n"
        for name, path in (("kServiceBundle", script), ("kServiceData", work / "assets.bin")))
    assembly = work / "assets.S"
    assembly.write_text(
        "#ifdef __APPLE__\n.section __TEXT,__const\n#define kServiceBundle _kServiceBundle\n"
        "#define kServiceData _kServiceData\n#else\n.section .rodata\n#endif\n.balign 16\n" + symbols)
    return assembly, identity.hexdigest()


def compile_all(sources, compilers, flags, objects, env=None):
    objects.mkdir(parents=True, exist_ok=True)
    c, cpp = compilers

    def one(item):
        index, source = item
        obj = objects / f"{index}-{source.name}.o"
        language = ([cpp, "-std=c++20", "-fno-exceptions", "-fno-rtti"] if source.suffix == ".cpp"
                    else [c, "-std=gnu11"] if source.suffix == ".c" else [c])
        depfile = obj.with_suffix(".d")
        command = [str(x) for x in (*language, *flags, "-MMD", "-MF", depfile, "-c", source, "-o", obj)]
        inputs = depfile_inputs(depfile)
        # The assembly embeds files its depfile does not name.
        if source.suffix != ".S" and inputs is not None and up_to_date(obj, command, inputs): return obj
        result = subprocess.run(command, capture_output=True, text=True, env=env)
        if result.returncode: raise RuntimeError(f"service {source.name}: {result.stderr[-6000:]}")
        obj.with_name(obj.name + ".cmd").write_text("\0".join(command))
        return obj

    with ThreadPoolExecutor(8) as pool:
        return list(pool.map(one, enumerate(sources)))


def check_imports(elf, sdk, env):
    """Every dynamic import must come from a library the ELF names: the linker allows a missing one, and the
    console would only show it as a service that does not start."""
    def symbols(path, which):
        lines = subprocess.check_output([sdk / "bin/prospero-nm", "-D", which, path], text=True, env=env).splitlines()
        return {line.split()[-1] for line in lines if line.strip()}
    libraries = ("libkernel_sys", "libSceLibcInternal", "libSceNet", "libSceSystemService")
    exported = set().union(*(symbols(sdk / f"target/lib/{name}.so", "--defined-only") for name in libraries))
    if missing := symbols(elf, "--undefined-only") - exported:
        raise RuntimeError(f"{elf.name} imports symbols no linked library has: {', '.join(sorted(missing)[:20])}")


def build(app_dir, config, generated, embedded_react, output, *, sdk, env, quickjs, quickjs_library, compat,
          port_includes, libraries, certificates, helpers):
    """The PS5 payload at `output`; returns what the build receipt records about it."""
    if not config.get("networking") or config.get("filesystemAccess") != "console":
        raise RuntimeError(f'{ENTRY} needs networking and filesystemAccess: "console" in app.json')
    work = output.parent / "service"
    files = assets(app_dir, config, certificates, helpers)
    assembly, identity = generate(app_dir, embedded_react, files, work)
    native = ROOT / "native"
    # The payload SDK has a libc of its own, so of the title's shims only the resolver is needed: it keeps
    # name lookups on libSceNet, as in the title.
    sources = [native / "service/main.cpp", native / "service/platform.cpp", assembly,
               *(native / f"shared/{name}.cpp" for name in SHARED),
               *(native / f"ps5/{name}.cpp" for name in ("browser_capture", "package_installer", "payload_loader", "service_launcher")),
               compat / "examples/pacbrew-curl/netdb.c"]
    includes = [work, generated, native / "service", native / "shared", native / "ps5", quickjs, *port_includes]
    flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-DPROSPERO=1", "-DPS5_REACT_HEADLESS=1",
             *[flag for path in includes for flag in ("-I", path)]]
    objects = compile_all(sources, (sdk / "bin/prospero-clang", sdk / "bin/prospero-clang++"), flags, work / "obj", env)
    unstripped = work / OUTPUT
    run([sdk / "bin/prospero-clang++", "-o", unstripped, *objects, "-Wl,--start-group", quickjs_library, *libraries,
         "-Wl,--end-group", "-lSceSystemService", "-lkernel_sys"], env=env, log=work / "link.log")
    check_imports(unstripped, sdk, env)
    run([sdk / "bin/prospero-strip", "-o", output, unstripped], env=env, log=work / "strip.log")
    return {"identity": identity, "elf_sha256": digest(output), "bundle_sha256": digest(work / "service.bundle.js"),
            "resources": {name: digest(path) for name, path in sorted(files.items())}, "hardware_tested": False}


def build_host(app_dir, config, work, certificates, helpers=()):
    """The same host and script as a desktop program, for tools/test_service.py."""
    from common import dependency, generated_config
    quickjs = dependency("quickjsSource")
    generated_config(config, work)
    assembly, _ = generate(app_dir, dependency("embeddedReact"), assets(app_dir, config, certificates, helpers), work)
    native = ROOT / "native"
    prefixes = [subprocess.check_output(["brew", "--prefix", name], text=True).strip()
                for name in ("libarchive", "xz", "openssl@3")] if sys.platform == "darwin" else []
    includes = [work, native / "service", native / "shared", *(f"{prefix}/include" for prefix in prefixes)]
    flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-DPS5_REACT_HEADLESS=1", "-isystem", quickjs,
             "-I", native / "ps5",  # async_log.hpp
             *[flag for path in includes for flag in ("-I", path)]]
    sources = [native / "service/main.cpp", native / "service/platform.cpp", assembly,
               *(native / f"shared/{name}.cpp" for name in SHARED),
               *(native / f"desktop/{name}.cpp" for name in ("browser_capture", "package_installer", "payload_loader", "rar_worker_process"))]
    engine = compile_all([quickjs / f"{name}.c" for name in ("quickjs", "libregexp", "libunicode", "dtoa")],
                         ("clang", "clang++"), ["-O2", "-w", "-D_GNU_SOURCE", "-funsigned-char"], work.parent / "quickjs-obj")
    output = work / "pandora-service"
    run(["clang++", "-pthread", "-o", output, *compile_all(sources, ("clang", "clang++"), flags, work / "obj"), *engine,
         *(f"-L{prefix}/lib" for prefix in prefixes), "-lcurl", "-larchive", "-llzma", "-lz", "-lcrypto"], log=work / "link.log")
    return output
