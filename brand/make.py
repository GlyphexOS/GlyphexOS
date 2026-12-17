#!/usr/bin/env python3
"""The logo files, all from one outline.  brand/make.py   (needs fonttools; ImageMagick for the PNGs)

The mark is the hexagon of the boot screen (userspace/ui/splash.c has the same points): one line
that folds into a G. The name is set in Noto Sans Bold, the typeface of the interface."""
import subprocess
from pathlib import Path
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

HERE = Path(__file__).resolve().parent
MARK = [(207, 56.3), (128, 10.7), (26.4, 69.3), (26.4, 186.7), (128, 245.3), (229.6, 186.7), (229.6, 113), (128, 113),
        (128, 143), (199.6, 143), (199.6, 169.3), (128, 210.7), (56.4, 169.3), (56.4, 86.7), (128, 45.3), (207, 90.9)]
INK, PAPER = "#141414", "#ffffff"


def poly(scale=1.0, dx=0.0, dy=0.0):
    return "M" + "L".join(f"{round(x * scale + dx, 2):g} {round(y * scale + dy, 2):g}" for x, y in MARK) + "Z"


def words(text, size, x, y, track=-0.012):
    font = TTFont(HERE.parent / "third_party/fonts/NotoSans-Bold.ttf")
    glyphs, cmap, hmtx = font.getGlyphSet(), font.getBestCmap(), font["hmtx"]
    k = size / font["head"].unitsPerEm
    pen = SVGPathPen(glyphs, ntos=lambda v: f"{round(v, 2):g}")
    for c in text:
        g = cmap[ord(c)]
        glyphs[g].draw(TransformPen(pen, (k, 0, 0, -k, x, y)))
        x += (hmtx[g][0] * k) + size * track
    return pen.getCommands(), x


def svg(name, w, h, body, title="GlyphexOS"):
    (HERE / name).write_text(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w:g} {h:g}" role="img" aria-label="{title}">{body}</svg>\n')


def main():
    for name, c in (("glyphexos-mark.svg", INK), ("glyphexos-mark-white.svg", PAPER)):
        svg(name, 256, 256, f'<path fill="{c}" d="{poly()}"/>')
    d, x = words("GlyphexOS", 168, 292, 187)
    for name, c in (("glyphexos-logo.svg", INK), ("glyphexos-logo-white.svg", PAPER)):
        svg(name, round(x + 6), 256, f'<path fill="{c}" d="{poly()}{d}"/>')
    # for places that cut a picture to a square or a circle
    svg("glyphexos-avatar.svg", 512, 512, f'<path fill="{INK}" d="M0 0h512v512H0z"/><path fill="{PAPER}" d="{poly(1.18, 105, 105)}"/>')
    # browser tab: follows a dark theme
    svg("favicon.svg", 256, 256, f'<style>path{{fill:{INK}}}@media(prefers-color-scheme:dark){{path{{fill:{PAPER}}}}}</style><path d="{poly()}"/>')
    for src, out, px in (("glyphexos-avatar.svg", "glyphexos-avatar-512.png", 512), ("glyphexos-avatar.svg", "glyphexos-avatar-1024.png", 1024),
                         ("glyphexos-mark.svg", "glyphexos-mark-512.png", 512), ("glyphexos-logo.svg", "glyphexos-logo-1600.png", 1600)):
        subprocess.run(["rsvg-convert", "-w", str(px), "-o", str(HERE / out), str(HERE / src)], check=True)


main()
