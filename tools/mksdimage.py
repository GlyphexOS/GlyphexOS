#!/usr/bin/env python3
"""Build the GlyphexOS SD card image.

Layout (512-byte sectors):
    0 .. 49151      boot area copied from the stock card (U-Boot, NTX HW CONFIG,
                    device tree, U-Boot environment, E-Ink waveform at 14336),
                    with the GlyphexOS kernel written at sector 2048 (where the
                    stock U-Boot loads the kernel from) and a new partition table
    49152 ..        partition 1: ext2 root filesystem (256 MiB by default)

The rest of the card is left untouched (unpartitioned) for later use.

Usage: tools/mksdimage.py --kernel build/glyphex.bin --out build/glyphex-sdcard.img
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SECTOR = 512
BOOT_AREA_SECTORS = 49152
KERNEL_SECTOR = 2048
WAVEFORM_SECTOR = 14336
UBOOT_LOAD_BYTES = 9216 * 512        # what the stock load_ntxkernel reads, whatever the header says
NTX_MAGIC = bytes.fromhex("fff5afff78563412")
EARLY_DESC_SECTOR = 2040          # raw sector, unused by the stock layout
EARLY_LOG_BYTES = 256 * 1024


def die(msg):
    sys.exit(f"mksdimage: {msg}")


def run(*cmd):
    subprocess.run(cmd, check=True)


# Packages built into the system (/usr/share/glyphex/packages): updated with
# GlyphexOS, never removed. Every other package is an app from the App Store
# (GlyphexOS/apps, tools/mkappsrepo.py) and lives in the user's ~/Apps.
SYSTEM_PACKAGES = ("atrium", "lectern", "store", "setup")

# System paths that belong to the user: in the image, never in an update.
USER_OWNED = ("etc/glyphex.conf", "etc/hostname", "etc/fstab")


def stage_system(staging, kernel):
    """Everything GlyphexOS owns (what a system update replaces): the rootfs
    skeleton, kernel copy, fonts, dictionary and the built-in packages.
    Writes usr/share/glyphex/system-files.txt. Nothing proprietary."""
    sys.path.insert(0, str(REPO / "tools"))
    import gxpack
    shutil.copytree(REPO / "rootfs", staging, symlinks=True, dirs_exist_ok=True)
    for keep in staging.rglob(".keep"):
        keep.unlink()
    locale = staging / "usr" / "share" / "glyphex" / "locale"
    for f in sorted(locale.iterdir()) if locale.is_dir() else []:
        if f.suffix == ".po":
            f.write_bytes(gxpack.slim_po(f.read_bytes()))
        else:
            f.unlink()
    (staging / "boot").mkdir(exist_ok=True)
    shutil.copy(kernel, staging / "boot" / "glyphex.bin")
    # Book fonts (SIL OFL, third_party/fonts) with their licenses.
    fonts = staging / "usr" / "share" / "fonts"
    fonts.mkdir(parents=True, exist_ok=True)
    for f in sorted((REPO / "third_party" / "fonts").iterdir()):
        shutil.copy(f, fonts / f.name)
    # English dictionary (WordNet 3.1 as StarDict), built by tools/mkdict.py.
    subprocess.run([sys.executable, str(REPO / "tools" / "mkdict.py")], check=True)
    dict_src = REPO / "build" / "dict" / "wordnet"
    dict_dst = staging / "usr" / "share" / "dict" / "wordnet"
    dict_dst.mkdir(parents=True, exist_ok=True)
    for f in sorted(dict_src.iterdir()):
        shutil.copy(f, dict_dst / f.name)
    print("  dictionary WordNet -> /usr/share/dict/wordnet")
    # Release notes of every version: the "What's new" screen after an update.
    notes = staging / "usr" / "share" / "glyphex" / "release-notes"
    notes.mkdir(parents=True, exist_ok=True)
    for f in sorted((REPO / "docs" / "release-notes").glob("*.md")):
        shutil.copy(f, notes / f.name)
    pkgdir = staging / "usr" / "share" / "glyphex" / "packages"
    pkgdir.mkdir(parents=True, exist_ok=True)
    for name in SYSTEM_PACKAGES:
        d = REPO / "packages" / name
        if not (d / "manifest.ini").is_file():
            die(f"built-in package packages/{name} is missing")
        m = gxpack.read_manifest(d)
        gxpack.pack(d, pkgdir / (name + ".gxa"))
        print(f"  built-in {m['id']} -> /usr/share/glyphex/packages/{name}.gxa")
    files = []
    for f in sorted(staging.rglob("*")):
        rel = f.relative_to(staging).as_posix()
        if f.is_file() and not f.is_symlink() and not rel.startswith(("home/", "var/", "lib/firmware/")) \
                and rel not in USER_OWNED:
            files.append("/" + rel)
    lst = staging / "usr" / "share" / "glyphex" / "system-files.txt"
    files.append("/usr/share/glyphex/system-files.txt")
    lst.write_text("\n".join(files) + "\n")
    return files


def install_user_files(staging, apps_dir=None):
    """What only a freshly flashed card gets: the user's folders, the Wi-Fi
    firmware from the stock card (proprietary: never in an update) and books
    from the original card. Never apps: they come from the App Store
    (apps_dir: .gxa files for the simulator's sysroot only)."""
    sys.path.insert(0, str(REPO / "tools"))
    import gxpack
    home = staging / "home" / "reader"
    for sub in ("Books", "Apps", "Homes", "Readers", "Fonts", "Notes", "Notes/Books", "Sketches", "Dictionaries",
                ".config", ".local/share", ".cache"):
        (home / sub).mkdir(parents=True, exist_ok=True)
    # Wi-Fi firmware and init tables from the stock driver (tools/extract-wifi.py).
    fw = REPO / "build" / "wifi" / "rtl8189fs.bin"
    subprocess.run([sys.executable, str(REPO / "tools" / "extract-wifi.py"), str(REPO / "stock-firmware" / "rootfs" /
                    "drivers" / "mx6sll-ntx" / "wifi" / "8189fs.ko"), str(fw)], check=False)
    if fw.exists():
        (staging / "lib" / "firmware").mkdir(parents=True, exist_ok=True)
        shutil.copy(fw, staging / "lib" / "firmware" / "rtl8189fs.bin")
        print("  Wi-Fi firmware -> /lib/firmware/rtl8189fs.bin")
    if apps_dir:
        for gxa in sorted(Path(apps_dir).glob("*.gxa")):
            shutil.copy(gxa, home / "Apps" / gxa.name)
            print(f"  app {gxa.name} (simulator)")
    # Books from the original card's user partition (the user's own files).
    for book in sorted((REPO / "stock-firmware" / "user-partition").glob("*.epub")):
        shutil.copy(book, home / "Books" / book.name)
        print(f"  book {book.name}")


def build_rootfs(staging, kernel, size_mb, out_img):
    staging.mkdir(parents=True, exist_ok=True)
    stage_system(staging, kernel)
    install_user_files(staging)
    # Preallocated early boot log (written directly by drivers/mmc/earlylog.c).
    head = b"(early log: the GlyphexOS kernel has not written here yet)\n"
    (staging / "var" / "log" / "early.log").write_bytes(head + b"\n" * (EARLY_LOG_BYTES - len(head)))
    # Preallocated crash report file (written directly by the panic handler).
    (staging / "var" / "log" / "panic.log").write_bytes(
        b"(no crash recorded)\n" + b"\n" * (1024 * 1024 - 20))
    with open(out_img, "wb") as f:
        f.truncate(size_mb * 1024 * 1024)
    # One inode per 16 KB: the filesystem is grown to fill the card on first
    # boot (kernel ext2_grow), and every new group gets the same inode table,
    # so a smaller ratio would waste hundreds of MB on an 8 GB card.
    run("mke2fs", "-q", "-F", "-t", "ext2", "-b", "4096", "-I", "128", "-i", "16384",
        "-O", "none,filetype,sparse_super", "-L", "glyphex-root",
        "-E", "root_owner=0:0", "-d", str(staging), str(out_img))
    run("e2fsck", "-fn", str(out_img))


def file_extent(root_img, path):
    """Return (first_block, block_count) of a contiguous file in an ext2 image."""
    out = subprocess.run(["debugfs", "-R", f"blocks {path}", str(root_img)], check=True,
                         capture_output=True, text=True).stdout.split()
    blocks = [int(b) for b in out]
    if not blocks or blocks != list(range(blocks[0], blocks[0] + len(blocks))):
        die(f"{path} is not contiguous in the root image")
    return blocks[0], len(blocks)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--boot-area", default=str(REPO / "stock-firmware/raw/boot-area.img"))
    ap.add_argument("--rootfs-mb", type=int, default=256)
    args = ap.parse_args()

    kernel = Path(args.kernel).read_bytes()
    if struct.unpack_from("<I", kernel, 0x24)[0] != 0x016F2818:
        die("kernel image has no zImage header")
    if struct.unpack_from("<I", kernel, 0x2C)[0] != len(kernel):
        die("zImage end field does not match the image size")
    max_kernel = (WAVEFORM_SECTOR - 1 - KERNEL_SECTOR) * SECTOR
    if len(kernel) > max_kernel:
        die(f"kernel too large ({len(kernel)} > {max_kernel} bytes)")
    if len(kernel) > UBOOT_LOAD_BYTES:
        die(f"kernel is {len(kernel)} bytes but U-Boot loads only {UBOOT_LOAD_BYTES} (9216 sectors): "
            "it would boot cut off. Move code into packages.")

    boot = bytearray(Path(args.boot_area).read_bytes())
    if len(boot) != BOOT_AREA_SECTORS * SECTOR:
        die(f"{args.boot_area}: expected {BOOT_AREA_SECTORS * SECTOR} bytes")
    if boot[1024 * SECTOR:1024 * SECTOR + 10] != b"HW CONFIG ":
        die("boot area has no NTX HW CONFIG at sector 1024 (not a Kobo card dump?)")
    wf_hdr = boot[(WAVEFORM_SECTOR - 1) * SECTOR + 0x1F0:(WAVEFORM_SECTOR - 1) * SECTOR + 0x200]
    if wf_hdr[:8] != NTX_MAGIC:
        die("no waveform header at sector 14335 - refusing to build an image without the waveform")

    # Replace the stock kernel: clear its old extent, then write ours.
    old_end = struct.unpack_from("<I", boot, KERNEL_SECTOR * SECTOR + 0x2C)[0]
    old_sectors = (old_end + SECTOR - 1) // SECTOR if 0 < old_end <= max_kernel else 0
    clear_to = KERNEL_SECTOR + max(old_sectors, (len(kernel) + SECTOR - 1) // SECTOR)
    boot[KERNEL_SECTOR * SECTOR:clear_to * SECTOR] = bytes((clear_to - KERNEL_SECTOR) * SECTOR)
    boot[KERNEL_SECTOR * SECTOR:KERNEL_SECTOR * SECTOR + len(kernel)] = kernel
    # NTX binary header in the last 16 bytes of the sector before the kernel
    # (same format as the stock DTB header at sector 1285). The stock card
    # has none, and the 0.5.0 test build proved the U-Boot does not use it:
    # it reads a fixed 9216 sectors (4.5 MiB), so the kernel must fit in that
    # (checked above). The header is kept as harmless information.
    hdr_off = (KERNEL_SECTOR - 1) * SECTOR + 0x1F0
    boot[hdr_off:hdr_off + 16] = NTX_MAGIC + struct.pack("<II", len(kernel), 0)

    # New MBR partition table: one Linux partition at 49152.
    root_sectors = args.rootfs_mb * 1024 * 1024 // SECTOR
    mbr = bytearray(boot[:SECTOR])
    mbr[446:510] = bytes(64)
    entry = struct.pack("<B3sB3sII", 0x00, b"\xfe\xff\xff", 0x83, b"\xfe\xff\xff",
                        BOOT_AREA_SECTORS, root_sectors)
    mbr[446:462] = entry
    mbr[510:512] = b"\x55\xaa"
    boot[:SECTOR] = mbr

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        staging = Path(tmp) / "rootfs"
        root_img = Path(tmp) / "root.ext2"
        build_rootfs(staging, args.kernel, args.rootfs_mb, root_img)
        first, count = file_extent(root_img, "/var/log/early.log")
        lba, nsect = BOOT_AREA_SECTORS + first * 8, count * 8
        desc = bytearray(SECTOR)
        struct.pack_into("<8sIIII", desc, 0, b"GLXEARLY", 1, lba, nsect, lba ^ nsect ^ 0x474C5845)
        boot[EARLY_DESC_SECTOR * SECTOR:(EARLY_DESC_SECTOR + 1) * SECTOR] = desc
        print(f"  early log: /var/log/early.log = sectors {lba}..{lba + nsect - 1} (descriptor at {EARLY_DESC_SECTOR})")
        with open(out, "wb") as f:
            f.write(boot)
            with open(root_img, "rb") as r:
                shutil.copyfileobj(r, f, 4 * 1024 * 1024)

    h = hashlib.sha256(out.read_bytes()).hexdigest()
    (out.parent / (out.name + ".sha256")).write_text(f"{h}  {out.name}\n")
    size = out.stat().st_size
    print(f"image: {out} ({size // (1024 * 1024)} MiB, {size // SECTOR} sectors)")
    print(f"  kernel {len(kernel)} bytes at sector {KERNEL_SECTOR}, waveform kept at {WAVEFORM_SECTOR}")
    print(f"  partition 1: ext2 \"glyphex-root\", {args.rootfs_mb} MiB at sector {BOOT_AREA_SECTORS}")
    print(f"  sha256 {h}")


if __name__ == "__main__":
    main()
