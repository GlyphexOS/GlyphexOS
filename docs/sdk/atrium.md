# Atrium, the bundled home manager

Source: `packages/atrium/` (installed as `/home/reader/Homes/atrium.gxa`).

```
┌──────────────────────────────────────────────┐
│ Library               14:05   ☀   58% [▮▮ ]  │  top bar (104 px)
├──────────────────────────────────────────────┤
│ 12 books                        (Sort: Title)│
│ ┌──┐ Pride and Prejudice                     │
│ │  │ Jane Austen                             │  content: Library | Apps | Settings
│ └──┘ EPUB · 810 KB                           │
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
| `library.lua` | Library tab: `gx.books.list()`, sort (title/author/recently added), paged rows, covers loaded one by one after the page appears, long press for details, empty state |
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
| long press | book or app | details dialog |

Atrium keeps no state of its own yet. Everything comes from the system each
time it is shown.
