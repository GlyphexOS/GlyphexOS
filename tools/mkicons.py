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


APPS = REPO.parent / "GlyphexOS-apps"     # the app repository, cloned next to this one


def target(path):
    """Built-in packages live here; every other package is an app whose
    source is in GlyphexOS-apps (src/<app>/): its icon goes there, or nowhere
    if that repository is not checked out."""
    parts = Path(path).parts
    if parts[0] == "packages" and not (REPO / "packages" / parts[1] / "manifest.ini").exists():
        app = APPS / "src" / parts[1]
        return app.joinpath(*parts[2:]) if app.is_dir() else None
    return REPO / path


def icon(path, size=128):
    def deco(fn):
        c = Canvas(size)
        fn(c)
        out = target(path)
        if out is not None:
            c.save(out)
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


@icon("packages/greyscale/icon.png", 192)
def greyscale_icon(c):
    """A picture, half of it already reduced to clean bands of gray."""
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    c.d.pieslice(c.p(22, 22, 78, 78), 90, 270, fill=255)
    for i, v in enumerate((170, 110, 55)):
        c.d.pieslice(c.p(22, 22, 78, 78), -90 + i * 60, -90 + (i + 1) * 60, fill=v)
    c.ellipse(22, 22, 78, 78, fill=False, width=5)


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


# The fan fills its square like the other status icons do (0.8.1: it used
# to fill ~65% and looked smaller than the bell and the battery) and is
# centred vertically like them (0.8.2: its ink ran from 31 to 127 of 128 px,
# so it sat visibly lower than the bell, light and battery next to it).
WIFI_CY, WIFI_R = 77, (64, 43, 22)


def wifi_fan(c, w):
    for r in WIFI_R:
        c.arc(50 - r, WIFI_CY - r, 50 + r, WIFI_CY + r, 225, 315, w)
    c.ellipse(41, WIFI_CY - 9, 59, WIFI_CY + 9)


@icon(SYS + "wifi.png")
def sys_wifi(c):
    wifi_fan(c, 11)


@icon(SYS + "wifi_off.png")
def sys_wifi_off(c):
    wifi_fan(c, 9)
    c.line([(10, 12), (88, 90)], 16, value=0)
    c.line([(10, 12), (88, 90)], 8)


@icon(SYS + "wifi_noconn.png")
def sys_wifi_noconn(c):
    wifi_fan(c, 9)
    c.ellipse(58, 56, 100, 98, value=0)
    c.line([(67, 65), (91, 89)], 8)
    c.line([(91, 65), (67, 89)], 8)


# 0.14: the Wi-Fi fan with the VPN shield worked in (not a pasted square):
# a clear gap around the shield keeps both shapes readable at status-bar size
@icon(SYS + "wifi_vpn.png")
def sys_wifi_vpn(c):
    for r in (58, 39, 20):                       # the fan, a little smaller and to the left
        c.arc(42 - r, 74 - r, 42 + r, 74 + r, 225, 315, 10)
    c.ellipse(34, 66, 50, 82)
    shield = [(78, 50), (99, 57), (99, 74), (93, 88), (78, 99), (63, 88), (57, 74), (57, 57)]
    gap = [(78, 43), (106, 52), (106, 76), (98, 94), (78, 107), (58, 94), (50, 76), (50, 52)]
    c.poly(gap, 0)
    c.poly(shield)
    c.ellipse(73.5, 62, 82.5, 71, value=0)
    c.poly([(78, 66), (81.5, 85), (74.5, 85)], 0)


# 0.14: the browser's switch between turning pages and scrolling
@icon(SYS + "pages.png", 96)
def sys_pages(c):
    c.rrect(14, 8, 62, 88, 6, fill=False, width=7)
    c.line([(26, 30), (50, 30)], 6)
    c.line([(26, 48), (50, 48)], 6)
    c.line([(26, 66), (44, 66)], 6)
    c.poly([(70, 34), (92, 48), (70, 62)])


@icon(SYS + "scroll.png", 96)
def sys_scroll(c):
    c.rrect(22, 24, 74, 72, 6, fill=False, width=7)
    c.line([(34, 42), (62, 42)], 6)
    c.line([(34, 56), (56, 56)], 6)
    c.poly([(48, 2), (62, 18), (34, 18)])
    c.poly([(48, 94), (62, 78), (34, 78)])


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


# ------------------------------------------------------------ 0.5.1: files, editor, gallery, notifications, Matrix

@icon(SYS + "file.png")
def sys_file(c):
    c.poly([(20, 8), (62, 8), (82, 28), (82, 92), (20, 92)])
    c.poly([(62, 8), (62, 28), (82, 28)], value=0)
    c.poly([(66, 10), (66, 24), (80, 24)], value=0)


