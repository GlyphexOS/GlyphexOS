# Translation cleanup (hand rewrite of old machine translations)

Started 2026-12-18. Goal: every long text that was still an early machine translation is
rewritten by hand (see CLAUDE.md "Texts and languages"). Short texts and everything since
0.13.1 were already done by hand.

**Scope**: the system catalogue (`rootfs/usr/share/glyphex/locale/*.po`), the built-in
packages (same catalogue), and every app in `../GlyphexOS-apps/src/*/locale/*.po`.
The website, the desktop app and the org repo have no translations (English only).

**What counts as "old"**: msgids of 60 or more characters (the short ones were redone in 0.13.1).
Script to list them: see "How to continue" below.

## Rules that every language must follow (learned the hard way)
- Look at the catalogue first and keep **one register** per language: de Sie, fr vous, es usted,
  it impersonal infinitive ("Toccare…"), pt você, nl je, pl ty (imperative: "Stuknij"), ru вы,
  uk ви, cs vy, sv du, tr siz, id Anda, vi bạn, ko 하십시오/합니다, ja です・ます, zh no pronoun,
  ar/fa/he/hi/th/el polite imperative as in the catalogue.
- Use the catalogue's term for the same thing: Reading manager / Home manager (es "App de lectura",
  fr "Appli de lecture", de "Lese-Manager", …), Front light, Library, Collection, Recovery key,
  settings paths ("Settings > Power & battery", "Wi-Fi & FTP") exactly as the section is named
  in that language.
- Keep `%s %d %lld %%` and `\n` exactly. Folder names on the card stay English (Books, Pictures,
  Fonts, Dictionaries, Manga, VPN). "App Store" stays "App Store" (ar/fa/he may use their store name as in the catalogue).
- `%s` = "PIN" or "password" is a bare noun: write "your lock (%s)"-style so gender never breaks.

## Status: system catalogue, 180 long texts — DONE
Done (all 22 languages): the 180 long system texts, msgid >= 60 chars, written 2026-12-18

## Status: apps (GlyphexOS-apps)
Todo (not started): bible (19 long texts), browser (18), and about 140 more spread over the other apps.
Bump `version` + CHANGELOG of every app that is touched (see CLAUDE.md), then tools/publish.sh.

## How to continue
1. List the long msgids: parse `de.po`, keep `len(msgid) >= 60`.
2. Per language write `N<TAB>translation` lines (N = index in that list, `\n` for newlines),
   map to `english<TAB>translation` and run `python3 tools/i18n.py fill <lang> <file> [app dir]`.
   It overwrites existing entries and checks placeholders.
3. `python3 tools/i18n.py missing [dir]` must print nothing.
