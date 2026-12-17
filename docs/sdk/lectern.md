# Lectern — the bundled reading manager

Lectern (`packages/lectern`, id `org.glyphex.lectern`) opens every format
GlyphexOS supports: EPUB, KEPUB, MOBI/AZW, AZW3, FB2, TXT, HTML, RTF
(reflowed text), PDF, CBZ, CBR and pictures (pages). It is a normal
reading manager built only on the public API ([reading-managers.md](reading-managers.md)),
so it doubles as a worked example.

## Using it

| Gesture | Action |
|---|---|
| tap the right third / swipe left | next page (comics read right-to-left: the left side) |
| tap the left third / swipe right | previous page |
| tap the middle | menu |
| tap a link (underlined) | follow it (footnotes, cross references); *Go back* in the menu returns |
| long-press the top-right corner | add / remove a bookmark (a ribbon marks bookmarked pages) |

Settings → Reading → *Page turning* switches to "tap anywhere, left half
goes back" or "swipe only".

**The menu**: top bar with *‹* (back to the library), the title,
*Contents*, *Aa* (text) or *View* (pages), *Light*. Bottom bar with the
chapter, the page / percentage, a progress slider to jump anywhere, and
*‹ Previous*, *Go back*, *Next ›* (chapters in books; the previous / next
chapter of a manga series).

**Contents** has tabs: *Contents* (the book's table of contents, current
chapter marked), *Series* / *Chapters* (every book or chapter of the series
with its read state; tap to switch), *Bookmarks*.

**Aa** (books): font (every installed family, including the user's own fonts in `~/Fonts`),
size, line spacing, margins, darkness, justification, hyphenation,
publisher styles, dark mode. Changes apply at once and are saved in the
system settings (Settings → Reading), so they also apply to other books.

**View** (comics and PDFs): whole page / fit width, page order, *Flash
every page* (comics: clean pages with no ghosting; on by default), *Trim
white margins* (PDFs: makes text much larger; on by default), dark mode.

**Footer** (books): the pages left in the chapter and the page number in
the whole book. The total is counted in the background while you read, and
remembered per book and layout. Until then the percentage is shown.

**At the end** of a book Lectern marks it finished and offers the next book
of the series. At the end of a manga chapter it opens the next chapter
directly (with a short "Chapter 13" note), and going back from the first
page opens the previous chapter at its last page. Turn this off with
Settings → Reading → *Continue the series*.

## Typesetting

- **CSS**: type, class, id, descendant and child selectors, `:first-child`,
  specificity, `!important`, inline `style`. Properties: font size, weight,
  style, family (monospace), text-align, text-indent, margins, display,
  page breaks, white-space, text-transform, small caps, vertical-align
  (super / sub), list styles. Sizes are kept within readable bounds.
- **Line breaking**: greedy, justified, with **hyphenation** (Liang's
  algorithm, US English patterns, at least 2 letters before and 3 after a
  break), breaks after dashes, and a character fallback for very long words.
- **Pages**: no single first line of a paragraph at the bottom (orphans), no
  single last line at the top (widows), headings kept with what follows.
- **Paragraphs** that touch with no spacing and no indent (common in
  converted books) get a first-line indent so they do not run together.
- **Images** are scaled to the text width (never more than 1.5× their size)
  and to the page height; small decorative images keep their size.
- **Fonts**: TrueType via `gx.font.family`, kerned, quarter-pixel
  positioning, Noto Sans fallback for missing characters.

Positions are word numbers within a chapter, so the reading position
survives font and size changes.

## Files

| File | Purpose |
|---|---|
| `main.lua` | start-up, gestures, menu, contents, settings panels, saving, series hand-over |
| `reflow.lua` | reflowable books: chapters, stylesheets, positions, page counts, drawing |
| `typeset.lua` | the layout engine: CSS cascade, paragraphs, line breaking, pagination |
| `css.lua` | CSS parser and selector matching |
| `hyph.lua`, `hyph/` | hyphenation (patterns © Gerard D.C. Kuiken, see `hyph/README`) |
| `paged.lua` | comics, PDFs and pictures: fitting, trimming, scrolling, prefetching |

Lectern keeps its own preferences, bookmarks and page counts in
`~/.local/share/org.glyphex.lectern/`.

## Limits

See [../known-issues.md](../known-issues.md): PDFs and comics can be bookmarked and noted but
not highlighted; PDF Type 1 fonts are replaced by metric-compatible stand-ins;
JPEG 2000 / JBIG2 images in PDFs show as light boxes; CBR files with
compressed pages must be converted to CBZ; AZW3 (KF8-only) books are read
without internal links; DRM-protected books cannot be opened.

## Reading timer (0.6.0)

Timer in the menu: read for a set time (5 minutes to 4 hours). When the time
is up a banner covers the page - a picture (sleepy cat, moon and stars, cup
of tea, bookworm, sunny day, plain), your message and how long you read - until
you close it or take 5 more minutes. "Let me finish the page" waits for the
next page turn. The timer ends when the book is closed or the Kobo sleeps.
Settings: Settings > Reading > Reading timer (`timer_*` in `settings.ini`).