@icon(SYS + "file_text.png")
def sys_file_text(c):
    sys_file(c)
    for y in (42, 56, 70):
        c.d.rectangle(c.p(30, y, 72, y + 5), fill=0)


@icon(SYS + "image.png")
def sys_image(c):
    c.rrect(8, 16, 92, 84, 8)
    c.clear_rrect(15, 23, 85, 77, 4)
    c.poly([(18, 74), (40, 46), (56, 64), (66, 54), (82, 74)])
    c.ellipse(62, 28, 76, 42)


@icon(SYS + "book.png")
def sys_book(c):
    c.rrect(16, 8, 84, 92, 6)
    c.d.rectangle(c.p(24, 8, 28, 92), fill=0)
    c.d.rectangle(c.p(36, 24, 74, 30), fill=0)


@icon(SYS + "archive.png")
def sys_archive(c):
    c.rrect(14, 8, 86, 92, 6)
    for i, y in enumerate(range(12, 60, 8)):
        x = 46 if i % 2 == 0 else 54
        c.d.rectangle(c.p(x - 4, y, x + 4, y + 6), fill=0)
    c.rrect(40, 62, 60, 80, 3, fill=False, width=4)


@icon(SYS + "bell.png")
def sys_bell(c):
    c.d.pieslice(c.p(20, 12, 80, 72), 180, 360, fill=255)
    c.poly([(20, 42), (80, 42), (88, 76), (12, 76)])
    c.ellipse(40, 74, 60, 94)
    c.ellipse(44, 4, 56, 16)


@icon(SYS + "more.png")
def sys_more(c):
    for x in (20, 50, 80):
        c.ellipse(x - 9, 41, x + 9, 59)


@icon(SYS + "copy.png")
def sys_copy(c):
    c.rrect(30, 8, 88, 70, 6, fill=False, width=7)
    c.rrect(12, 30, 70, 92, 6)


@icon(SYS + "cut.png")
def sys_cut(c):
    c.ellipse(12, 60, 40, 88, fill=False, width=7)
    c.ellipse(60, 60, 88, 88, fill=False, width=7)
    c.line([(34, 64), (74, 10)], 7)
    c.line([(66, 64), (26, 10)], 7)


@icon(SYS + "paste.png")
def sys_paste(c):
    c.rrect(16, 14, 84, 94, 6, fill=False, width=7)
    c.rrect(34, 6, 66, 24, 4)
    for y in (44, 58, 72):
        c.d.rectangle(c.p(30, y, 70, y + 5), fill=255)


@icon(SYS + "emoji.png")
def sys_emoji(c):
    c.ellipse(8, 8, 92, 92, fill=False, width=7)
    c.ellipse(31, 32, 43, 46)
    c.ellipse(57, 32, 69, 46)
    c.arc(26, 30, 74, 76, 20, 160, 7)


@icon(SYS + "up.png")
def sys_up(c):
    c.line([(50, 86), (50, 18)], 9)
    c.line([(22, 46), (50, 18), (78, 46)], 9)


@icon(SYS + "home.png")
def sys_home(c):
    c.poly([(50, 8), (94, 48), (82, 48), (82, 90), (18, 90), (18, 48), (6, 48)])
    c.d.rectangle(c.p(42, 62, 58, 90), fill=0)


@icon(SYS + "sort.png")
def sys_sort(c):
    c.line([(30, 86), (30, 14)], 7)
    c.line([(14, 32), (30, 14), (46, 32)], 7)
    c.line([(70, 14), (70, 86)], 7)
    c.line([(54, 68), (70, 86), (86, 68)], 7)


@icon(SYS + "check.png")
def sys_check(c):
    c.line([(14, 52), (40, 78), (88, 24)], 10)


@icon(SYS + "select.png")
def sys_select(c):
    c.rrect(10, 10, 90, 90, 10, fill=False, width=7)
    c.line([(28, 52), (44, 68), (74, 34)], 9)


@icon(SYS + "rotate.png")
def sys_rotate(c):
    c.arc(14, 14, 86, 86, 300, 200, 8)
    c.poly([(8, 28), (34, 34), (20, 56)])


@icon(SYS + "zoom.png")
def sys_zoom(c):
    sys_search(c)


@icon(SYS + "info.png")
def sys_info(c):
    c.ellipse(8, 8, 92, 92, fill=False, width=8)
    c.ellipse(44, 22, 56, 34)
    c.rrect(44, 42, 56, 78, 3)


