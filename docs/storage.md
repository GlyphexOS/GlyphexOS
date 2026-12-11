# Storage, logs and statistics

`userspace/system/storage.c`, Settings > Storage, `gx.storage` (docs/sdk/lua-api.md).

## What uses the space

`storage_measure()` walks the card once (skipping `/dev`, `/proc`, symlinks)
and puts every file into one category by where it is; in `~/Books` by its
extension (CBZ/CBR → comics, PDF/DjVu → documents, `.notes`/`.md` → notes).
Sizes are rounded up to whole file system blocks, like the free space.
Reading statistics are `~/.local/share/glyphex/reading-log.tsv` (the reading
journal), `reading.tsv` and `/var/lib/glyphex/battery.dat`. Atrium's page
(`packages/atrium/storageui.lua`) shows the categories, the biggest files of
each, every app's own size, data and cache, and the clean-ups.

## Logs (`logs.max_mb` = 20, `logs.max_boots` = 3)

All files in `/var/log` count. At boot and every 5 minutes
(`storage_retention`):

1. boots older than the newest `max_boots` are deleted (the running boot counts);
2. over `max_mb`: `power.log.1`, `battery.log.1`, then the oldest boot logs
   and parts;
3. a single boot's log bigger than half the limit (and 1 MB) continues in a
   new file: `boot-NNNN.log` stays the live one (and `latest.log` points to
   it), the earlier part is `boot-NNNN.K.log` (`klog_switch_file`, nothing is
   written twice) and goes at the next check if needed.

`panic.log` (1 MB) and `early.log` (256 KB) are preallocated and never
deleted: a crash must always find them.

## Reading statistics (`stats.keep_days` = 0, forever)

`reading_journal_prune(before)` rewrites the journal without the entries that
ended earlier (written to `.new`, then renamed: a power cut leaves the old or
the new file). Checked at boot and every 6 hours. Book progress and finished
marks (`reading.tsv`) are never pruned.

## Low space (`storage.warn_mb` = 200)

One notification when free space drops under the threshold; again only after
it rose 16 MB above it.
