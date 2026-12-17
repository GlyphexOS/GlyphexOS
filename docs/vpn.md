# VPN

GlyphexOS has WireGuard built in. *Settings › Network › VPN*.

1. Get a configuration file from your VPN provider or your own server (a
   `.conf` with `[Interface]` and `[Peer]`). Put it on the reader over USB or FTP and
   choose it under **Add a configuration**.
2. Switch the VPN on, or let it come on by itself whenever Wi-Fi connects.
3. Choose who uses it: **everything**, or **only chosen apps**, for example only
   the Browser and Downloads.

**Block without VPN** keeps the chosen apps off the network while the tunnel is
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

Only IPv4, one peer, no more. `tools/tests/wg_test.py` runs the handshake and data
against an independent implementation.
