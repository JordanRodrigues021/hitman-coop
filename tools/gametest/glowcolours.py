# HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
# Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
# the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

"""Measures the colour of each glow type around the partner, from a game test's screenshots.

    python -I tools/gametest/glowcolours.py tools/gametest/results/<run>

instinct-glow-0.png has no glow; each instinct-glow-N.png has glow type N on the partner's
stand-in. The pixels that changed most against glow 0 are the silhouette: their average colour
and hue are printed (purple is a hue around 270-290 degrees).
"""
import colorsys, os, sys
from PIL import Image, ImageChops

run = sys.argv[1]
for prefix in ("glow", "instinct-glow"):
  print("==", prefix)
  base = Image.open(os.path.join(run, f"{prefix}-0.png")).convert("RGB")
  for n in range(1, 30):
      path = os.path.join(run, f"{prefix}-{n}.png")
      if not os.path.exists(path):
          continue
      img = Image.open(path).convert("RGB")
      diff = ImageChops.difference(img, base).convert("L")
      pix, dpix = img.load(), diff.load()
      w, h = img.size
      r = g = b = count = 0
      for y in range(0, h, 2):
          for x in range(0, w, 2):
              if dpix[x, y] > 40:
                  p = pix[x, y]
                  r += p[0]; g += p[1]; b += p[2]; count += 1
      if count < 50:
          print(f"{n:2}: no visible glow ({count} px changed)")
          continue
      r, g, b = r / count, g / count, b / count
      hue, light, sat = colorsys.rgb_to_hls(r / 255, g / 255, b / 255)
      print(f"{n:2}: {count:6} px  rgb({r:5.0f},{g:5.0f},{b:5.0f})  hue {hue * 360:5.0f}  sat {sat:.2f}")
