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


# ------------------------------------------------------------ system icons (ui.icon)
# Shared by every package: /usr/share/glyphex/icons/<name>.png

SYS = "rootfs/usr/share/glyphex/icons/"


@icon(SYS + "wifi.png")
def sys_wifi(c):
    for r, w in ((44, 9), (30, 9), (16, 9)):
        c.arc(50 - r, 74 - r, 50 + r, 74 + r, 225, 315, w)
    c.ellipse(43, 67, 57, 81)


@icon(SYS + "wifi_off.png")
def sys_wifi_off(c):
    for r, w in ((44, 7), (30, 7), (16, 7)):
        c.arc(50 - r, 74 - r, 50 + r, 74 + r, 225, 315, w)
    c.ellipse(44, 68, 56, 80)
    c.line([(16, 16), (84, 84)], 14, value=0)
    c.line([(16, 16), (84, 84)], 7)


@icon(SYS + "wifi_noconn.png")
def sys_wifi_noconn(c):
    for r, w in ((44, 7), (30, 7), (16, 7)):
        c.arc(50 - r, 74 - r, 50 + r, 74 + r, 225, 315, w)
    c.ellipse(44, 68, 56, 80)
    c.ellipse(60, 52, 98, 90, value=0)
    c.line([(68, 60), (90, 82)], 7)
    c.line([(90, 60), (68, 82)], 7)


@icon("packages/atrium/icons/usb.png")
def cat_usb(c):
    c.line([(50, 92), (50, 14)], 7)
    c.poly([(50, 4), (62, 20), (38, 20)])
    c.line([(50, 70), (24, 52), (24, 38)], 6)
    c.ellipse(16, 26, 32, 42)
    c.line([(50, 58), (76, 42), (76, 30)], 6)
    c.d.rectangle(c.p(68, 18, 84, 32), fill=255)
    c.ellipse(40, 82, 60, 98)


@icon(SYS + "sun.png")
def sys_sun(c):
    c.ellipse(32, 32, 68, 68)
    for k in range(8):
        a = k * math.pi / 4
        c.line([(50 + 27 * math.cos(a), 50 + 27 * math.sin(a)), (50 + 42 * math.cos(a), 50 + 42 * math.sin(a))], 7)


@icon(SYS + "back.png", 96)
def sys_back(c):
    c.line([(62, 18), (32, 50), (62, 82)], 10)


@icon(SYS + "close.png", 96)
def sys_close(c):
    c.line([(24, 24), (76, 76)], 10)
    c.line([(76, 24), (24, 76)], 10)


@icon(SYS + "bookmark.png")
def sys_bookmark(c):
    c.poly([(24, 8), (76, 8), (76, 92), (50, 70), (24, 92)])


@icon(SYS + "bookmark_outline.png")
def sys_bookmark_outline(c):
    c.poly([(24, 8), (76, 8), (76, 92), (50, 70), (24, 92)])
    c.poly([(32, 16), (68, 16), (68, 76), (50, 60), (32, 76)], value=0)


@icon(SYS + "note.png")
def sys_note(c):
    c.poly([(14, 10), (66, 10), (86, 30), (86, 90), (14, 90)])
    c.poly([(22, 18), (62, 18), (62, 34), (78, 34), (78, 82), (22, 82)], value=0)
    for y in (46, 58, 70):
        c.d.rectangle(c.p(30, y - 2, 70, y + 2), fill=255)


@icon(SYS + "highlight.png")
def sys_highlight(c):
    c.poly([(30, 62), (66, 18), (82, 32), (46, 76)])
    c.poly([(30, 62), (46, 76), (34, 86), (22, 74)])
    c.d.rectangle(c.p(10, 88, 90, 96), fill=255)


@icon(SYS + "dictionary.png")
def sys_dictionary(c):
    c.rrect(16, 8, 84, 92, 6)
    c.d.rectangle(c.p(24, 14, 78, 80), fill=0)
    c.d.rectangle(c.p(24, 84, 78, 88), fill=0)
    c.d.text(c.p(34, 20), "Aa", fill=255)
    c.line([(34, 40), (50, 24), (66, 40)], 7)
    c.line([(40, 34), (60, 34)], 6)
    for y in (54, 66):
        c.d.rectangle(c.p(32, y - 2, 70, y + 2), fill=255)


