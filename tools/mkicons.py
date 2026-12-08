#!/usr/bin/env python3
"""Draw the icons of the bundled packages (black on transparent PNG).

Shapes are drawn at 4x and downsampled for smooth anti-aliased edges. Icons
are monochrome so packages can tint them (gx.screen.image(img, x, y, gray)).

Usage: tools/mkicons.py   (writes into packages/*/)
"""
import math
from pathlib import Path

from PIL import Image, ImageDraw

REPO = Path(__file__).resolve().parent.parent
SS = 4                                   # supersampling factor


class Canvas:
    def __init__(self, size):
        self.size = size
        self.s = size * SS / 100.0       # drawing units: 0..100
        self.img = Image.new("L", (size * SS, size * SS), 0)   # coverage
        self.d = ImageDraw.Draw(self.img)

    def p(self, *xy):
        return [v * self.s for v in xy]

    def rrect(self, x0, y0, x1, y1, r, fill=True, width=6):
        if fill:
            self.d.rounded_rectangle(self.p(x0, y0, x1, y1), radius=r * self.s, fill=255)
        else:
            self.d.rounded_rectangle(self.p(x0, y0, x1, y1), radius=r * self.s, outline=255,
                                     width=int(width * self.s))

    def clear_rrect(self, x0, y0, x1, y1, r):
        self.d.rounded_rectangle(self.p(x0, y0, x1, y1), radius=r * self.s, fill=0)

    def ellipse(self, x0, y0, x1, y1, fill=True, width=6, value=255):
        if fill:
            self.d.ellipse(self.p(x0, y0, x1, y1), fill=value)
        else:
            self.d.ellipse(self.p(x0, y0, x1, y1), outline=value, width=int(width * self.s))

    def line(self, pts, width=6, value=255):
        self.d.line(self.p(*[c for pt in pts for c in pt]), fill=value, width=int(width * self.s), joint="curve")
        r = width / 2
        for x, y in (pts[0], pts[-1]):
            self.ellipse(x - r, y - r, x + r, y + r, value=value)

    def poly(self, pts, value=255):
        self.d.polygon(self.p(*[c for pt in pts for c in pt]), fill=value)

    def arc(self, x0, y0, x1, y1, a0, a1, width=6):
        self.d.arc(self.p(x0, y0, x1, y1), a0, a1, fill=255, width=int(width * self.s))

    def save(self, path):
        alpha = self.img.resize((self.size, self.size), Image.LANCZOS)
        out = Image.new("LA", (self.size, self.size), 0)
        out.putalpha(alpha)
        path.parent.mkdir(parents=True, exist_ok=True)
        out.save(path, optimize=True)


def icon(path, size=128):
    def deco(fn):
        c = Canvas(size)
        fn(c)
        c.save(REPO / path)
        return fn
    return deco


# ------------------------------------------------------------ Atrium

@icon("packages/atrium/icon.png", 192)
def atrium_icon(c):
    c.rrect(4, 4, 96, 96, 22)
    # an arched doorway with columns (an atrium)
    c.d.rounded_rectangle(c.p(28, 34, 72, 84), radius=0, fill=0)
    c.d.pieslice(c.p(28, 12, 72, 56), 180, 360, fill=0)
    c.d.rectangle(c.p(36, 44, 46, 84), fill=255)
    c.d.rectangle(c.p(54, 44, 64, 84), fill=255)
    c.d.rectangle(c.p(20, 84, 80, 90), fill=0)


@icon("packages/atrium/icons/library.png")
def library(c):
    c.rrect(14, 16, 34, 86, 4)
    c.rrect(38, 16, 58, 86, 4)
    c.clear_rrect(18, 26, 30, 30, 1)
    c.clear_rrect(42, 26, 54, 30, 1)
    # leaning book
    c.poly([(62, 26), (78, 20), (96, 82), (80, 88)])
    c.d.line(c.p(10, 90, 92, 90), fill=255, width=int(5 * c.s))


@icon("packages/atrium/icons/apps.png")
def apps(c):
    for x in (14, 56):
        for y in (14, 56):
            c.rrect(x, y, x + 30, y + 30, 8)


@icon("packages/atrium/icons/settings.png")
def settings(c):
    cx = cy = 50
    for i in range(8):
        a = i * math.pi / 4
        pts = []
        for da, r in ((-0.20, 34), (-0.13, 45), (0.13, 45), (0.20, 34)):
            pts.append((cx + r * math.cos(a + da), cy + r * math.sin(a + da)))
        c.poly(pts)
    c.ellipse(16, 16, 84, 84)
    c.ellipse(36, 36, 64, 64, value=0)


