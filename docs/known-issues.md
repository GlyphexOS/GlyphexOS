# What does not work, or not well

Things worth knowing before you file a bug. What was fixed is in the git
history and the release notes.

## The reader itself

- **Deep sleep** follows the stock firmware's way down step by step, but the
  current it draws has only been measured on one reader. If yours loses more than
  one or two percent a day while asleep, the hourly `asleep for` lines in the log say
  how deep it got.
- **A power cut during the last second of an update**, while the kernel itself is
  being written, can leave the card unable to boot. Write the card again from a
  computer; your files on it are not touched by that second.
- The waveform belongs to a batch of panels. Yours comes from your own card; do not
  use somebody else's.
- There are two revisions of the board with different wiring of the power chip.
  Both are recognised, one of them has been used much more than the other.

## Reading

- **Protected books** (Kindle, Adobe, Kobo purchases) cannot be opened.
- **PDF**: JPEG 2000 and JBIG2 pictures show as light boxes, shadings are not drawn,
  old Type 1 fonts are replaced by similar ones. Files over 160 MB are refused.
- **CBR**: only comics packed without compression, which is most of them. Others: turn
  them into CBZ.
- **AZW3** without a MOBI part is read in a simplified way: text and pictures, no links
  inside the book.
- Fonts embedded in EPUBs are ignored; yours are used.
- PDFs and comics can be bookmarked and noted, not highlighted.

## Network

- WPA2 and open networks on 2.4 GHz. No WPA3, no enterprise networks.
- The browser runs JavaScript, but sites that insist on checking for a full browser
  may turn it away.
- VPN: WireGuard only.
- Files over 2 GB cannot be downloaded.
- As a USB drive the card shows its Linux partition. Windows and macOS need
  [GlyphexOS Desktop](https://github.com/GlyphexOS/desktop), or use FTP.

## Translations

- Labels, buttons and everything new since 0.13.1 were translated by hand (by the AI
  that helps to write this, not by native speakers). Many longer explanations are older machine
  translations and can sound odd. Corrections are very welcome
  ([sdk/translations.md](sdk/translations.md)).
- Names and descriptions of apps in the App Store are in English.

## For developers

- Packages are not walled off from each other. The permissions in a manifest are
  information, not a fence.
- The kernel may not be larger than 4.5 MiB: the stock boot loader reads no more. The
  build refuses a larger one. App code belongs in packages.
- The L2 cache is off.
