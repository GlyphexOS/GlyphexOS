# VPN

GlyphexOS has WireGuard built in. *Settings › Wi-Fi & FTP › VPN*.

1. Get a configuration file from your VPN provider or your own server (a
   `.conf` with `[Interface]` and `[Peer]`). Put it on the reader over USB or FTP and
   choose it there. (*VPN* is also a folder in your home folder: files in it are found by themselves.)
2. Choose under **What goes through the VPN** who uses it: **everything**, or **only chosen apps**, for example only
   the Browser and Downloads.

**No connection without the VPN** keeps the chosen apps off the network while the tunnel is
down, so nothing slips out beside it.

The shield in the Wi-Fi panel and in the top bar (*Settings › Customize*) shows
whether the tunnel is up.

## How it works

The tunnel is a network interface of lwIP (`third_party/wireguard-lwip`, with
`userspace/net/vpn.c` around it). When an app opens a socket, the system looks at the
package the task belongs to and binds the socket to the tunnel or to Wi-Fi. Names are
looked up through the tunnel with the DNS server from the configuration for apps that
use it.

| Setting | |
|---|---|
| `vpn.mode` | `off`, `all`, `apps` |
| `vpn.config` | the configuration in use, from `~/.config/glyphex/vpn/` |
| `vpn.apps` | package ids, separated by commas |
| `vpn.auto` | connect when Wi-Fi does |
| `vpn.block` | no network for these apps without the tunnel |

It connects together with Wi-Fi, or, if only some apps use it, when one of them opens,
and closes a few seconds after the last of them closed (0.14; 0.13 kept it for three
minutes). The tunnel is torn down in the order that is safe: the interface is removed
(lwIP aborts the connections still bound to it and sends their resets through it) before
the WireGuard device is freed; 0.13.1 freed it first and crashed when a reset was sent
(data abort in `peer_lookup_by_allowed_ip`, task `vpn`).

**Only the chosen apps.** With *only the apps I choose* the tunnel is never the default
route and the system's name server stays the one from Wi-Fi. A socket goes through the
tunnel only when the task that opens it works for a chosen package (the owner slot, set
for every app process and inherited by its worker threads); every other socket is
unchanged. Tasks of the system that an app may start (update checks and downloads,
updated background apps) clear the owner, so they never inherit an app's tunnel.
*Settings › VPN* shows who used the tunnel and who went around it while it was up
(`gx.vpn.users()`), and the log names every app the first time its connections go
through it (`vpn: <id>: its connections go through the tunnel`). Only IPv4, one peer, no more. `tools/tests/wg_test.py` runs the handshake and data
against an independent implementation.
