# Stock Kobo Firmware Reference Copy (N249 / Clara HD)

Read-only reference copy of the original Kobo OS, taken from the device's
internal microSD on 2026-12-07. The card itself was not modified: the ext4
partitions were mounted `ro,norecovery`, so no journal replay happened.

**This is proprietary Kobo/Netronix code. Use it for reference only.** Everything in this folder
except this README is excluded by the repo's `.gitignore`, so it never gets pushed to GitHub.

## Source card

| | |
|---|---|
| `.kobo/version` | `N249050795832, 4.1.15, 4.38.23852, ...` (firmware 4.38.23852, kernel 4.1.15) |
| Card size | 15523840 sectors (7.4 GB) |
| Raw boot area | sectors 0 – 49151 (24 MiB), see `raw/` |
| p1 `rootfs` (ext4) | start 49152, 524289 sectors |
| p2 `ntxrecovery` (ext4) | start 573441, 524289 sectors |
| p3 `KOBOeReader` (vfat) | start 1097730, 14358525 sectors |

## Contents

- `rootfs/` is the live stock root filesystem (p1). Useful pieces:
  - `drivers/mx6sll-ntx/` holds stock kernel modules (Wi-Fi `8189fs.ko` / `8192es.ko`, `sdio_wifi_pwr.ko`, USB gadget)
  - `lib/firmware/` holds Wi-Fi/BT firmware blobs
  - `etc/u-boot/mx6sll-ntx/` holds the U-Boot binaries used by updates
  - `etc/init.d/rcS` is the boot script and shows how the platform is detected from HW CONFIG at sector 1024
  - `etc/images/` holds boot/splash raw images
  - `usr/local/Kobo/` holds Nickel, the stock reader UI
- `ntxrecovery/` is the recovery partition (p2). `upgrade/mx6sll-ntx/` contains the **factory (2019)**
  images for each board, including the Clara HD `E60K00` ones:
  - `mx6sll-E60K00.dtb` is the stock device tree, the best pinmux/regulator reference available
  - `zImage-E60K00` is the stock kernel
  - `u-boot-mx6sll-E60K00-LPDDR2-512MB.imx` is the stock bootloader
  - `ntxfw-E60K00.bin` is the Netronix companion MCU firmware
  - `fs.tgz` / `db.tgz` are factory-reset rootfs and database tarballs
- `user-partition/` is a full copy of the `KOBOeReader` FAT partition (p3): `.kobo/` (version, config,
  `KoboReader.sqlite`, which includes account data), `.kobo-images/`, `.adobe-digital-editions/`, books.
- `SHA256SUMS` lists checksums of every copied file (`sha256sum -c SHA256SUMS`).

## Raw images (`raw/`, needs root)

Root-only content (the raw boot area with the waveform, kernel and U-Boot, plus `/dev` nodes, SSH host keys
and `antiword`) is captured as bit-exact images by running:

    sudo /home/swight/Documents/GitHub/GlyphexOS/tools/dump-stock-raw.sh /dev/sda

This produces `boot-area.img`, `rootfs.img`, `ntxrecovery.img`, `full-card.img`, `partition-table.sfdisk`
and `raw/SHA256SUMS`. The script only reads from the card.

## Notes

- `rootfs/fs.md5sum` is from the 2019 factory image. About 1500 entries mismatch **on the card itself**
  because over-the-air updates changed those files. It is not evidence of a bad copy (verified with `diff -r`).
- File ownership was not preserved (the copy was made without root). Symlinks and permissions were.
