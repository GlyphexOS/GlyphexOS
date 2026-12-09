# The web engine (require "web")

The web engine is not part of the system: it is the Browser package's native
library `lib/web.so` (sources: `packages/browser/native/`, built by `make`;
how native libraries work: [native.md](native.md)). The Browser's Lua code
uses it with

```lua
local web = require("web")
```

Another package that wants to show web pages copies `lib/web.so` into its
own `lib/` folder (or builds it from the sources). What the engine supports:
[../browser.md](../browser.md).

## Pages

```lua
local pg = web.open("https://en.m.wikipedia.org/", {
  zoom = 2.5,           -- device pixels per CSS pixel (2.5 is phone-like text)
  width = 1072, height = 1270,   -- viewport in device pixels
  reader = false,       -- reader view: the article only, book typography
  light = false,        -- no page styles, no web fonts
  images = true,
  adblock = true,       -- also respects the per-site switch (adblock_site)
  hide_fixed = true,    -- drop fixed / sticky bars
  font = 0,             -- 0 the site's, 1 sans, 2 serif
  method = "POST", body = "q=x", content_type = "application/x-www-form-urlencoded",
  referer = "https://...",
})
```

The page loads in its own task. `web` events report progress
(`ev.id == pg:id()`):

| `ev.what` | meaning |
|---|---|
| `progress` | bytes arrived (redraw a loading screen) |
| `ready` | laid out: draw it (pictures may still come) |
| `images` | more pictures decoded: redraw |
| `layout` | laid out again (pictures without a size arrived): redraw |
| `done` | everything loaded |
| `error` | failed: see `status().error` |
| `download` | not a web page: save it with `pg:save(path)` |

| Method | |
|---|---|
| `pg:status()` | `{ state = "loading"/"styling"/"ready"/"done"/"download"/"error", url, title, error, content_type, filename, refresh, bytes, size, height, images, images_loaded, blocked, scripts, forms, https, cf_challenge, reader_ok, needs_js, fixed_hidden, cert_error, load_ms }` |
| `pg:draw(x, y, w, h, scroll)` | draw the document area `[scroll, scroll + h)` at screen `(x, y)` |
| `pg:hit(x, y, [slop])` | what is at document point `(x, y)`: `{ kind = "link", url, text }`, `{ kind = "control", ctl, type, name, text }`, `{ kind = "image", url }` or nil |
| `pg:next_page(y, h)` / `pg:prev_page(y, h)` | the next / previous scroll position; never cuts a line of text |
| `pg:anchor(name)` | y of `#name`, or nil |
| `pg:find(text, [from_y], [backwards])` | y of the next match, or nil |
| `pg:form_value(ctl)`, `pg:form_set(ctl, text)`, `pg:form_checked(ctl)`, `pg:form_toggle(ctl)`, `pg:form_placeholder(ctl)` | form controls |
| `pg:form_options(ctl)` | `labels, selected_index` (0-based) of a `<select>`; `pg:form_select(ctl, index)` |
| `pg:submit(ctl)` | `url, method, body` of the request the control's form makes: open it with `web.open` |
| `pg:save(path)` | write a downloaded file |
| `pg:relayout([zoom], [width], [height])` | lay out again (text size) |
| `pg:stop()`, `pg:close()` | stop loading / free the page (also when collected) |

## Settings shared by all pages

| Function | |
|---|---|
| `web.prefs([t])` | read (and with a table, change) `{ user_agent, do_not_track, block_third_party_cookies, https_upgrade, private_mode, cookies, cookie_count }` |
| `web.clear_cookies()` | |
| `web.adblock_site(host, [enabled])` | is blocking on for this site (and switch it) |
| `web.adblock_reload()` | re-read the rule files |
| `web.allow_insecure(host)` | accept this host's invalid certificate until restart |
| `web.resolve(base, href)`, `web.host(url)` | URL helpers |

## Drawing on E Ink

Draw the page with `pg:draw`, then `gx.screen.refresh("text")` (GL16, no
flash). After `images` events, redraw with `"text"` as well. Use `"full"`
only for a new page. The Browser does exactly this.
