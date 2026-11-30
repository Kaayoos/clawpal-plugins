"""Run a plugin in the ClawPal display simulator on every screen size and look, and save PNGs.

    python tools/simulate.py plugins/iss_tracker --clawpal <ClawPal checkout> [--out DIR]

The simulator lives in ClawPal's main repository (tests/simulator) and builds with zig cc on
Windows (pip install ziglang; the main repo pins it in tests/simulator/requirements.txt). Its
build.py compiles a plugin from anywhere into itself (--plugin <folder>), with the plugin's
simulator/scene.c as the scene p_<id>, so nothing is copied into the checkout. This runs

    clawpal_sim.exe <frames> <look> - app p_<id>

for each size (profiles 0, 4 and 6: 800 x 480, 480 x 480, 320 x 240) and each look. The build
goes to <checkout>/.sim-output/plugin-<profile>, apart from ClawPal's own.

The scene (simulator/scene.c) can serve replies by URL, take the Wi-Fi away, move the display's
place and save several frames (tests/simulator/sim_plugins.h and sim_scene.h); without one, the
simulator opens the app, taps Trust, waits five seconds and saves one frame. Frames land in
<out>/<width>x<height>-<look>-<frame>.png. Standard library only.
"""
import argparse
import json
import pathlib
import shutil
import struct
import subprocess
import sys
import zlib

REPO = pathlib.Path(__file__).resolve().parents[1]
PROFILES = {0: "800x480", 4: "480x480", 6: "320x240"}
LOOKS = ["crab", "studio", "crabv2", "crastudio"]

def read_ppm(path):
    data = path.read_bytes()
    fields, pos = [], 0
    while len(fields) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        start = pos
        while not data[pos:pos + 1].isspace():
            pos += 1
        fields.append(data[start:pos])
    if fields[0] != b"P6" or fields[3] != b"255":
        raise ValueError(f"{path}: expected a binary 8-bit PPM")
    return int(fields[1]), int(fields[2]), data[pos + 1:]


def write_png(path, width, height, rgb):
    rows = b"".join(b"\0" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    chunk = lambda kind, body: struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("plugin")
    parser.add_argument("--clawpal", required=True, help="a checkout of ClawPal's main repository (nothing in it is changed)")
    parser.add_argument("--out", help="where the PNGs go (default: <plugin>/screenshots)")
    parser.add_argument("--profiles", type=int, nargs="*", default=list(PROFILES))
    parser.add_argument("--looks", nargs="*", default=LOOKS)
    args = parser.parse_args()
    plugin = pathlib.Path(args.plugin).resolve()
    clawpal = pathlib.Path(args.clawpal).resolve()
    spec = json.loads((plugin / "plugin.json").read_text(encoding="utf-8-sig"))
    pid = spec["id"]
    out = pathlib.Path(args.out).resolve() if args.out else plugin / "screenshots"
    out.mkdir(parents=True, exist_ok=True)
    failures, saved = [], []
    for profile in args.profiles:
        build_dir = clawpal / ".sim-output" / f"plugin-{profile}"
        build = subprocess.run([sys.executable, str(clawpal / "tests" / "simulator" / "build.py"), str(profile),
                                "--plugin", str(plugin), "--out", str(build_dir)])
        if build.returncode:
            sys.exit(f"the simulator did not build for profile {profile}")
        exe = build_dir / "clawpal_sim.exe"
        for look in args.looks:
            frames = build_dir / f"frames-{pid}" / look
            if frames.exists():
                shutil.rmtree(frames)
            frames.mkdir(parents=True)
            result = subprocess.run([str(exe), str(frames), look, "-", "app", f"p_{pid}"], timeout=600)
            if result.returncode:
                failures.append(f"{PROFILES.get(profile, profile)} {look}: the scene returned {result.returncode}")
            for ppm in sorted(frames.glob("*.ppm")):
                width, height, rgb = read_ppm(ppm)
                name = f"{width}x{height}-{look}-{ppm.stem.removeprefix('p_' + pid).lstrip('-') or 'app'}.png"
                write_png(out / name, width, height, rgb)
                saved.append(name)
    print(f"{len(saved)} screenshots in {out}")
    if failures:
        sys.exit("the plugin's scene failed:\n  " + "\n  ".join(failures))


if __name__ == "__main__":
    main()
