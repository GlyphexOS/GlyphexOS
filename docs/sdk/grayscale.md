# Greyscale: `gx.gray` (API level 7, GlyphexOS 0.12)

The screen shows 16 levels of grey. Colour in a picture file is only weight:
more to store and, above all, more to decode every time the picture is
shown. `gx.gray` is the system's converter (`userspace/lib/grayscale.c`). Use
it when your app keeps pictures: downloads, covers, avatars, wallpapers.
The **Greyscale** app in the App Store is a screen on top of it.

You never need it just to *show* a picture: `gx.image.load` already decodes
straight to grey.

## Pictures

```lua
local r, err = gx.gray.convert(src, dst, { max_w = 1072, max_h = 1448 })
if r then print(r.path, r.w, r.h, r.bytes_in, r.bytes_out, r.already) end
```

| | |
|---|---|
| `gx.gray.convert(src, dst, [opts])` | read `src` (anything the system can decode), write a grey copy to `dst`. `src` and `dst` may be the same file |
| `gx.gray.info(path)` | `{ w, h, gray }` without decoding the picture, or `nil, err` |

- JPEG stays JPEG (one component instead of three), PNG stays PNG (8-bit
  grey, transparency kept). Everything else (WebP, GIF, BMP, …) becomes a
  JPEG, or a PNG if it has transparency.
- The result always has the extension of what it is: `photo.webp` becomes
  `photo.jpg`, and a `dst` without an extension gets one. **Use `r.path`**,
  not `dst`. If you replace a file and the name changed, remove the old one.
- Phone photos are turned upright (EXIF orientation).
- `r.already = true`: the picture was grey and small enough. `dst` is then a
  plain copy (nothing is written when it is the same file).

`opts` (all optional):

| | |
|---|---|
| `max_w`, `max_h` | shrink to fit, aspect kept; never enlarges |
| `quality` | JPEG 1–100, default 85 |
| `contrast` | `true`: stretch the levels so the darkest grey becomes black and the lightest white |

## Books and comics

```lua
local job, err = gx.gray.book(src, dst, opts)
local function step()
  local p, e = job:step()              -- one picture (or other file of the book)
  if not p then fail(e)
  elseif p.finished then done(p)
  else show(p.done, p.total); ui.after(10, step) end
end
```

| | |
|---|---|
| `gx.gray.is_book(path)` | EPUB, KEPUB, CBZ or CBR |
| `gx.gray.book(src, dst, [opts])` | a job, or `nil, err` (damaged, copy-protected, no space) |
| `job:step()` | `{ done, total, name, converted, already, kept, bytes_in, bytes_out, finished }`, or `nil, err`. The counts and bytes are those of the pictures so far; `kept`: pictures left as they are |
| `job:cancel()` | stop; nothing is left behind. Also happens when the job is collected |

Only the pictures change. Text, styles, fonts and metadata are copied byte
for byte, still compressed. Inside an EPUB every file keeps its name and type
(the book lists them), so a WebP or GIF picture there stays in colour; in a
comic it becomes a JPEG. A CBR becomes a CBZ, so give `dst` the extension
`.cbz`. PDF and MOBI cannot be changed.

Call `step` from a timer, as above, so your app can answer taps in between.
While a conversion runs, the reader does not fall asleep by itself.

## Safety

The result is written to `<dst>.part` and takes the name of `dst` only when
it is complete. Stopping, sleep, an error or an empty battery never leaves a
damaged picture or book.

## From C

`include/glyphex/grayscale.h`: `gray_convert_file`, `gray_convert_mem`,
`gray_book_open/step/close` and `jpeg_encode_gray` (a baseline encoder that
writes a single component; `stb_image_write` always writes three). Tests:
`make -C tools/tests gray` compares every result with Pillow.
