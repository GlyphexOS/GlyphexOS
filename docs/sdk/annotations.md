# Book annotations (`require("annotations")`)

Highlights, notes, bookmarks and favourites are shared between reading
managers and the Notes app through a system Lua module
(`rootfs/usr/lib/glyphex/lua/annotations.lua`). One file per book in the
user's Notes folder, next to a readable Markdown copy:

```
/home/reader/Notes/Books/Pride and Prejudice - Jane Austen.notes   (Lua table)
/home/reader/Notes/Books/Pride and Prejudice - Jane Austen.md      (Markdown export)
/home/reader/Notes/*.txt                                            (free notes, Notes app)
```

```lua
local ann = require("annotations")
local store = ann.open(gx.reader.book())          -- or ann.open_file(path)
store:add{ kind = "highlight", scope = "text", spine = 3, w0 = 120, w1 = 134, pos = "r1:3:120",
           text = "It is a truth universally acknowledged", chapter = "Chapter 1", page = 1 }
for _, it in ipairs(store:filter("note")) do print(it.note) end
store:update(item); store:remove(item.id)
ann.list_books()                                  -- every book with annotations
ann.open_at(path, pos)                            -- open a book at a position
ann.take_open_request(book.path)                  -- in a reading manager: where to start
```

Item fields: `id, kind ("highlight"|"note"|"bookmark"|"favorite"), scope
("text"|"page"|"chapter"|"book"), pos (the reading manager's position string),
w0/w1 (word range), text, note, chapter, page, percent, label, favorite,
created, modified`. Positions are opaque to everyone but the reading manager
that wrote them; Lectern uses `r1:<chapter>:<word>` and `p1:<page>:<y>`.
