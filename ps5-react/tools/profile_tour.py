# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""Drive an app's preview through a scripted tour and report every frame's cost, step by step.

  profile_tour.py build --app-dir <dir> [--render 3840x2160]        several sizes can build at once
  profile_tour.py run --tour <tour.json> --out <dir> [--render 3840x2160] [--seed <dir>] [--shots]
  profile_tour.py console --tour <tour.json> --title <dist/PPSAxxxxx>  add the tour to a built title, for a
                                     test deploy: GPU canvas on one launch, software backend on the next
  profile_tour.py report <out dir> [<out dir> ...]

The tour is a list of {"name", "do": ["press right", "wait 800", ...]} steps; `do` takes the control
channel's commands (tools/ps5_drive.py). --render builds a copy of the app at that render size. --seed is
copied into the preview's data folder (download0, cache0) first. Run one tour at a time: another preview
takes the CPU it measures. Desktop times rank costs against each
other; they say nothing of a console's speed.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
SLOW = re.compile(r"slow frame: ([\d.]+)ms \| js=([\d.]+).*? layout=([\d.]+) raster=([\d.]+) \(prepass=([\d.]+) "
                  r"render=([\d.]+) blit=([\d.]+) sweep=([\d.]+)\) present=([\d.]+) other=([\d.]+) \| dirty=\S+ (\d+)kpx blit=(\d+)kpx")
CANVAS = re.compile(r"canvas: inst=(\d+) draws=(\d+) groups=(\d+) moves=\d+ payload=(\d+)kpx cover=(\d+)kpx image=(\d+)kpx gpu=(\d+)us gl=(\d+)MiB")
CANVAS_FIELDS = ("inst", "draws", "groups", "payload_kpx", "cover_kpx", "image_kpx", "gpu_us", "gl_mib")
FIELDS = ("total", "js", "layout", "raster", "prepass", "render", "blit", "sweep", "present", "other", "dirty_kpx", "blit_kpx")


def app_copy(args):
    """The app at the asked render size, under a name of its own so its build and data folders are its own."""
    app = Path(f"/tmp/ps5-tour/tour-{args.render or 'asis'}").resolve()  # /tmp is a link on macOS; the className compiler compares real paths
    if args.command == "build":
        shutil.rmtree(app, ignore_errors=True)
        shutil.copytree(Path(args.app_dir).resolve(), app, ignore=shutil.ignore_patterns("node_modules"))
        if args.render:
            config = json.loads((app / "app.json").read_text())
            config["render"] = dict(zip(("width", "height"), map(int, args.render.split("x"))))
            (app / "app.json").write_text(json.dumps(config))
    return app


def build(args):
    from cli import desktop
    desktop(app_copy(args))


def run(args):
    out = Path(args.out).resolve()
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    socket = f"/tmp/tour-{os.getpid()}.sock"
    os.environ.update(PS5_DRIVE_SOCKET=socket, PS5_REACT_SLOW_FRAME_MS="1", PS5_REACT_SLOW_FRAME_LINES="1000")
    import ps5_drive as drive
    from cli import ROOT, sandbox
    app = app_copy(args)
    root = sandbox(app)
    if args.seed:
        for mount in ("download0", "cache0"):
            shutil.rmtree(root / mount, ignore_errors=True)
            if (Path(args.seed) / mount).exists(): shutil.copytree(Path(args.seed) / mount, root / mount)
    built = ROOT / ".build" / app.name
    drive.desktop = lambda _: ([built / "desktop/ps5-react-preview", built / "generated/app.bundle.js"], built / "desktop")
    log = Path(socket + ".log")
    result = []
    try:
        drive.start(app)
        for step in json.loads(Path(args.tour).read_text()):
            begin = log.stat().st_size
            for command in step["do"]:
                reply = drive.send(command, timeout=60)
                if reply.startswith(("not found", "error")): print(f"{step['name']}: {command}: {reply}")
            with open(log, errors="replace") as file:
                file.seek(begin)
                text = file.read()
            frames = []
            for line in text.splitlines():
                if m := SLOW.search(line): frames.append(dict(zip(FIELDS, map(float, m.groups()))))
                elif frames and (m := CANVAS.search(line)): frames[-1].update(zip(CANVAS_FIELDS, map(float, m.groups())))
            result.append({"name": step["name"], "frames": frames})
            if args.shots: drive.send(f"shot {out / (step['name'] + '.bmp')} full", timeout=60)
    finally:
        drive.stop()
        shutil.copy(log, out / "app.log")
        (out / "frames.json").write_text(json.dumps(result))
    report([out])


