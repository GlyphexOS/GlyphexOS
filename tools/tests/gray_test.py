"""The gray converter (userspace/lib/grayscale.c) against Pillow: every result
must open in an independent decoder, be really gray, and look like the source."""
import io, os, shutil, struct, subprocess, sys, zipfile, zlib
try:
    from PIL import Image, ImageChops, ImageDraw, ImageStat
except ImportError:
    print("gray_test: skipped (python-pillow is not installed)")
    sys.exit(0)

TOOL, OUT = sys.argv[1], sys.argv[2]
shutil.rmtree(OUT, ignore_errors=True)
os.makedirs(OUT)
failures = 0

def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print("FAIL:", what)

def run(*a):
    r = subprocess.run([TOOL, *map(str, a)], capture_output=True, text=True)
    if "AddressSanitizer" in r.stderr:
        print(r.stderr[:3000]); check(False, f"memory error: {a}")
    return r.stdout.strip()

def photo(w, h, mode="RGB"):
    im = Image.new("RGB", (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = (x * 255 // w, y * 255 // h, (x * 3 + y * 5) % 256 // 2 + 60)
    d = ImageDraw.Draw(im)
    d.ellipse((w // 4, h // 4, w // 2, h // 2), fill=(250, 240, 20))
    d.rectangle((w // 2, h // 2, w - 5, h - 8), fill=(10, 20, 140))
    return im.convert(mode)

def diff(a, b):
    return ImageStat.Stat(ImageChops.difference(a.convert("L"), b.convert("L"))).mean[0]

p = lambda n: os.path.join(OUT, n)

# ---- pictures
src = photo(301, 203)                              # not a multiple of 8
src.save(p("a.jpg"), quality=95)
print("jpeg:", run("file", p("a.jpg"), p("a-gray.jpg")))
g = Image.open(p("a-gray.jpg"))
check(g.mode == "L" and g.size == src.size, f"JPEG result is {g.mode} {g.size}")
check(diff(g, src) < 2.0, f"JPEG differs by {diff(g, src):.2f}")
check(run("file", p("a-gray.jpg"), p("again.jpg")).startswith("1 "), "a gray JPEG must be recognised")

src.save(p("prog.jpg"), quality=90, progressive=True)
run("file", p("prog.jpg"), p("prog.jpg"))          # in place
check(Image.open(p("prog.jpg")).mode == "L", "in-place conversion")
check(not os.path.exists(p("prog.jpg.part")), "temporary file left behind")

for q in (1, 30, 50, 75, 95, 100):                 # every table size of the encoder
    run("file", p("a.jpg"), p(f"q{q}.jpg"), 0, 0, q)
    im = Image.open(p(f"q{q}.jpg")); im.load()
    check(diff(im, src) < (60 if q == 1 else 6 if q < 75 else 2), f"quality {q}: {diff(im, src):.2f}")
noise = Image.effect_noise((256, 256), 120).convert("RGB")
noise.save(p("noise.png"))
run("file", p("noise.png"), p("noise-gray"))
check(Image.open(p("noise-gray.png")).mode == "L" and diff(Image.open(p("noise-gray.png")), noise) < 1, "PNG noise")
noise.save(p("noise.jpg"), quality=100)
run("file", p("noise.jpg"), p("noise100.jpg"), 0, 0, 100)
check(diff(Image.open(p("noise100.jpg")), noise) < 2, f"noise at quality 100: {diff(Image.open(p('noise100.jpg')), noise):.2f}")

rgba = photo(120, 90).convert("RGBA")
rgba.putalpha(Image.linear_gradient("L").resize((120, 90)))
rgba.save(p("t.png"))
run("file", p("t.png"), p("t-gray.png"))
t = Image.open(p("t-gray.png"))
check(t.mode == "LA" and diff(t.getchannel("A"), rgba.getchannel("A")) < 1, f"transparency: {t.mode}")

src.save(p("w.webp"), quality=95)
out = run("file", p("w.webp"), p("w.webp"))
check(os.path.exists(p("w.jpg")) and Image.open(p("w.jpg")).mode == "L", f"WebP becomes a JPEG with the right name: {out}")
check(os.path.exists(p("w.webp")), "the WebP original stays")

run("file", p("a.jpg"), p("small.jpg"), 100, 100)
check(Image.open(p("small.jpg")).size == (100, 67), f"limit: {Image.open(p('small.jpg')).size}")
low = src.convert("L").point(lambda v: 100 + v // 5)
low.convert("RGB").save(p("low.png"))
run("file", p("low.png"), p("high.png"), 0, 0, 0, 1)
lo, hi = Image.open(p("high.png")).getextrema()
check(lo < 8 and hi > 247, f"contrast: {lo}..{hi}")

# phone photos: the orientation must be applied, it is not stored again
base = photo(160, 96)
for o in range(1, 9):
    ex = Image.Exif(); ex[0x0112] = o
    base.save(p(f"o{o}.jpg"), quality=95, exif=ex)
    run("file", p(f"o{o}.jpg"), p(f"o{o}-gray.jpg"))
    from PIL import ImageOps
    want = ImageOps.exif_transpose(Image.open(p(f"o{o}.jpg")))
    got = Image.open(p(f"o{o}-gray.jpg"))
    check(got.size == want.size and diff(got, want) < 2.5, f"EXIF orientation {o}: {got.size} {want.size}")

for name, data in (("empty.jpg", b""), ("junk.jpg", b"\xff\xd8\xff" + b"x" * 500), ("cut.jpg", open(p("a.jpg"), "rb").read()[:700])):
    open(p(name), "wb").write(data)
    run("file", p(name), p("bad-" + name))         # must not crash
    check(open(p(name), "rb").read() == data, f"{name}: the source changed")

# ---- books
def jpg(im, q=92):
    b = io.BytesIO(); im.save(b, "JPEG", quality=q); return b.getvalue()
def png(im):
    b = io.BytesIO(); im.save(b, "PNG"); return b.getvalue()

with zipfile.ZipFile(p("b.epub"), "w") as z:
    z.writestr(zipfile.ZipInfo("mimetype"), "application/epub+zip")
    z.writestr("META-INF/container.xml", "<container/>" * 50, zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/text.xhtml", "<p>Grüße</p>" * 3000, zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/cover.jpg", jpg(photo(400, 600)), zipfile.ZIP_DEFLATED)
    z.writestr("OEBPS/bild-ü.png", png(photo(64, 64)))
    z.writestr("OEBPS/gray.jpg", jpg(photo(50, 50, "L")))
    z.writestr("OEBPS/x.webp", open(p("w.webp"), "rb").read())
    z.writestr("OEBPS/broken.jpg", b"not a picture")
    z.writestr("OEBPS/empty.css", b"")
out = run("book", p("b.epub"), p("b-gray.epub"))
print("epub:", out)
check(out.split()[:5] == ["0", "9", "2", "1", "2"], f"counts: {out}")
a, b = zipfile.ZipFile(p("b.epub")), zipfile.ZipFile(p("b-gray.epub"))
check(b.testzip() is None, "CRC")
check(a.namelist() == b.namelist(), f"names: {b.namelist()}")
first = b.infolist()[0]
raw = open(p("b-gray.epub"), "rb").read()
check(first.filename == "mimetype" and first.compress_type == 0 and raw[30:58] == b"mimetypeapplication/epub+zip", "mimetype first, stored")
for n in ("META-INF/container.xml", "OEBPS/text.xhtml", "OEBPS/broken.jpg", "OEBPS/x.webp", "OEBPS/gray.jpg", "OEBPS/empty.css"):
    check(a.read(n) == b.read(n), f"{n} changed")
for n, f in (("OEBPS/cover.jpg", "JPEG"), ("OEBPS/bild-ü.png", "PNG")):
    i, j = Image.open(io.BytesIO(a.read(n))), Image.open(io.BytesIO(b.read(n)))
    check(j.mode == "L" and j.format == f and i.size == j.size and diff(i, j) < 2.5, f"{n}: {j.mode} {j.format}")

pages = [photo(700, 1000).rotate(7 * i) for i in range(5)]
with zipfile.ZipFile(p("c.cbz"), "w") as z:
    for i, im in enumerate(pages): z.writestr(f"v01/p{i:03}.jpg", jpg(im))
    b2 = io.BytesIO(); pages[0].save(b2, "WEBP"); z.writestr("v01/p005.webp", b2.getvalue())
    z.writestr("ComicInfo.xml", "<ComicInfo/>")
print("cbz:", run("book", p("c.cbz"), p("c.cbz"), 300, 400))     # in place, smaller
c = zipfile.ZipFile(p("c.cbz"))
check(c.testzip() is None and c.namelist()[5] == "v01/p005.jpg" and "ComicInfo.xml" in c.namelist(), f"{c.namelist()}")
check(all(Image.open(io.BytesIO(c.read(n))).size == (280, 400) for n in c.namelist() if n.endswith("jpg")), "size limit")

# a RAR 4 archive with stored pages
def rar4(files):
    def head(t, flags, body, data=b""):
        h = struct.pack("<BHH", t, flags, 7 + len(body)) + body
        return struct.pack("<H", zlib.crc32(h) & 0xFFFF) + h + data
    o = b"Rar!\x1a\x07\x00" + head(0x73, 0, b"\0" * 6)
    for n, d in files:
        n = n.encode()
        o += head(0x74, 0x8000, struct.pack("<IIBIIBBHI", len(d), len(d), 2, zlib.crc32(d), 0, 20, 0x30, len(n), 0x20) + n, d)
    return o + head(0x7B, 0x4000, b"")
open(p("r.cbr"), "wb").write(rar4([(f"{i}.jpg", jpg(im)) for i, im in enumerate(pages)]))
print("cbr:", run("book", p("r.cbr"), p("r.cbz")))
check(len(zipfile.ZipFile(p("r.cbz")).namelist()) == 5 and zipfile.ZipFile(p("r.cbz")).testzip() is None, "CBR to CBZ")

open(p("bad.epub"), "wb").write(b"PK\3\4 nonsense")
check(run("book", p("bad.epub"), p("bad2.epub")).startswith("-1"), "a damaged book must fail")
check(not os.path.exists(p("bad2.epub")) and not os.path.exists(p("bad2.epub.part")), "a failed book left files")
check(run("book", p("a.jpg"), p("z.epub")).startswith("-1"), "a picture is not a book")
big, small = len(jpg(src, 95)), os.path.getsize(p("a-gray.jpg"))
print(f"gray_test: {'FAILED' if failures else 'all passed'}")
sys.exit(failures != 0)
