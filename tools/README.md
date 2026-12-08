# Host Tools

| Tool | Purpose |
|---|---|
| `mksdimage.py` | Build the SD card image (stock boot area + GlyphexOS kernel + ext2 root) — `make image` |
| `flash-sd.sh` | Write the image to a card, with safety checks and read-back verification, then grow the root file system to the whole card (needs sudo) |
| `copy-books.sh` | Copy book / comic folders onto a GlyphexOS card, keeping series folders (needs sudo) |
| `run-qemu.sh` | Boot the QEMU build (`make QEMU=1`) in QEMU's i.MX6 sabrelite machine |
| `mkfont.py` | Rasterise DejaVu Sans Mono into 16-gray bitmap fonts (run by the Makefile) |
| `gen_pinmux.py` | Generate the pin table from the stock device tree |
| `extract-waveform.sh` | Copy the panel waveform from the stock card dump to `waveforms/epdc.fw` |
| `dump-stock-raw.sh` | Image the raw areas/partitions of the original card (needs sudo) |
| `tests/` | Host tests (ext2/VFS vs e2fsck, boot screen render) and the QEMU regression |