def script(tour):
    steps = []
    for step in json.loads(Path(tour).read_text()):
        steps.append("mark:" + step["name"])
        for command in step["do"]:
            verb, _, value = command.partition(" ")
            steps.append(value if verb == "press" else f"{verb}:{value}")
    return " ".join([*steps, "mark:end", "wait:500", "quit"])


def console(args):
    text = script(args.tour)
    if len(text) >= 4096: raise SystemExit("The console reads at most 4095 bytes of script")
    dev = Path(args.title) / "dev"
    dev.mkdir(exist_ok=True)
    (dev / "input-script.txt").write_text(text)
    (dev / "gpu-canvas.txt").write_text("alternate")
    print(f"{dev}: launch the title twice, then take its app.log")


def quantile(values, q):
    return sorted(values)[min(len(values) - 1, int(len(values) * q))] if values else 0.0


def report(folders):
    for folder in folders:
        print(f"\n## {folder}\nwork = js + layout + raster + present, without the wait for vsync; ms a frame, frames that repainted")
        print(f"{'step':<18}{'n':>5}{'work avg':>9}{'p95':>7}{'max':>7} |{'js':>6}{'lay':>5}{'render':>7}{'blit':>6}{'pres':>6}"
              f" | worst: js layout render blit present | {'dirty Mpx':>9}{'blit Mpx':>9}{'max':>6}")
        for step in json.loads((Path(folder) / "frames.json").read_text()):
            frames = [f for f in step["frames"] if f["dirty_kpx"] > 0]
            if not frames: print(f"{step['name']:<18}{0:>5}"); continue
            work = lambda f: f["js"] + f["layout"] + f["raster"] + f["present"]
            mean = lambda k: statistics.fmean(f[k] for f in frames)
            works = [work(f) for f in frames]
            worst = max(frames, key=work)
            print(f"{step['name']:<18}{len(frames):>5}{statistics.fmean(works):>9.1f}{quantile(works, .95):>7.1f}{max(works):>7.1f} |"
                  f"{mean('js'):>6.1f}{mean('layout'):>5.1f}{mean('render'):>7.1f}{mean('blit'):>6.1f}{mean('present'):>6.1f} | "
                  f"{worst['js']:.1f} {worst['layout']:.1f} {worst['render']:.1f} {worst['blit']:.1f} {worst['present']:.1f} | "
                  f"{mean('dirty_kpx') / 1000:>9.2f}{mean('blit_kpx') / 1000:>9.2f}{max(f['blit_kpx'] for f in frames) / 1000:>6.1f}"
                  + (f" | canvas inst {max(f['inst'] for f in frames):.0f} draws {max(f['draws'] for f in frames):.0f}"
                     f" payload {max(f['payload_kpx'] for f in frames) / 1000:.2f} cover {max(f['cover_kpx'] for f in frames) / 1000:.1f} Mpx"
                     f" gpu {mean('gpu_us') / 1000:.1f}/{max(f['gpu_us'] for f in frames) / 1000:.1f} ms gl {max(f['gl_mib'] for f in frames):.0f} MiB"
                     if "inst" in frames[0] else ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    make = commands.add_parser("build")
    make.add_argument("--app-dir", required=True)
    one = commands.add_parser("run")
    for flag in ("--tour", "--out"): one.add_argument(flag, required=True)
    one.add_argument("--seed"); one.add_argument("--shots", action="store_true")
    for command in (make, one): command.add_argument("--render")
    deploy = commands.add_parser("console")
    for flag in ("--tour", "--title"): deploy.add_argument(flag, required=True)
    commands.add_parser("report").add_argument("folders", nargs="+")
    args = parser.parse_args()
    {"build": build, "run": run, "console": console, "report": lambda a: report(a.folders)}[args.command](args)


if __name__ == "__main__":
    main()