@icon(SYS + "search.png")
def sys_search(c):
    c.ellipse(12, 12, 66, 66, fill=False, width=10)
    c.line([(58, 58), (86, 86)], 13)



@icon(SYS + "contents.png")
def sys_contents2(c):
    for y in (22, 50, 78):
        c.ellipse(10, y - 6, 22, y + 6)
        c.rrect(32, y - 5, 90, y + 5, 4)


@icon(SYS + "text.png")
def sys_text(c):
    c.poly([(8, 86), (30, 20), (42, 20), (64, 86), (52, 86), (36, 36), (20, 86)])
    c.d.rectangle(c.p(22, 60, 50, 68), fill=255)
    c.poly([(60, 86), (74, 46), (82, 46), (96, 86), (88, 86), (78, 56), (68, 86)])


@icon(SYS + "shift.png", 96)
def sys_shift(c):
    c.poly([(50, 12), (88, 52), (66, 52), (66, 86), (34, 86), (34, 52), (12, 52)])
    c.poly([(50, 24), (75, 46), (60, 46), (60, 80), (40, 80), (40, 46), (25, 46)], value=0)


@icon(SYS + "shift_on.png", 96)
def sys_shift_on(c):
    c.poly([(50, 12), (88, 52), (66, 52), (66, 86), (34, 86), (34, 52), (12, 52)])


@icon(SYS + "backspace.png", 96)
def sys_backspace(c):
    c.poly([(30, 20), (92, 20), (92, 80), (30, 80), (6, 50)])
    c.poly([(33, 27), (85, 27), (85, 73), (33, 73), (15, 50)], value=0)
    c.line([(44, 36), (70, 64)], 7)
    c.line([(70, 36), (44, 64)], 7)


@icon(SYS + "enter.png", 96)
def sys_enter(c):
    c.line([(82, 18), (82, 60), (24, 60)], 8)
    c.poly([(8, 60), (32, 40), (32, 80)])


@icon(SYS + "keyboard_hide.png", 96)
def sys_kb_hide(c):
    c.rrect(8, 12, 92, 62, 8, fill=False, width=6)
    for y in (24, 36):
        for x in range(18, 86, 14):
            c.d.rectangle(c.p(x, y, x + 8, y + 6), fill=255)
    c.d.rectangle(c.p(30, 48, 70, 53), fill=255)
    c.poly([(36, 72), (64, 72), (50, 88)])


def star_points(cx, cy, r1, r2):
    pts = []
    for k in range(10):
        a = -math.pi / 2 + k * math.pi / 5
        r = r1 if k % 2 == 0 else r2
        pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


@icon(SYS + "star.png")
def sys_star(c):
    c.poly(star_points(50, 54, 46, 19))


@icon(SYS + "star_outline.png")
def sys_star_outline(c):
    c.poly(star_points(50, 54, 46, 19))
    c.poly(star_points(50, 54, 33, 12), value=0)


@icon(SYS + "pen.png")
def sys_pen(c):
    c.poly([(22, 70), (66, 26), (78, 38), (34, 82)])
    c.poly([(22, 70), (34, 82), (14, 88)])
    c.poly([(70, 22), (76, 16), (88, 28), (82, 34)])


@icon(SYS + "eraser.png")
def sys_eraser(c):
    c.poly([(12, 62), (52, 22), (88, 58), (60, 86), (36, 86)])
    c.poly([(22, 62), (40, 44), (66, 70), (56, 80), (38, 80)], value=0)
    c.d.rectangle(c.p(36, 88, 92, 93), fill=255)


@icon(SYS + "undo.png")
def sys_undo(c):
    c.arc(20, 26, 88, 86, 200, 450, 9)
    c.poly([(10, 26), (40, 22), (26, 50)])


@icon(SYS + "redo.png")
def sys_redo(c):
    c.arc(12, 26, 80, 86, 90, 340, 9)
    c.poly([(90, 26), (60, 22), (74, 50)])


@icon(SYS + "save.png")
def sys_save(c):
    c.rrect(10, 10, 90, 90, 8)
    c.d.rectangle(c.p(26, 10, 70, 36), fill=0)
    c.d.rectangle(c.p(56, 15, 64, 31), fill=255)
    c.d.rectangle(c.p(24, 50, 76, 82), fill=0)


