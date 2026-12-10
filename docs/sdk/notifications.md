# Notifications

A small system service (`userspace/system/notify.c`): a fixed ring of the
last 50 notifications in RAM, saved to `/var/lib/glyphex/notifications` a few
seconds after a change and before sleep or shutdown, readable as
`/proc/notifications`. It has no task of its own and costs nothing while
nobody posts.

The user can turn it off completely (**Settings > Files & apps >
Notifications**); posts are then dropped. The same page has **Send a test
notification**.

## Posting

```lua
local id, err = gx.notify.send{
  title = "Download complete",
  body = "Dune.epub is in Books/Downloads",
  action = "app:org.glyphex.files /home/reader/Books/Downloads/Dune.epub",   -- optional
}
```

`action` says what tapping the notification does: `app:<package id>
<argument>` starts that app with the argument (or brings it back from the
background). The sending app's name is added by the system.

## What the user sees

Every app that uses `ui.run` gets this without doing anything:

- a **banner** below the top bar for 4.5 seconds when a notification arrives
  (`ui.banner_y` moves it, `ui.no_banners = true` silences it);
- the **bell** in `ui.StatusCluster` (`items = { "clock", "bell", ... }`, as
  in Atrium and Lectern) with the number of unread ones;
- tapping the bell or a banner opens the **list**: newest first, a ✕ for each,
  **Clear all**; the ones shown count as read.

## Reading the list

| | |
|---|---|
| `gx.notify.list()` | `{ {id, time, read, app, app_name, title, body, action}, ... }` newest first |
| `gx.notify.get(id)`, `gx.notify.unread()`, `gx.notify.enabled()` | |
| `gx.notify.read({ids})` / `gx.notify.read()` | mark some / all read |
| `gx.notify.clear(id)` / `gx.notify.clear()` | remove one / all |

Every change sends a `notify` event (`ev.key` = `"new"` with `ev.id`,
`"read"` or `"cleared"`).

## Apps in the background

An app can keep running behind the home manager with
`gx.system.background()` (no screen, no input; timers, network and events
continue) — the Matrix client uses it to notify about new messages. Starting
the app again brings it back; it gets a `resume` event with
`ev.result = "launch:<argument>"`.
