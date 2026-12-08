# File system layout

GlyphexOS has one Unix-like file tree. The SD card's first partition is
ext2 and is mounted at `/`, so you can read and write it from any Linux PC.

```
/
├── boot/glyphex.bin                 kernel copy (informational)
├── etc/glyphex.conf                 system settings (key = value, see settings.md)
├── home/reader/                     the user's home directory (~)
│   ├── Books/                       ebooks (.epub), sub-folders allowed (4 levels)
│   ├── Apps/                        installed apps (*.gxa)
│   ├── Homes/                       installed home managers (*.gxa)
│   ├── .local/share/<package-id>/   each package's private data (created on start)
│   ├── .config/<package-id>/        each package's preferences (create it if needed)
│   └── .cache/
│       ├── <package-id>/            each package's disposable cache
│       └── glyphex/                 system caches: library.tsv, covers/
├── usr/lib/glyphex/lua/             system Lua modules (ui.lua)
├── usr/share/glyphex/               system assets
├── var/lib/glyphex/                 system state (boot counter)
├── var/log/                         logs: latest.log, boot-NNNN.log, power.log, hardware.txt
├── dev/                             devices (console, null, zero, kmsg, mmcblk0, ...)
└── proc/                            system information (power, display, battery, tasks, ...)
```

## Installing things

Put the card in a PC (it shows up as an ext2 volume), then:

| To install | Copy to |
|---|---|
| a book | `/home/reader/Books/` |
| an app | `/home/reader/Apps/` |
| a home manager | `/home/reader/Homes/` |

To remove one, delete the file. Pull down nothing: open the Library or Apps
tab again in Atrium (tapping the active tab rescans), or restart.

## For packages

- `gx.package.data_dir`, `config_dir`, `cache_dir` give your package's
  folders. `gx.fs.*` functions take paths relative to `data_dir`, or
  absolute paths.
- The standard Lua `io` library also works (`io.open` with absolute paths).
- `gx.paths` has the standard locations: `home`, `books`, `apps`, `homes`,
  `lua`, `share`.
- Packages are not sandboxed from each other in API level 1: GlyphexOS is
  an open system. Be a good citizen: write only inside your own folders
  unless the user asked for something else.