@icon(SYS + "chat.png")
def sys_chat(c):
    c.rrect(8, 12, 92, 72, 14)
    c.poly([(22, 70), (22, 92), (44, 70)])


@icon(SYS + "send.png")
def sys_send(c):
    c.poly([(8, 12), (92, 50), (8, 88), (18, 54), (56, 50), (18, 46)])


@icon(SYS + "attach.png")
def sys_attach(c):
    c.arc(30, 6, 70, 46, 180, 360, 7)
    c.line([(30, 26), (30, 70)], 7)
    c.line([(70, 26), (70, 66)], 7)
    c.arc(36, 52, 70, 88, 0, 180, 7)
    c.line([(50, 26), (50, 64)], 7)


@icon(SYS + "settings.png")
def sys_settings(c):
    for i in range(8):
        a = math.radians(i * 45)
        x, y = 50 + 36 * math.cos(a), 50 + 36 * math.sin(a)
        c.ellipse(x - 10, y - 10, x + 10, y + 10)
    c.ellipse(16, 16, 84, 84)
    c.ellipse(36, 36, 64, 64, value=0)


@icon(SYS + "person.png")
def sys_person(c):
    c.ellipse(30, 8, 70, 48)
    c.d.pieslice(c.p(12, 54, 88, 130), 180, 360, fill=255)


@icon(SYS + "shield.png")
def sys_shield(c):
    c.poly([(50, 6), (88, 20), (84, 58), (50, 94), (16, 58), (12, 20)])
    c.line([(32, 50), (46, 64), (70, 36)], 8, value=0)


@icon(SYS + "edit.png")
def sys_edit(c):
    sys_pen(c)


@icon("packages/files/icon.png", 192)
def files_icon(c):
    c.poly([(6, 20), (38, 20), (46, 28), (94, 28), (94, 86), (6, 86)])
    c.poly([(6, 38), (94, 38), (94, 86), (6, 86)], value=0)
    c.rrect(10, 42, 90, 82, 4)


@icon("packages/texteditor/icon.png", 192)
def editor_icon(c):
    c.rrect(14, 6, 78, 94, 8)
    for y in (22, 36, 50, 64):
        c.d.rectangle(c.p(24, y, 66, y + 6), fill=0)
    c.poly([(60, 84), (90, 30), (98, 36), (68, 90), (58, 94)])
    c.line([(60, 84), (90, 30)], 3, value=0)


@icon("packages/gallery/icon.png", 192)
def gallery_icon(c):
    c.rrect(4, 12, 96, 88, 10)
    c.clear_rrect(12, 20, 88, 80, 5)
    c.poly([(16, 76), (38, 44), (56, 66), (68, 54), (84, 76)])
    c.ellipse(62, 26, 78, 42)


@icon("packages/matrix/icon.png", 192)
def matrix_icon(c):
    c.rrect(6, 10, 94, 72, 16)
    c.poly([(22, 70), (22, 94), (46, 70)])
    for x in (30, 50, 70):
        c.ellipse(x - 7, 34, x + 7, 48, value=0)


# ------------------------------------------------------------ 0.6.x: dictionary, reading calendar, timer, downloads, Bible

@icon(SYS + "calendar.png")
def sys_calendar(c):
    c.rrect(10, 16, 90, 90, 8)
    c.d.rectangle(c.p(16, 34, 84, 84), fill=0)
    c.d.rectangle(c.p(26, 8, 34, 24), fill=255)
    c.d.rectangle(c.p(66, 8, 74, 24), fill=255)
    for r in range(3):
        for k in range(4):
            x, y = 22 + k * 16, 42 + r * 14
            c.d.rectangle(c.p(x, y, x + 9, y + 8), fill=255)


@icon(SYS + "stats.png")
def sys_stats(c):
    c.d.rectangle(c.p(10, 88, 90, 94), fill=255)
    for x, h in ((16, 30), (36, 56), (56, 42), (76, 74)):
        c.d.rectangle(c.p(x, 86 - h, x + 12, 86), fill=255)


@icon(SYS + "timer.png")
def sys_timer(c):
    c.ellipse(14, 18, 86, 90, fill=False, width=8)
    c.d.rectangle(c.p(42, 4, 58, 11), fill=255)
    c.d.rectangle(c.p(47, 8, 53, 18), fill=255)
    c.line([(50, 54), (50, 32)], 7)
    c.line([(50, 54), (66, 62)], 7)


@icon(SYS + "target.png")
def sys_target(c):
    c.ellipse(8, 8, 92, 92, fill=False, width=7)
    c.ellipse(26, 26, 74, 74, fill=False, width=7)
    c.ellipse(42, 42, 58, 58)


