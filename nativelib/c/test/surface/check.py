#!/usr/bin/env python3
"""Judges the live frames of a surface.sh run: NRP answers, one JSON per line ("NRP " before it or not), with a PNG each.
usage: check.py answers.txt [folder for the pictures]"""
import base64, io, json, os, sys
from PIL import Image

frames, errors = [], []
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    at = line.find("{")
    if at < 0 or '"seq"' not in line:
        continue
    try:
        m = json.loads(line[at:])
    except ValueError:
        continue
    if m.get("type") == "error":
        errors.append(m.get("message"))
    if m.get("live") and m.get("png"):
        frames.append((m["seq"], Image.open(io.BytesIO(base64.b64decode(m["png"]))).convert("RGB")))
NAMES = {(255, 0, 0): "red", (0, 255, 0): "green", (0, 0, 255): "blue", (255, 255, 255): "white", (0, 0, 0): "bar"}


def runs(im, x):  # the column's colors from the top, (name, rows), the app's own parts as None
    out = []
    for y in range(im.height):
        n = NAMES.get(im.getpixel((x, y)))
        if out and out[-1][0] == n:
            out[-1][1] += 1
        else:
            out.append([n, 1])
    return out


def judge(im):
    """(right, the bar's row in the surface, the surface's rows); None: nothing drawn on it yet, so it is black."""
    left, right = runs(im, im.width // 4), runs(im, im.width * 3 // 4)
    names = [n for n, _ in left]
    if max((k for n, k in left if n == "bar"), default=0) > 50:
        return None
    if "red" not in names or "blue" not in names:
        return False, 0, 0
    rows = lambda r, n: sum(k for m, k in r if m == n)
    half, first = rows(left, "blue"), names.index("red")
    ok = half > 50 and first < names.index("blue") and rows(left, "red") == half - 8 == rows(right, "green")
    at = 0 if first and names[first - 1] == "bar" else left[first][1]  # the bar at the top, or after some red
    return ok, at, half * 2


bars, bad, drawn = set(), 0, 0
for seq, im in frames:
    if len(sys.argv) > 2:
        os.makedirs(sys.argv[2], exist_ok=True)
        im.save(os.path.join(sys.argv[2], "frame-%d.png" % seq))
    seen = judge(im)
    if not seen:
        print("%s frame %d: black" % ("FAIL" if drawn else "ok  ", seq))  # only before the library's first frame
        bad += drawn > 0
        continue
    ok, bar, height = seen
    drawn += 1
    bars.add(bar)
    bad += not ok
    print("%s frame %d: %dx%d, the surface %d rows, its bar at %d" % ("ok  " if ok else "FAIL", seq, *im.size, height, bar))
for e in errors:
    print("FAIL the renderer says: %s" % e)
moved = len(bars) > 1
print("%s the bar moves: %s" % ("ok  " if moved else "FAIL", sorted(bars)))
sys.exit(drawn < 3 or bad > 0 or bool(errors) or not moved)
