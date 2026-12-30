#!/usr/bin/env python3
"""Takes the pictures of the README and the landing page, of the made-up account.

    python3 tools/pictures.py build/bludcord [site/img]

Each is twice as fine as the window, as the page shows it larger than that on a big screen. Needs ImageMagick, and the
program with its fonts beside it.
"""
import os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

START = "sharp\nsize 1240 800\nwait 1800\n"
DONE = "\nmove 640 20\nwait 500\nshot "
# Where the settings have the looks, from left to right.
LOOKS = ["vein", "glass", "clear", "blood", "teams"]
# And where the colours are that each was made with: Dusk, Dusk, Ink, Blood, Teams.
COLOURS = ["667 248", "667 248", "722 248", "889 248", "833 297"]
SCENES = {
    "messages": "",
    "chain": "click 36 317\nwait 1200\nclick 180 270\nwait 1200\nmore That was it\nwait 500\npick Open chain\nwait 1200",
    "call": "click 180 498\nwait 1000\nclick 925 204\nwait 2500",
    "quick": "key ctrl+k\nwait 500\ntype s\nwait 500",
    **{f"look-{l}": f"click 285 765\nwait 500\nclick {COLOURS[i]}\nwait 300\nclick {353 + 66 * i} 273\nwait 500\nclick 1100 740\nwait 500" for i, l in enumerate(LOOKS)},
}


def magick(*a): subprocess.run(["magick", *map(str, a)], check=True, stdin=subprocess.DEVNULL)


def take(program, folder, name):
    with tempfile.TemporaryDirectory() as home:
        with open(f"{home}/play", "w") as f: f.write(START + SCENES[name] + DONE + f"{folder}/{name}.png\n")
        env = dict(os.environ, HOME=home, XDG_CONFIG_HOME=f"{home}/config", XDG_CACHE_HOME=f"{home}/cache")
        r = subprocess.run([program, "--demo", "--play", f"{home}/play"], env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)
    if r.returncode or not os.path.exists(f"{folder}/{name}.png"): sys.exit(f"{name}: {r.stderr.strip()}")


def in_strips(folder):
    """One window in all five looks, cut on the slant."""
    w, h, lean = 2480, 1600, 150
    edges = [560, 1060, 1540, 2010]
    out = ["-size", f"{w}x{h}", f"{folder}/look-{LOOKS[0]}.png"]
    for i, x in enumerate(edges):
        cut = f"polygon {x + lean},0 {w},0 {w},{h} {x - lean},{h}"
        out += ["(", f"{folder}/look-{LOOKS[i + 1]}.png", "(", "-size", f"{w}x{h}", "xc:black", "-fill", "white", "-draw", cut, ")", "-alpha", "off", "-compose", "CopyOpacity", "-composite", ")", "-compose", "over", "-composite"]
    for x in edges: out += ["-stroke", "#0a0a0a", "-strokewidth", "8", "-draw", f"line {x + lean},0 {x - lean},{h}"]
    magick(*out, f"{folder}/looks.png")


def main():
    program, to = os.path.abspath(sys.argv[1]), sys.argv[2] if len(sys.argv) > 2 else "site/img"
    os.makedirs(to, exist_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        with ThreadPoolExecutor(2) as pool: list(pool.map(lambda n: take(program, folder, n), SCENES))
        in_strips(folder)
        for name in ["messages", "chain", "call", "quick", "looks"]:
            magick(f"{folder}/{name}.png", "-strip", "-quality", 86, "-define", "webp:method=6", f"{to}/{name}.webp")


if __name__ == "__main__": main()