@icon(SYS + "download.png")
def sys_download(c):
    c.d.rectangle(c.p(44, 8, 56, 52), fill=255)
    c.poly([(24, 44), (76, 44), (50, 72)])
    c.d.rectangle(c.p(12, 80, 88, 90), fill=255)


@icon(SYS + "pause.png")
def sys_pause(c):
    c.rrect(22, 14, 42, 86, 4)
    c.rrect(58, 14, 78, 86, 4)


@icon(SYS + "play.png")
def sys_play(c):
    c.poly([(26, 12), (84, 50), (26, 88)])


@icon(SYS + "link.png")
def sys_link(c):
    c.rrect(6, 34, 56, 66, 16, fill=False, width=8)
    c.rrect(44, 34, 94, 66, 16, fill=False, width=8)
    c.d.rectangle(c.p(30, 46, 70, 54), fill=255)


@icon(SYS + "magnet.png")
def sys_magnet(c):
    c.arc(14, 10, 86, 82, 180, 360, width=18)
    c.d.rectangle(c.p(14, 44, 31, 76), fill=255)
    c.d.rectangle(c.p(69, 44, 86, 76), fill=255)
    c.d.rectangle(c.p(14, 78, 31, 92), fill=255)
    c.d.rectangle(c.p(69, 78, 86, 92), fill=255)


@icon(SYS + "highlighter.png")
def sys_highlighter(c):
    c.poly([(60, 10), (90, 40), (46, 84), (16, 54)])
    c.poly([(16, 58), (42, 84), (30, 92), (8, 92), (8, 70)])


@icon("packages/atrium/icons/reading.png")
def atrium_reading(c):
    sys_calendar(c)


@icon("packages/dictionary/icon.png", 192)
def dictionary_icon(c):
    c.rrect(12, 6, 88, 94, 8)
    c.d.rectangle(c.p(20, 6, 26, 94), fill=0)
    f = None
    c.poly([(44, 70), (56, 26), (64, 26), (76, 70), (68, 70), (65, 58), (55, 58), (52, 70)], value=0)
    c.poly([(57, 50), (63, 50), (60, 38)])


@icon("packages/downloads/icon.png", 192)
def downloads_icon(c):
    c.ellipse(6, 6, 94, 94)
    c.d.rectangle(c.p(43, 18, 57, 56), fill=0)
    c.poly([(24, 48), (76, 48), (50, 76)], value=0)
    c.d.rectangle(c.p(26, 80, 74, 86), fill=0)


@icon("packages/bible/icon.png", 192)
def bible_icon(c):
    c.rrect(14, 4, 86, 96, 8)
    c.d.rectangle(c.p(20, 4, 25, 96), fill=0)
    c.d.rectangle(c.p(50, 18, 60, 74), fill=0)
    c.d.rectangle(c.p(36, 32, 74, 42), fill=0)
    c.d.rectangle(c.p(26, 84, 86, 88), fill=0)



@icon("packages/store/icon.png", 192)
def store_icon(c):
    c.rrect(4, 4, 96, 96, 22, fill=False, width=6)
    # a shopping bag with a down arrow (get apps)
    c.rrect(22, 34, 78, 86, 8)
    c.arc(34, 16, 66, 50, 180, 360, 6)
    c.d.rectangle(c.p(46, 44, 54, 66), fill=0)
    c.poly([(36, 62), (64, 62), (50, 78)], value=0)


@icon(SYS + "store.png")
def sys_store(c):
    c.rrect(18, 32, 82, 90, 8)
    c.arc(32, 12, 68, 50, 180, 360, 7)
    c.d.rectangle(c.p(45, 44, 55, 66), fill=0)
    c.poly([(34, 62), (66, 62), (50, 80)], value=0)

if __name__ == "__main__":
    print("icons written")


# ------------------------------------------------------------ 0.9: clock icons (system) and the Clock app

@icon(SYS + "clock.png")
def sys_clock(c):
    c.ellipse(8, 8, 92, 92, fill=False, width=8)
    c.line([(50, 50), (50, 24)], 8)
    c.line([(50, 50), (70, 60)], 8)
    c.ellipse(45, 45, 55, 55)


@icon(SYS + "alarm.png")
def sys_alarm(c):
    c.ellipse(16, 20, 84, 88, fill=False, width=8)
    c.line([(50, 54), (50, 34)], 7)
    c.line([(50, 54), (64, 62)], 7)
    c.arc(2, 2, 36, 36, 180, 270, 8)          # the bells
    c.arc(64, 2, 98, 36, 270, 360, 8)
    c.line([(26, 82), (16, 94)], 7)           # feet
    c.line([(74, 82), (84, 94)], 7)


