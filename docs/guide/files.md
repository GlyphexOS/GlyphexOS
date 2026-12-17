# Getting files on and off

Your files are in your home folder. Its name is the one you chose in the setup, or `reader`. The important
folders are `Books`, `Documents`, `Pictures`, `Fonts`, `Dictionaries` and `Downloads`.

## USB cable

1. Connect the reader to the computer and tap *Connect* on the reader.
2. Its card appears as a drive. Go to `home`, then your name, then `Books`, and copy.
3. Eject the drive on the computer, then pull the cable.

This works directly on **Linux**. Windows and macOS do not know the file system (ext2). Use Wi-Fi there, or
[GlyphexOS Desktop](https://github.com/GlyphexOS/desktop) with the card in a card reader.

Any charger works. The reader asks first whether you want to connect or only charge.

## Wi-Fi, with any FTP program

1. Switch Wi-Fi on. *Settings › Wi-Fi & FTP › Address for your computer* shows something like
   `ftp://192.168.1.50`.
2. Open this address on the computer: in the file manager on Linux, in the Explorer's address line on Windows,
   or in a program such as [FileZilla](https://filezilla-project.org) or Cyberduck on a Mac.
3. Any user name works. The password is empty until you set one in the same place.

You see the whole card, so leave folders like `usr` and `boot` alone. FTP is not encrypted: it is meant for
your own Wi-Fi. With a password set, strangers in the same network cannot get in. *When Wi-Fi turns on or off*
decides whether FTP runs at all.

## KDE Connect

With the app *KDE Connect* from the App Store the reader appears in
[KDE Connect](https://kdeconnect.kde.org) on your computer (Linux, Windows, macOS) and in GSConnect. Send files
both ways, and what you copy on one is in the clipboard of the other. That makes long passwords and addresses
easy.

## Straight from the internet

*Catalogs* opens free libraries and your own calibre server, *Downloads* loads links and torrents, the *Browser*
saves files. All of them are in the App Store.

## The card in the computer

[GlyphexOS Desktop](https://github.com/GlyphexOS/desktop) opens the card in a card reader on every system: books,
collections, settings, logs, encrypted homes, backups.
