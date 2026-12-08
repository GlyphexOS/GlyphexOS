# Atrium, the bundled home manager

Source: `packages/atrium/` (installed as `/home/reader/Homes/atrium.gxa`).

```
┌──────────────────────────────────────────────┐
│ Library               14:05   ☀   58% [▮▮ ]  │  top bar (104 px)
├──────────────────────────────────────────────┤
│ (Books)(Comics)(All)           (Sort: Recent)│
│ ┌┬─┐ Snow White with the Red Hair            │  a series: stacked covers,
│ ││ │ 157 chapters                            │  how much is read, what is next
│ └┴─┘ ▬▬▬───  23 of 157 read · next: Ch. 24   │
│ ┌──┐ Pride and Prejudice                     │  a single book: progress
│ │  │ Jane Austen · 1813                      │  content: Library | Apps | Settings
│ └──┘ ▬▬──── 45% read · today        EPUB 810 KB│
│  …                                           │
│                Page 1 of 2                 › │
├──────────────────────────────────────────────┤
│   ▬▬▬                                        │
│   Library         Apps         Settings      │  dock (156 px)
└──────────────────────────────────────────────┘
```

| File | What it does |
|---|---|
| `manifest.ini` | `id = org.glyphex.atrium`, `type = home` |
| `main.lua` | shell: top bar (title, clock, light, battery), battery and light popovers, dock, tab switching, event routing |
| `library.lua` | Library tab: books and series (`gx.books.list()`, `gx.books.series()`), filters Books / Comics / All, sort Recent / Title / Author / Series, series pages with a *Continue* card and chapter lists, reading progress, long press: open with…, mark finished / unread, start over, details. Covers load one by one after the page appears |
| `apps.lua` | Apps tab: 3-column paged grid of `gx.packages.list("app")`, launch on tap, details dialog on long press, unusable packages greyed out with the reason |
| `settingsui.lua` | Settings tab: categories → settings rendered generically from `gx.settings` → option lists; own page stack (back arrow, swipe right) |
| `icons/*.png` | monochrome icons drawn by `tools/mkicons.py` |

## Top bar

- **Battery** (right): icon and percentage (if `ui.show_battery_percent`).
  Tap: a drop-down panel in the style of the stock Kobo firmware, with a big
  gauge, the exact percentage and the status ("Charging", "About 10 h 40
  min left"). Redrawn on every `battery` event.
- **Front light** (sun): grey when off. Tap: a panel with an on/off switch
  and *Brightness* and *Color temperature* sliders. Dragging previews the
  light live (`gx.light.preview`). Releasing saves it.
- **Clock**: `gx.time.clock()`, redrawn at every minute change.

## Interaction

| Gesture | Where | Result |
|---|---|---|
| tap | dock tab | switch tab (full refresh) |
| tap | the active tab again | rescan (books or apps) |
| swipe left/right | lists | next / previous page |
| swipe right | settings sub-page | back |
| tap | book | open it (`gx.books.open`, with the reading manager the system picks) |
| tap | series | its page: *Continue* card, then every book / chapter in order |
| long press | book | Open, Open with…, Mark as finished / unread, Start over, Details |
| long press | series | mark all as finished / unread |
| long press | app | details dialog |
| swipe right | series page (first page) | back to the library |

Atrium keeps no state of its own yet. Everything comes from the system each
time it is shown.