@icon(SYS + "stopwatch.png")
def sys_stopwatch(c):
    c.ellipse(14, 20, 86, 92, fill=False, width=8)
    c.d.rectangle(c.p(40, 2, 60, 10), fill=255)
    c.d.rectangle(c.p(46, 8, 54, 20), fill=255)
    c.line([(76, 22), (84, 14)], 7)
    c.poly([(50, 56), (46, 32), (54, 32)])
    c.ellipse(44, 50, 56, 62)


@icon(SYS + "globe.png")
def sys_globe(c):
    c.ellipse(8, 8, 92, 92, fill=False, width=7)
    c.ellipse(30, 8, 70, 92, fill=False, width=6)
    c.line([(50, 10), (50, 90)], 6)
    c.line([(12, 36), (88, 36)], 6)
    c.line([(12, 64), (88, 64)], 6)


@icon("packages/clock/icon.png", 192)
def clock_app(c):
    c.rrect(6, 6, 94, 94, 22)
    c.ellipse(16, 16, 84, 84, value=0)
    c.ellipse(22, 22, 78, 78)
    c.ellipse(26, 26, 74, 74, value=0)
    for k in range(12):
        a = k * math.pi / 6
        r0 = 18 if k % 3 else 15
        c.line([(50 + r0 * math.cos(a), 50 + r0 * math.sin(a)), (50 + 21 * math.cos(a), 50 + 21 * math.sin(a))], 3)
    c.line([(50, 50), (50, 32)], 5)
    c.line([(50, 50), (63, 57)], 4)
    c.ellipse(46, 46, 54, 54)


@icon("packages/hardcover/icon.png", 192)
def hardcover_app(c):
    # a closed hardcover book with a progress ribbon and a check mark
    c.rrect(14, 8, 86, 92, 8)
    c.clear_rrect(22, 16, 78, 84, 4)
    c.rrect(26, 20, 74, 80, 3)
    c.d.rectangle(c.p(14, 8, 24, 92), fill=255)
    c.line([(36, 52), (47, 63), (66, 38)], 9, value=0)
    c.poly([(62, 0), (74, 0), (74, 22), (68, 16), (62, 22)], value=255)


# ------------------------------------------------------------ Chess pieces (two-tone, GlyphexOS-apps/src/chess/pieces)

def chess_pieces():
    from PIL import ImageDraw as _D
    out = APPS / "src" / "chess" / "pieces"
    if not (APPS / "src" / "chess").is_dir():
        return
    out.mkdir(parents=True, exist_ok=True)
    S4 = 4
    N = 128

    def P(*xy):
        return [v * N * S4 / 100.0 for v in xy]

    def shape(kind, d, fill, line, detail):
        w = int(4.2 * N * S4 / 100)

        def poly(pts):
            d.polygon(P(*[c for p in pts for c in p]), fill=fill, outline=line)
            d.line(P(*[c for p in pts + [pts[0]] for c in p]), fill=line, width=w, joint="curve")

        def ell(x0, y0, x1, y1):
            d.ellipse(P(x0, y0, x1, y1), fill=fill, outline=line, width=w)

        def base():
            poly([(20, 92), (80, 92), (80, 84), (20, 84)])
        if kind == "p":
            poly([(30, 84), (70, 84), (62, 62), (38, 62)])
            poly([(36, 64), (64, 64), (58, 52), (42, 52)])
            ell(37, 22, 63, 48)
            base()
        elif kind == "r":
            poly([(30, 84), (70, 84), (66, 40), (34, 40)])
            poly([(26, 40), (74, 40), (74, 20), (64, 20), (64, 28), (55, 28), (55, 20), (45, 20), (45, 28), (36, 28), (36, 20), (26, 20)])
            d.line(P(34, 48, 66, 48), fill=detail, width=int(2.5 * N * S4 / 100))
            base()
        elif kind == "n":
            poly([(26, 84), (76, 84), (74, 60), (68, 40), (60, 24), (52, 16), (46, 22), (40, 22), (28, 34), (20, 48), (24, 56),
                  (32, 54), (42, 48), (44, 56), (34, 70)])
            d.ellipse(P(43, 30, 49, 36), fill=detail)
            d.line(P(52, 22, 64, 46), fill=detail, width=int(2.5 * N * S4 / 100))
            base()
        elif kind == "b":
            poly([(30, 84), (70, 84), (60, 66), (40, 66)])
            ell(33, 26, 67, 70)
            ell(44, 12, 56, 24)
            d.line(P(50, 36, 60, 48), fill=detail, width=int(3 * N * S4 / 100))
            base()
        elif kind == "q":
            poly([(26, 84), (74, 84), (82, 30), (66, 56), (60, 24), (50, 52), (40, 24), (34, 56), (18, 30)])
            for x, y in ((18, 28), (40, 22), (60, 22), (82, 28)):
                ell(x - 6, y - 6, x + 6, y + 6)
            ell(44, 12, 56, 24)
            d.line(P(30, 74, 70, 74), fill=detail, width=int(2.5 * N * S4 / 100))
            base()
        elif kind == "k":
            poly([(26, 84), (74, 84), (80, 50), (66, 38), (50, 46), (34, 38), (20, 50)])
            poly([(46, 36), (54, 36), (54, 26), (62, 26), (62, 18), (54, 18), (54, 8), (46, 8), (46, 18), (38, 18), (38, 26), (46, 26)])
            d.line(P(30, 74, 70, 74), fill=detail, width=int(2.5 * N * S4 / 100))
            base()

    for kind in "prnbqk":
        for color in "wb":
            img = Image.new("LA", (N * S4, N * S4), (0, 0))
            d = _D.Draw(img)
            fill = (255, 255) if color == "w" else (20, 255)
            line = (0, 255)
            detail = (0, 255) if color == "w" else (235, 255)
            shape(kind, d, fill, line, detail)
            img = img.resize((N, N), Image.LANCZOS)
            img.save(out / f"{color}{kind}.png")


