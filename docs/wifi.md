# Wi-Fi, FTP and USB file access (0.4.0)

## Pieces

| Layer | File | What it does |
|---|---|---|
| Chip driver | `drivers/wifi/rtl8189.c` | RTL8189FS on SDIO (uSDHC3): power sequence, firmware download, MAC/BB/AGC/RF tables, eFuse (MAC address, TX power), channel, TX/RX of 802.11 frames, hardware keys (CCMP) |
| Firmware | `/lib/firmware/rtl8189fs.bin` | firmware + init tables extracted at image build time from the stock `8189fs.ko` by `tools/extract-wifi.py` (proprietary, never committed, like the waveform) |
| Station + manager | `userspace/net/wifi.c` | scan, open/WPA2-PSK association, EAPOL 4-way and group handshakes, lwIP netif, DHCP, link loss, auto-reconnect, saved networks |
| Crypto | `userspace/net/crypto.c` | SHA-1, HMAC, PBKDF2, 802.11 PRF, AES key unwrap (`make -C tools/tests wpa`) |
| TCP/IP | `third_party/lwip` + `userspace/net/port`, `lwip_port.c` | lwIP 2.2.1, IPv4, sockets |
| FTP server | `userspace/net/ftp.c` | the whole SD card over Wi-Fi (`make -C tools/tests ftp` runs it on the PC against curl) |
| USB storage | `drivers/usb/usb_msc.c`, `userspace/init.c` | ChipIdea device controller, Bulk-Only Transport/SCSI, the "Computer detected" dialog, unmount/remount |
| UI | `rootfs/usr/lib/glyphex/lua/ui_status.lua`, `packages/atrium/wifiui.lua` | top-bar Wi-Fi switch, network list, password entry |

## Saved networks

`/var/lib/glyphex/wifi/networks.conf` (mode 0700 directory): one line per
network, `ssid-hex TAB security TAB pmk-hex TAB last-used`. The password is
turned into the WPA pairwise master key (PBKDF2, ~1 s on the device) once and
only the key is stored, like `wpa_passphrase`. Forget a network in
Settings > Wi-Fi & FTP > Networks (or hold it in the list).

## Battery

Wi-Fi is off by default. While on, the radio stays awake (no 802.11 power
save yet): count on 60–150 mW more. The top-bar icon switches it off and on in
one tap; the FTP server follows (setting `ftp.mode`). Deep sleep switches the
radio off and reconnects after waking.

## FTP

Address and user/password are in Settings > Wi-Fi & FTP. Any user name works;
the password (empty by default) is only checked when set. `/dev` and `/proc`
are hidden. Uploads into `/home/reader/Books` rescan the library when the
computer disconnects.

## USB

Plugging into a computer shows "Computer detected — Connect / Charge only"
(unless `usb.ask` is off). Connecting stops the apps, releases the file system
and shows "Connected to your computer". The whole card is exported so the
partition table is visible; sectors before partition 1 (boot loader, kernel,
waveform) are write-protected. The root partition is ext2: Linux opens it
directly, Windows/macOS need an ext2 driver (or use FTP). Eject on the
computer, or pull the cable, to give the card back; the library is rescanned
and the home manager restarts.

## Status: what was tested where

- PC-tested: the network list, password keyboard and settings in the
  simulator (simulated networks); FTP server against curl; WPA crypto
  against IEEE/RFC vectors; dictionary lookups on the real WordNet files.
- **Not yet run on the device**: the RTL8189FS driver, the 802.11 station,
  lwIP on the device, USB device mode and deep sleep. Their first hardware
  run will come from the logs.

## Checking the driver against the stock one

The chip cannot be debugged on the device without a serial console, so the
bring-up is compared with Kobo's own driver on the PC:

- `tools/wifi-emulate.py` loads the stock `8189fs.ko` into the Unicorn CPU
  emulator (relocations, kernel imports stubbed), replaces only the register
  and RF access functions with a fake chip, and runs the driver's own probe
  and `rtl8188fs_hal_init` with channel 1. Every register / RF write is
  logged in order (power sequence, tables, MAC, channel, DM, calibrations).
- `make -C tools/tests wl_trace` builds our `drivers/wifi/rtl8189.c` on the
  PC against a fake SDIO chip; `build/tests/wl_trace` logs our writes in the
  same format.
- `tools/wifi-compare.py stock.log ours.log` replays both and prints every
  register whose final value differs.

0.4.4 matches the stock state everywhere except IQ calibration (not
ported), the TX power (from each chip's eFuse) and the steps faked in the
emulator (firmware download, eFuse, LLT). This comparison found what 0.4.3
still had wrong: the 20 MHz RF filter (RF 0x87/0x1C/0xDF/0x1B), the cut-B RF
gain values, the TX page layout, CR, RX aggregation, beacon/EDCCA/adaptivity
registers and the TX descriptor.

## Reading the logs

`/var/log/latest.log`, tags `wifi`, `net`, `ftp`, `usb`, `sleep`:

| Line | Meaning |
|---|---|
| `wifi: firmware file ... bytes` | blob found |
| `wifi: power sequence done: APS_FSMCO=...` | the chip powered up |
| `wifi: firmware running (MCUFWDL=...)` | firmware download OK (bit 6 set) |
| `wifi: eFuse: MAC ..., TX power ...` | eFuse read; a 02:4b:... MAC means the eFuse map was not understood |
| `wifi: table MAC_REG/PHY_REG/AGC_TAB/RadioA: N writes` | init tables applied |
| `wifi: chip: SYS_CFG=..., cut B` | chip revision (selects the table branches) |
| `wifi: MAC set up: RQPN=0x80e0020c ... CR=0x0002063f` | queues configured (stock layout) |
| `wifi: baseband on: ... RF87=0x00065 RFDF=0x00140 RF51=0xe8231` | 20 MHz RF filter and cut-B gain in place |
| `wifi: scan: 0 network(s)` + `rx state` / `rf state` / `baseband counters` | nothing decoded: CCA/CRC counters say whether the radio heard anything |
| `wifi: scan: N network(s)` + list | receive path works |
| `wifi: joining ...` | join started |
| `wifi: auth N: sent (0); before: free pages hi 12 ...; 20 ms later: ...` | high-queue pages back to 12 = the frame left the chip |
| `wifi: join: heard N frames from the AP (B beacons), M to us` | M = 0 with pages back: the AP did not answer us |
| `wifi: authenticated`, `associated, AID n` | association |
| `wifi: dm: false alarms OFDM .. CCK .. -> IGI ..` | gain control (every 2 s) |
| `4-way handshake: message 1 ... message 3 OK` | WPA2 keys |
| `wifi: connected to "...": IP ...` | DHCP done |
| `ftp: listening on port 21` | server up |
| `usb: USB reset: a computer is connected`, `configured by the computer` | enumeration |
| `sleep: entering deep sleep (...)`, `woke up after N s (power button)` | deep sleep worked |
| `sleep: the last deep sleep ... never woke up` | the SoC did not wake: turn off *Deep sleep* (advanced) |
