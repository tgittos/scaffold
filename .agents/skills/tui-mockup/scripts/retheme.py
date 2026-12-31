#!/usr/bin/env python3
"""Recolour a scaffold TUI screenshot with a new palette.

Usage:
  retheme.py IN.png OUT.png [--preset NAME] [--set ROLE=#rrggbb ...]

Roles (defaults are scaffold's real colours):
  bg       #000000  screen background
  band     #373737  user message band
  dim      #5e5e5e  secondary text, borders, footer
  text     #bbbbbb  body text
  white    #ffffff  bright/bold text
  accent   #00bbbb  cyan: prompt, links, pointers, spinner
  green    #00bb00  success / tool checkmarks / strings
  magenta  #bb00bb  numbers, syntax keywords
  yellow   #bbbb00  warnings
  red      #bb0000  errors

Presets:
  cyberpunk  deep purple-black, hot pink prompt, electric cyan, neon lime

Grey pixels are interpolated through bg -> band -> dim -> text -> white;
saturated pixels keep their ANSI hue and map to the matching role colour,
scaled by brightness so antialiasing survives. Requires Pillow (system python3).
"""

import argparse
import colorsys
import sys

ROLES = ("bg", "band", "dim", "text", "white", "accent", "green", "magenta", "yellow", "red")

BASE = {
    "bg": "#000000", "band": "#373737", "dim": "#5e5e5e", "text": "#bbbbbb",
    "white": "#ffffff", "accent": "#00bbbb", "green": "#00bb00",
    "magenta": "#bb00bb", "yellow": "#bbbb00", "red": "#bb0000",
}

PRESETS = {
    "cyberpunk": {
        "bg": "#08000f", "band": "#240b3d", "dim": "#6b5a8f", "text": "#c9f7ff",
        "white": "#ffffff", "accent": "#ff2bd6", "green": "#a6ff00",
        "magenta": "#00e5ff", "yellow": "#ffe600", "red": "#ff2a4d",
    },
}

GREY_SRC = (0x00, 0x37, 0x5e, 0xbb, 0xff)
GREY_ROLES = ("bg", "band", "dim", "text", "white")
HUE_ANCHORS = {"accent": 180, "green": 120, "magenta": 300, "yellow": 60, "red": 0}


def parse_hex(s):
    s = s.lstrip("#")
    if len(s) != 6:
        raise argparse.ArgumentTypeError(f"bad colour {s!r}, want #rrggbb")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def remap(px, palette):
    r, g, b = px
    mx, mn = max(px), min(px)
    if mx - mn < 18:  # greyscale: piecewise through the grey stops
        v = (r + g + b) / 3
        stops = [(s, palette[role]) for s, role in zip(GREY_SRC, GREY_ROLES)]
        for i in range(len(stops) - 1):
            if v <= stops[i + 1][0]:
                span = stops[i + 1][0] - stops[i][0]
                t = (v - stops[i][0]) / span if span else 0.0
                return lerp(stops[i][1], stops[i + 1][1], max(0.0, min(1.0, t)))
        return stops[-1][1]
    h, _, _ = colorsys.rgb_to_hls(r / 255, g / 255, b / 255)
    deg = h * 360
    role = min(HUE_ANCHORS, key=lambda k: min(abs(deg - HUE_ANCHORS[k]), 360 - abs(deg - HUE_ANCHORS[k])))
    scale = mx / 0xbb  # preserve antialiased brightness
    return tuple(min(255, int(c * scale)) for c in palette[role])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--preset", choices=sorted(PRESETS))
    ap.add_argument("--set", action="append", default=[], metavar="ROLE=#rrggbb",
                    help="override a single role (repeatable)")
    args = ap.parse_args()

    palette = {role: parse_hex(col) for role, col in BASE.items()}
    if args.preset:
        palette.update({role: parse_hex(col) for role, col in PRESETS[args.preset].items()})
    for item in args.set:
        if "=" not in item:
            ap.error(f"--set wants ROLE=#rrggbb, got {item!r}")
        role, col = item.split("=", 1)
        if role not in ROLES:
            ap.error(f"unknown role {role!r}; choose from {', '.join(ROLES)}")
        palette[role] = parse_hex(col)

    try:
        from PIL import Image
    except ImportError:
        sys.exit("retheme.py needs Pillow: run it with a python3 that has PIL installed")

    im = Image.open(args.input).convert("RGB")
    out = Image.new("RGB", im.size)
    pixels = im.get_flattened_data() if hasattr(im, "get_flattened_data") else im.getdata()
    out.putdata([remap(p, palette) for p in pixels])
    out.save(args.output)
    print(args.output)


if __name__ == "__main__":
    main()
