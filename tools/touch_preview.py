#!/usr/bin/env python3
"""touch_preview.py SCREENSHOT OUT.png: draws TouchControls.java's button table over a picture of the game (Pixel 6,
914x411 dp) and fails if buttons overlap each other or leave the screen."""
import math, os, re, sys
from PIL import Image, ImageDraw, ImageFont
src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../android/java/com/witcherre/game/TouchControls.java")).read()
W, H, K = 914, 411, 2
B = [("Gear", 245, 26, 16, "MAIN"), ("Stick", 130, H - 120, 62, "MAIN")]
for m in re.finditer(r'new Button\("([^"|]+)\|([^"|]+)[^"]*", "\w+", .*?, (true|false), ([\d.]+), (true|false), ([\d.]+), ([\d.]+), (MAIN|MORE)\)', src):
    _, ru, right, dx, bottom, dy, size, ctx = m.groups()
    dx, dy = float(dx), float(dy)
    B.append((ru, W - dx if right == "true" else dx, H - dy if bottom == "true" else dy, float(size), ctx))
im = Image.open(sys.argv[1]).convert("RGB").resize((W * K, H * K))
d = ImageDraw.Draw(im, "RGBA")
f = ImageFont.truetype(os.popen("fc-match -f '%{file}' sans:lang=ru").read(), 15)
for n, x, y, r, c in B:
    d.ellipse([(x - r) * K, (y - r) * K, (x + r) * K, (y + r) * K], fill=(42, 33, 24, 150), outline=(184, 134, 59) if c == "MAIN" else (120, 160, 200), width=3)
    d.text((x * K, y * K), n, font=f, fill=(243, 230, 208), anchor="mm")
im.save(sys.argv[2])
bad = [(a[0], b[0]) for i, a in enumerate(B) for b in B[i + 1:] if math.hypot(a[1] - b[1], a[2] - b[2]) < a[3] + b[3] + 2]
bad += [(b[0], "screen edge") for b in B if not (b[3] <= b[1] <= W - b[3] and b[3] <= b[2] <= H - b[3])]
print(len(B), "controls; overlaps:", bad or "none")
sys.exit(bool(bad))
