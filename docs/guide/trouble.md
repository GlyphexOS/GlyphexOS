# When something goes wrong

## Quick help

| | |
|---|---|
| It does not react | Wait half a minute: an app that hangs is stopped by the system. Then hold the power button: after seven seconds the reader restarts. If even that does not work, keep holding until ten seconds, when the hardware switches it off, and press it again. |
| Grey shadows on the screen | Normal in small doses. *Settings › Display & light › Full page refresh* cleans more often. Leave the reader at room temperature: cold makes E Ink slow. |
| An app closes or will not start | Update it. If it keeps stopping, the reader offers to reset it; its data is moved aside. *Settings › Storage* can also reset an app, which deletes its settings and sign-ins. |
| The home screen crashes | The boot menu appears and says why. You can start another home screen or try again. |
| You need the boot menu | Touch the screen while the logo shows at the start. |
| It does not find your Wi-Fi | It only knows 2.4 GHz. If your router has one name for both, that is fine. WPA3-only and company networks with a user name do not work. |
| The battery empties too fast | Wi-Fi off, light lower. While asleep it should lose a percent or so a day. If it is much more, please report it with the log. |
| A book does not open | Copy protection, most often. The message says so. |
| The touch is off | *Settings › Device › Calibrate touch screen*. |

## It does not start any more

1. Charge it for half an hour with a charger, then hold the power button for ten seconds and press it again.
2. Take the card out and open it with [GlyphexOS Desktop](https://github.com/GlyphexOS/desktop). First save your books
   and notes to the computer if you have no copy.
3. *Repair and logs* has the gentle things: back to the built-in home screen, all apps aside, fresh
   settings, dropping a stuck update.
4. If that does not help: *Install or update › Update or repair, keep my files* writes the system again and leaves your files alone.
5. Then a backup, or the [original software](going-back.md).

## Report it

Bugs are found with the log. It is on the reader in `/var/log/latest.log`, and the starts before in
`boot-NNNN.log`. Get it over FTP or USB, or with *Repair and logs › Save all logs…* in GlyphexOS Desktop.

1. Note the time when it happened.
2. Look through the log. It can contain the names of your Wi-Fi network and your books.
3. Open an issue and attach it:
   [the system](https://github.com/GlyphexOS/GlyphexOS/issues/new/choose),
   [an app](https://github.com/GlyphexOS/apps/issues/new/choose) or
   [GlyphexOS Desktop](https://github.com/GlyphexOS/desktop/issues).

What we already know about is under [Known issues](../known-issues.md).