@icon(SYS + "trash.png")
def sys_trash(c):
    c.rrect(14, 16, 86, 26, 3)
    c.rrect(38, 8, 62, 18, 3)
    c.poly([(20, 30), (80, 30), (74, 92), (26, 92)])
    for x in (38, 50, 62):
        c.d.rectangle(c.p(x - 2, 40, x + 2, 82), fill=0)


@icon(SYS + "plus.png")
def sys_plus(c):
    c.rrect(44, 12, 56, 88, 4)
    c.rrect(12, 44, 88, 56, 4)


@icon(SYS + "folder.png")
def sys_folder(c):
    c.poly([(8, 22), (38, 22), (46, 30), (92, 30), (92, 84), (8, 84)])


@icon(SYS + "lock.png", 96)
def sys_lock(c):
    c.arc(28, 10, 72, 54, 180, 360, 9)
    c.d.rectangle(c.p(28, 30, 33, 44), fill=255)
    c.d.rectangle(c.p(67, 30, 72, 44), fill=255)
    c.rrect(18, 42, 82, 90, 8)
    c.ellipse(44, 56, 56, 68, value=0)
    c.d.rectangle(c.p(47, 62, 53, 78), fill=0)


@icon(SYS + "usb.png")
def sys_usb(c):
    c.line([(50, 92), (50, 14)], 7)
    c.poly([(50, 4), (62, 20), (38, 20)])
    c.line([(50, 70), (24, 52), (24, 38)], 6)
    c.ellipse(16, 26, 32, 42)
    c.line([(50, 58), (76, 42), (76, 30)], 6)
    c.d.rectangle(c.p(68, 18, 84, 32), fill=255)
    c.ellipse(40, 82, 60, 98)


@icon(SYS + "computer.png")
def sys_computer(c):
    c.rrect(8, 12, 92, 70, 6)
    c.d.rectangle(c.p(15, 19, 85, 63), fill=0)
    c.poly([(40, 70), (60, 70), (64, 84), (36, 84)])
    c.rrect(26, 84, 74, 92, 3)


@icon(SYS + "refresh.png")
def sys_refresh(c):
    # two arcs chasing each other: "redraw the whole screen"
    c.arc(16, 16, 84, 84, 200, 330, 9)
    c.poly([(86, 22), (88, 52), (62, 40)])
    c.arc(16, 16, 84, 84, 20, 150, 9)
    c.poly([(14, 78), (12, 48), (38, 60)])


@icon("packages/notes/icon.png", 192)
def notes_icon(c):
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    c.poly([(24, 18), (64, 18), (78, 32), (78, 82), (24, 82)])
    c.poly([(30, 24), (60, 24), (60, 36), (72, 36), (72, 76), (30, 76)], value=0)
    for y in (46, 56, 66):
        c.d.rectangle(c.p(36, y - 2, 66, y + 2), fill=255)
    c.poly([(56, 76), (86, 46), (94, 54), (64, 84)])
    c.poly([(56, 76), (64, 84), (52, 88)])


@icon("packages/sketchpad/icon.png", 192)
def sketch_icon2(c):
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    c.poly([(28, 72), (68, 32), (78, 42), (38, 82)])
    c.poly([(28, 72), (38, 82), (22, 88)])
    c.d.line(c.p(62, 38, 72, 48), fill=0, width=int(3 * c.s))
    c.line([(20, 30), (30, 22), (40, 32), (50, 22)], 5)


@icon("packages/browser/icon.png", 192)
def browser_icon(c):
    # a globe: circle, equator, two latitudes, meridian ellipse
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    c.ellipse(20, 20, 80, 80, fill=False, width=6)
    c.ellipse(36, 20, 64, 80, fill=False, width=5)
    c.d.rectangle(c.p(20, 48, 80, 52), fill=255)
    c.d.rectangle(c.p(27, 33, 73, 36), fill=255)
    c.d.rectangle(c.p(27, 64, 73, 67), fill=255)
    c.d.rectangle(c.p(48, 20, 52, 80), fill=255)


if __name__ == "__main__":
    print("icons written")