chess_pieces()


@icon("packages/chess/icon.png", 192)
def chess_app(c):
    c.rrect(6, 6, 94, 94, 18)
    for r in range(4):
        for f in range(4):
            if (r + f) % 2:
                c.d.rectangle(c.p(14 + f * 18, 14 + r * 18, 32 + f * 18, 32 + r * 18), fill=0)
    c.ellipse(41, 22, 59, 40, value=0)
    c.poly([(36, 80), (64, 80), (56, 44), (44, 44)], value=0)
    c.ellipse(43, 24, 57, 38)
    c.poly([(40, 77), (60, 77), (53, 47), (47, 47)])
    c.d.rectangle(c.p(32, 78, 68, 86), fill=0)
    c.d.rectangle(c.p(35, 80, 65, 84), fill=255)


# ------------------------------------------------------------ games

@icon("packages/snake/icon.png", 192)
def snake_app(c):
    c.rrect(6, 6, 94, 94, 18)
    c.clear_rrect(12, 12, 88, 88, 14)
    c.line([(22, 76), (64, 76), (64, 52), (36, 52), (36, 32), (58, 32)], 10)
    c.ellipse(54, 25, 70, 39)
    c.ellipse(60, 29, 64, 33, value=0)
    c.ellipse(74, 24, 84, 34, fill=False, width=3)


@icon("packages/sudoku/icon.png", 192)
def sudoku_app(c):
    c.rrect(6, 6, 94, 94, 14, fill=False, width=6)
    for k in (36, 64):
        c.line([(k, 10), (k, 90)], 4)
        c.line([(10, k), (90, k)], 4)
    for (x, y) in ((22, 22), (50, 50), (78, 78), (78, 22), (22, 78)):
        c.ellipse(x - 7, y - 7, x + 7, y + 7)


@icon("packages/gomoku/icon.png", 192)
def gomoku_app(c):
    c.rrect(6, 6, 94, 94, 16)
    c.clear_rrect(10, 10, 90, 90, 12)
    for k in range(20, 90, 14):
        c.line([(k, 14), (k, 86)], 2)
        c.line([(14, k), (86, k)], 2)
    for i in range(5):
        c.ellipse(14 + i * 14, 72 - i * 14, 26 + i * 14, 84 - i * 14)
    for (x, y) in ((34, 34), (62, 62), (76, 34)):
        c.ellipse(x - 6, y - 6, x + 6, y + 6, fill=False, width=3)


SEGS = {"0": "abcdef", "2": "abged", "4": "fgbc", "8": "abcdefg"}


def seven_seg(c, x, y, w, h, digit, width=3):
    """A digit drawn from strokes, top-left (x, y), w x h."""
    m = y + h / 2
    pts = {"a": [(x, y), (x + w, y)], "b": [(x + w, y), (x + w, m)], "c": [(x + w, m), (x + w, y + h)],
           "d": [(x, y + h), (x + w, y + h)], "e": [(x, m), (x, y + h)], "f": [(x, y), (x, m)], "g": [(x, m), (x + w, m)]}
    for k in SEGS[digit]:
        c.line(pts[k], width)