@icon("packages/atrium/icons/sun.png", 96)
def sun(c):
    c.ellipse(32, 32, 68, 68)
    for i in range(8):
        a = i * math.pi / 4
        c.line([(50 + 26 * math.cos(a), 50 + 26 * math.sin(a)), (50 + 40 * math.cos(a), 50 + 40 * math.sin(a))], 7)


@icon("packages/atrium/icons/light.png")
def cat_light(c):
    sun.__wrapped__ if False else None
    c.ellipse(32, 32, 68, 68)
    for i in range(8):
        a = i * math.pi / 4
        c.line([(50 + 26 * math.cos(a), 50 + 26 * math.sin(a)), (50 + 40 * math.cos(a), 50 + 40 * math.sin(a))], 7)


@icon("packages/atrium/icons/book.png")
def cat_book(c):
    c.d.polygon(c.p(50, 26, 12, 18, 12, 78, 50, 86), fill=255)
    c.d.polygon(c.p(50, 26, 88, 18, 88, 78, 50, 86), fill=255)
    c.line([(50, 28), (50, 84)], 4, value=0)
    for y in (36, 48, 60):
        c.line([(20, y - 4), (42, y)], 3, value=0)
        c.line([(58, y), (80, y - 4)], 3, value=0)


@icon("packages/atrium/icons/battery.png")
def cat_battery(c):
    c.rrect(8, 28, 84, 72, 8, fill=False, width=7)
    c.rrect(84, 40, 94, 60, 3)
    c.rrect(18, 38, 58, 62, 3)


@icon("packages/atrium/icons/clock.png")
def cat_clock(c):
    c.ellipse(10, 10, 90, 90, fill=False, width=8)
    c.line([(50, 50), (50, 26)], 7)
    c.line([(50, 50), (68, 60)], 7)


@icon("packages/atrium/icons/device.png")
def cat_device(c):
    c.rrect(22, 6, 78, 94, 10, fill=False, width=7)
    c.rrect(30, 16, 70, 76, 3)
    c.ellipse(45, 81, 55, 89)


@icon("packages/atrium/icons/storage.png")
def cat_storage(c):
    c.rrect(10, 22, 90, 50, 8)
    c.rrect(10, 56, 90, 84, 8)
    c.ellipse(70, 31, 80, 41, value=0)
    c.ellipse(70, 65, 80, 75, value=0)


@icon("packages/atrium/icons/wifi.png")
def cat_wifi(c):
    for r, w in ((44, 8), (30, 8), (16, 8)):
        c.arc(50 - r, 70 - r, 50 + r, 70 + r, 225, 315, w)
    c.ellipse(44, 64, 56, 76)


@icon("packages/atrium/icons/info.png")
def cat_info(c):
    c.ellipse(8, 8, 92, 92)
    c.ellipse(44, 22, 56, 34, value=0)
    c.rrect(44, 42, 56, 78, 3)
    c.d.rounded_rectangle(c.p(44, 42, 56, 78), radius=3 * c.s, fill=0)


@icon("packages/atrium/icons/back.png", 96)
def back(c):
    c.line([(62, 18), (32, 50), (62, 82)], 10)


# ------------------------------------------------------------ sample apps

@icon("packages/sketchpad/icon.png", 192)
def sketch_icon(c):
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    # pencil
    c.poly([(28, 72), (68, 32), (78, 42), (38, 82)])
    c.poly([(28, 72), (38, 82), (22, 88)])
    c.d.line(c.p(62, 38, 72, 48), fill=0, width=int(3 * c.s))
    # squiggle
    c.line([(20, 30), (30, 22), (40, 32), (50, 22)], 5)


@icon("packages/sysmon/icon.png", 192)
def sysmon_icon(c):
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    c.line([(16, 56), (32, 56), (40, 36), (52, 74), (62, 46), (70, 56), (84, 56)], 6)


@icon("sdk/examples/hello/icon.png", 192)
def hello_icon(c):
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    c.d.polygon(c.p(24, 30, 76, 30, 76, 64, 46, 64, 32, 78, 34, 64, 24, 64), fill=255)


@icon("packages/lectern/icon.png", 192)
def lectern_icon(c):
    c.rrect(4, 4, 96, 96, 22)
    # an open book on a reading stand
    c.poly([(14, 34), (48, 42), (48, 74), (14, 66)], value=0)
    c.poly([(86, 34), (52, 42), (52, 74), (86, 66)], value=0)
    for y in (46, 54, 62):
        c.d.line(c.p(20, y - 5, 42, y), fill=255, width=int(2.5 * c.s))
        c.d.line(c.p(80, y - 5, 58, y), fill=255, width=int(2.5 * c.s))
    c.d.rectangle(c.p(46, 74, 54, 86), fill=0)
    c.d.rectangle(c.p(34, 84, 66, 90), fill=0)


if __name__ == "__main__":
    print("icons written")
