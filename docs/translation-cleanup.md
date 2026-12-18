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

## Status: apps (GlyphexOS-apps, 144 unique long texts in 26 apps) — DONE in all 22 languages
Published to GlyphexOS/apps (patch versions bumped three times on 2026-12-18, last commit "Apps for GlyphexOS 0.14.0").
Method: the 144 unique long English texts are listed once (number = index), one
`N<TAB>translation` file per language, mapped to `english<TAB>translation` and filled into
all 26 app dirs at once with `tools/i18n.py fill <lang> <file> ../GlyphexOS-apps/src/<app> ...`.
Extra short labels that were wrong (e.g. "Bookmark this page", "New alarm", "Browse", "Study tools")
were fixed in the same fill file for the languages where I had to quote them.
After each batch: bump `version` + CHANGELOG of every touched app, `check_apps.py`,
`tools/publish.sh`, push GlyphexOS-apps (do NOT create a system release for this).
Quoted button names inside a long text must equal the app catalogue's own label for that button.

## NOT shipped yet
The system catalogue (`rootfs/usr/share/glyphex/locale/*.po`, 180 texts x 22 languages) is committed and
pushed to GlyphexOS/GlyphexOS main, but devices only get it with the next system release
(0.14.1: bump `GLYPHEX_VERSION` + os-release, docs/release-notes/0.14.1.md, `make test`,
`tools/publish.sh`, `gh release create`).

## Still to do (next chats)
1. Second pass over SHORT (< 60 chars) and MEDIUM (30-59) texts of every app catalogue and of the
   system catalogue, language by language, looking for wrong words (see findings below).
2. Check long texts again where they sit below the 60 character cut but are sentences.
3. Native-speaker review is still wanted for ar fa he hi th (right-to-left and non-Latin scripts) and for
   the register choices listed at the top (it uses the impersonal infinitive, zh avoids pronouns).
4. Release 0.14.1 with the system translations (see above).
5. The tools could grow a `tools/i18n.py check-quotes` that compares quoted button names in long texts with the catalogue.

## Found while working: short texts that are still bad (second pass needed)
The catalogues of the apps still hold many badly machine-translated SHORT texts. Examples
seen in `browser`/`clock`/`hardcover` (check every app, every language):
- "Bookmark this page": tr "Bu sayfayı bir not defteri oluşturun", fa "...چوب الف کنید", th (doubled), ru, he, vi
- "New alarm": ru "Новая тревога", uk "Нова нагадування", vi "Sóng báo mới", ja "新しいアラームです", ko "새 알람이야", zh "新的报警"
- system zh: "%d of %d (%d%%)" -> "%2$d人中有%1$d人(%3$d %% ) 是这样的" (wrong meaning)
- hi uses "एप्पल स्टोर" for App Store in some places; ko "앱 스토어" vs "App Store"
Suggested next step: dump all msgids with len < 60 of an app, read the language column by eye,
fix the wrong ones (sort by app popularity: browser, clock, matrix, hardcover, bible, files).
Medium texts (30-59 chars) were not looked at at all.

## How to continue
1. List the long msgids: parse `de.po`, keep `len(msgid) >= 60`.
2. Per language write `N<TAB>translation` lines (N = index in that list, `\n` for newlines),
   map to `english<TAB>translation` and run `python3 tools/i18n.py fill <lang> <file> [app dir]`.
   It overwrites existing entries and checks placeholders.
3. `python3 tools/i18n.py missing [dir]` must print nothing.