@icon("packages/g2048/icon.png", 192)
def g2048_app(c):
    c.rrect(6, 6, 94, 94, 16)
    for i, d in enumerate("2048"):
        x, y = 13 + (i % 2) * 39, 13 + (i // 2) * 39
        c.clear_rrect(x, y, x + 35, y + 35, 6)
        seven_seg(c, x + 11, y + 8, 13, 19, d)


@icon("packages/minesweeper/icon.png", 192)
def minesweeper_app(c):
    c.ellipse(24, 24, 76, 76)
    for k in range(8):
        a = k * math.pi / 4
        c.line([(50 + 26 * math.cos(a), 50 + 26 * math.sin(a)), (50 + 42 * math.cos(a), 50 + 42 * math.sin(a))], 8)
    c.ellipse(36, 36, 48, 48, value=0)


@icon("packages/hangman/icon.png", 192)
def hangman_app(c):
    c.line([(16, 90), (66, 90)], 7)
    c.line([(28, 90), (28, 10)], 7)
    c.line([(28, 10), (72, 10)], 7)
    c.line([(68, 10), (68, 24)], 5)
    c.ellipse(58, 24, 78, 44, fill=False, width=5)
    c.line([(68, 44), (68, 68)], 5)
    c.line([(68, 50), (58, 60)], 5)
    c.line([(68, 50), (78, 60)], 5)
    c.line([(68, 68), (60, 82)], 5)
    c.line([(68, 68), (76, 82)], 5)


# ------------------------------------------------------------ 0.13: system icons and new apps


@icon(SYS + "bolt.png", 96)
def bolt(c):
    c.poly([(58, 6), (22, 56), (47, 56)])
    c.poly([(58, 6), (47, 56), (54, 42)])
    c.poly([(42, 94), (78, 44), (53, 44)])
    c.poly([(42, 94), (53, 44), (46, 58)])
    c.poly([(58, 6), (22, 56), (42, 56), (42, 94), (78, 44), (58, 44)])


@icon(SYS + "check_circle.png", 96)
def check_circle(c):
    c.ellipse(6, 6, 94, 94)
    c.line([(28, 52), (44, 68), (73, 34)], 10, 0)


@icon(SYS + "vpn.png", 96)
def vpn_icon(c):
    c.poly([(50, 4), (88, 18), (88, 48), (76, 74), (50, 96), (24, 74), (12, 48), (12, 18)])
    c.ellipse(39, 32, 61, 54, value=0)
    c.poly([(50, 44), (60, 74), (40, 74)], 0)


@icon(SYS + "rss.png", 96)
def rss_icon(c):
    c.ellipse(12, 70, 32, 90)
    c.arc(-36, 42, 60, 138, 270, 360, 11)
    c.arc(-66, 12, 90, 168, 270, 360, 11)


@icon(SYS + "tag.png", 96)
def tag_icon(c):
    c.poly([(8, 10), (50, 10), (94, 54), (54, 94), (8, 50)])
    c.ellipse(20, 22, 36, 38, value=0)


@icon(SYS + "layout.png", 96)
def layout_icon(c):
    for y in (10, 54):
        for x in (8, 38, 68):
            c.rrect(x, y, x + 24, y + 36, 4)


@icon("packages/calendar/icon.png", 192)
def calendar_app(c):
    c.rrect(8, 14, 92, 92, 12)
    c.clear_rrect(15, 38, 85, 85, 6)
    c.rrect(26, 6, 34, 26, 4)
    c.rrect(66, 6, 74, 26, 4)
    for r in range(3):
        for k in range(4):
            if (r, k) == (1, 2):
                c.rrect(22 + k * 15, 43 + r * 14, 35 + k * 15, 55 + r * 14, 3)
            else:
                c.ellipse(25 + k * 15, 46 + r * 14, 32 + k * 15, 53 + r * 14)


@icon("packages/feeds/icon.png", 192)
def feeds_app(c):
    c.rrect(6, 6, 94, 94, 18)
    c.ellipse(20, 66, 34, 80, value=0)
    for r, w in ((26, 8), (48, 8)):
        c.d.arc(c.p(20 - r, 80 - r, 20 + r, 80 + r), 270, 360, fill=0, width=int(w * c.s))


@icon("packages/quran/icon.png", 192)
def quran_app(c):
    # an eight-pointed star (rub el hizb) around an open book
    for rot in (0, 45):
        pts = []
        for k in range(4):
            a = math.radians(rot + 45 + 90 * k)
            pts.append((50 + 47 * math.cos(a) * (1.0), 50 + 47 * math.sin(a)))
        c.poly(pts)
    c.ellipse(22, 22, 78, 78, value=0)
    c.poly([(49, 40), (30, 34), (30, 62), (49, 69)])
    c.poly([(51, 40), (70, 34), (70, 62), (51, 69)])


@icon("packages/sefarim/icon.png", 192)
def sefarim_app(c):
    # a Torah scroll: two rollers and the parchment between them
    for x in (12, 74):
        c.rrect(x, 18, x + 14, 82, 4)
        c.rrect(x + 4, 4, x + 10, 96, 3)
        c.ellipse(x + 1, 2, x + 13, 14)
        c.ellipse(x + 1, 86, x + 13, 98)
    c.rrect(26, 24, 74, 76, 2, fill=False, width=4)
    for y in (34, 43, 52, 61):
        c.line([(36, y), (64, y)], 3)


@icon("packages/catalogs/icon.png", 192)
def catalogs_app(c):
    c.poly([(50, 4), (96, 30), (4, 30)])
    c.rrect(8, 34, 92, 41, 2)
    for x in (14, 34, 54, 74):
        c.rrect(x, 46, x + 12, 78, 2)
    c.rrect(8, 83, 92, 95, 3)


@icon("packages/mangadl/icon.png", 192)
def mangadl_app(c):
    c.rrect(8, 6, 92, 94, 8, fill=False, width=6)
    c.poly([(14, 12), (58, 12), (44, 46), (14, 46)])
    c.line([(64, 12), (50, 46)], 5)
    c.line([(50, 46), (88, 46)], 5)
    c.line([(14, 53), (88, 53)], 5)
    c.line([(50, 60), (50, 80)], 8)
    c.poly([(34, 72), (66, 72), (50, 90)])


@icon("packages/anilist/icon.png", 192)
def anilist_app(c):
    c.rrect(6, 6, 94, 94, 18)
    c.poly([(34, 26), (48, 26), (68, 76), (54, 76), (50, 65), (34, 65), (30, 76), (16, 76)], 0)
    c.poly([(41, 42), (37, 55), (46, 55)])
    c.clear_rrect(64, 26, 75, 66, 2)
    c.clear_rrect(64, 65, 86, 76, 2)


@icon("packages/checkers/icon.png", 192)
def checkers_app(c):
    c.rrect(6, 6, 94, 94, 14, fill=False, width=5)
    for r in range(4):
        for k in range(4):
            if (r + k) % 2:
                x, y = 11 + k * 19.5, 11 + r * 19.5
                c.rrect(x, y, x + 19.5, y + 19.5, 0)
    c.ellipse(27, 27, 73, 73, value=0)
    c.ellipse(31, 31, 69, 69)
    c.ellipse(38, 38, 62, 62, fill=False, width=3, value=0)


@icon("packages/go/icon.png", 192)
def go_app(c):
    c.rrect(6, 6, 94, 94, 14)
    for k in (24, 50, 76):
        c.line([(k, 14), (k, 86)], 2.5, 0)
        c.line([(14, k), (86, k)], 2.5, 0)
    for (x, y) in ((24, 24), (50, 50), (76, 50)):
        c.ellipse(x - 12, y - 12, x + 12, y + 12, value=0)
    for (x, y) in ((50, 24), (24, 50), (50, 76)):
        c.ellipse(x - 12, y - 12, x + 12, y + 12, value=0)
        c.ellipse(x - 9, y - 9, x + 9, y + 9)


@icon("packages/reversi/icon.png", 192)
def reversi_app(c):
    c.rrect(6, 6, 94, 94, 14, fill=False, width=5)
    c.line([(50, 8), (50, 92)], 3)
    c.line([(8, 50), (92, 50)], 3)
    c.ellipse(14, 14, 45, 45)
    c.ellipse(55, 55, 86, 86)
    c.ellipse(55, 14, 86, 45, fill=False, width=4)
    c.ellipse(14, 55, 45, 86, fill=False, width=4)


@icon("packages/wordtrail/icon.png", 192)
def wordtrail_app(c):
    for (x, y) in ((8, 8), (36, 8), (64, 8), (36, 36), (36, 64)):
        c.rrect(x, y, x + 26, y + 26, 5)
    c.ellipse(66, 66, 92, 92, fill=False, width=5)
    c.line([(60, 60), (72, 72)], 5)
    for (x, y) in ((21, 21), (49, 21), (77, 21), (49, 49), (49, 77)):
        c.ellipse(x - 5, y - 5, x + 5, y + 5, value=0)

