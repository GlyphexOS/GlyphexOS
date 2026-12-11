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
| `library.lua` | Library tab (0.8): sections (All, Books, Comics, Favourites, Reading now, Not started, Finished, and the user's own *collections*), layouts List / Grid / Shelves, cover sizes, sorts (Recent, Title, Author, Series, Added, Progress, My order in a collection), series pages with a *Continue* card, selection mode (collection, favourite, delete), delete with confirmation. Kept in `~/.config/org.glyphex.atrium/library.lua` |
| `apps.lua` | Apps tab (0.8): the user's order, folders (a 2×2 icon tile, its own page), three icon sizes, names on/off, hold for Move / Add to folder / Details / Remove. Kept in `~/.config/org.glyphex.atrium/apps.lua` |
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
| long press | book | Open, Open with…, Favourite, Add to collection…, (in a collection: remove, move), Mark as finished / unread, Start over, Details, Select several…, Delete… |
| long press | series | Open, Favourite, Add to collection…, mark all as finished / unread, Select several…, Delete the whole series… |
| tap | the section button | All books, Books, Comics, Favourites, Reading now, Not started, Finished, the collections, New / Manage collections |
| tap | the round settings button | Layout, cover size, series as one entry, progress, author line, orientation, collections |
| tap | a shelf's title (Shelves layout) | that section as a list or grid; Back returns to the shelves |
| long press | app | Open, Move…, Add to folder…, Details, Remove… |
| long press | folder | Open, Move…, Rename…, Remove folder |
| swipe right | series page (first page) | back to the library |

Atrium keeps only the arrangement (library.lua, apps.lua in its config
folder); books, progress and apps come from the system each time it is
shown. After an update it shows "What's new" (`ui.check_whats_new`) and then
the notices that wait (`ui.show_notices`).

## The Reading tab (0.6.0)

Between Library and Apps: the reading calendar, goals and statistics
(`packages/atrium/reading.lua`, numbers from the shared library
`/usr/lib/glyphex/lua/reading_stats.lua` over `gx.books.journal`).

- **Overview**: today (with a minutes-a-day goal), the streak, this week by
  day, the main goal with its pace, totals for the week, month, year and all
  time (hours, pages, books), the books being read with the time left.
- **Calendar**: the whole year, a square per day shaded by reading time, a
  ring on the days a book was finished; tap a day for its sessions, a month
  for its own page.
- **Goals**: books, pages or hours in a year, books a month, minutes a day.
  Each shows where you should be today on a straight line, ahead/behind by
  how much, what is needed from now on (a book every n days, minutes a day
  from your own time per book), and where your pace so far would end.
- **Stats**: the last 30 days, hours and books by month, time of day,
  weekdays, speed, sessions; the library (finished, reading, unread), kinds,
  authors, series; records.
- **Books**: every book read, with time, days taken and time left.

