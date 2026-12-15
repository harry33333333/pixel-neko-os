#!/usr/bin/env python3
"""Generate the small, original image fixtures used by tests/browser/reduced.

All artwork is produced procedurally with Pillow (no third-party images), so
the fixtures can be committed to the repository. Run from the repo root:

    python scripts/tests/gen_reduced_assets.py
"""
import os
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.normpath(os.path.join(HERE, "..", "..", "tests", "browser", "reduced", "assets"))
os.makedirs(OUT, exist_ok=True)


def sprite():
    # 64x32: two 32x32 icons, used with background-position for a Baidu-like sprite.
    im = Image.new("RGBA", (64, 32), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((2, 2, 30, 30), radius=8, fill=(255, 140, 0, 255))
    d.ellipse((9, 9, 23, 23), fill=(255, 255, 255, 255))
    d.ellipse((2, 2, 30, 30), outline=(200, 100, 0, 255), width=2)
    d.ellipse((35, 3, 61, 29), fill=(30, 100, 200, 255))
    d.ellipse((41, 9, 55, 23), fill=(255, 255, 255, 255))
    im.save(os.path.join(OUT, "sprite.png"))


def cover():
    # 320x180 "video cover": diagonal gradient + play triangle + caption bar.
    w, h = 320, 180
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            r = int(30 + 180 * (x / (w - 1)) * 0.55)
            g = int(60 + 120 * (y / (h - 1)))
            b = int(160 + 80 * (1 - x / (w - 1)))
            px[x, y] = (r, g, b)
    d = ImageDraw.Draw(im)
    d.polygon([(132, 58), (132, 122), (196, 90)], fill=(255, 255, 255))
    d.rectangle((0, 148, w, h), fill=(0, 0, 0))
    d.text((10, 154), "NEKO COVER 320x180", fill=(255, 255, 255))
    im.save(os.path.join(OUT, "cover.png"))


def photo_webp():
    # 240x135 WebP fixture (ststar landscape): sky, hills, sun.
    w, h = 240, 135
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            sky = y < 80
            if sky:
                t = y / 80.0
                px[x, y] = (int(120 + 100 * t), int(170 + 60 * t), int(235 - 30 * t))
            else:
                t = (y - 80) / 55.0
                px[x, y] = (int(40 + 60 * t), int(100 + 70 * t), int(50 + 30 * t))
    d = ImageDraw.Draw(im)
    d.ellipse((170, 18, 208, 56), fill=(255, 235, 120))
    d.polygon([(0, 135), (60, 78), (120, 135)], fill=(70, 110, 110))
    d.polygon([(70, 135), (150, 64), (240, 135)], fill=(50, 90, 90))
    im.save(os.path.join(OUT, "photo.webp"), "WEBP", quality=80)


def wide_bg():
    # 480x240 Bing-like backdrop: dusk sky + gradient overlay is done in CSS.
    w, h = 480, 240
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            t = y / (h - 1)
            r = int(25 + 180 * t * t)
            g = int(60 + 80 * t)
            b = int(130 - 20 * t)
            px[x, y] = (r, g, b)
    d = ImageDraw.Draw(im)
    for i in range(60):
        d.ellipse((30 + i * 7, 20 + (i * 37) % 70, 34 + i * 7, 24 + (i * 37) % 70), fill=(255, 255, 255))
    d.polygon([(0, 240), (120, 170), (260, 240)], fill=(40, 50, 90))
    d.polygon([(180, 240), (340, 150), (480, 240)], fill=(35, 40, 75))
    im.save(os.path.join(OUT, "backdrop.png"))
    im.save(os.path.join(OUT, "backdrop.jpg"), "JPEG", quality=82)


def logo():
    im = Image.new("RGBA", (170, 60), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((2, 2, 58, 58), radius=16, fill=(41, 112, 255, 255))
    d.ellipse((16, 20, 44, 40), fill=(255, 255, 255, 255))
    d.ellipse((21, 26, 29, 34), fill=(41, 112, 255, 255))
    d.ellipse((31, 26, 39, 34), fill=(41, 112, 255, 255))
    d.text((68, 20), "Neko", fill=(41, 112, 255, 255))
    im.save(os.path.join(OUT, "logo.png"))


def inline_svg():
    svg = '''<svg xmlns="http://www.w3.org/2000/svg" width="48" height="48" viewBox="0 0 48 48">
  <symbol id="ico-star" viewBox="0 0 24 24">
    <path d="M12 2l2.9 6.3 6.9.8-5.1 4.7 1.4 6.8L12 17.2 5.9 20.6l1.4-6.8L2.2 9.1l6.9-.8z"/>
  </symbol>
  <symbol id="ico-heart" viewBox="0 0 24 24">
    <path d="M12 21s-7.5-4.6-9.6-9.2C.8 8.2 3.1 4.5 6.8 4.5c2.1 0 3.7 1.1 5.2 2.9 1.5-1.8 3.1-2.9 5.2-2.9 3.7 0 6 3.7 4.4 7.3C19.5 16.4 12 21 12 21z"/>
  </symbol>
  <g fill="currentColor">
    <use href="#ico-star" x="0" y="0" width="24" height="24"/>
    <use href="#ico-heart" x="24" y="0" width="24" height="24"/>
  </g>
</svg>
'''
    with open(os.path.join(OUT, "icons-use.svg"), "w", encoding="utf-8") as f:
        f.write(svg)
    bg = '''<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64" viewBox="0 0 64 64">
  <rect width="64" height="64" fill="#eef4ff"/>
  <path d="M0 48 L16 32 L32 48 L48 24 L64 40 L64 64 L0 64 Z" fill="#bcd4ff"/>
  <circle cx="48" cy="16" r="8" fill="#ffcc66"/>
</svg>
'''
    with open(os.path.join(OUT, "bg-pattern.svg"), "w", encoding="utf-8") as f:
        f.write(bg)
    icon = '''<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 32 32">
  <rect width="32" height="32" rx="8" fill="#18a058"/>
  <path d="M9 16l5 5 9-10" fill="none" stroke="#fff" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/>
</svg>
'''
    with open(os.path.join(OUT, "icon-ok.svg"), "w", encoding="utf-8") as f:
        f.write(icon)


def main():
    sprite()
    cover()
    photo_webp()
    wide_bg()
    logo()
    inline_svg()
    print("generated reduced test assets in", OUT)


if __name__ == "__main__":
    sys.exit(main())
