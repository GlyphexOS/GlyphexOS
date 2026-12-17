# App repositories (App Store sources)

The App Store shows apps from **sources**: app repositories. The official
GlyphexOS repository ([GlyphexOS/apps](https://github.com/GlyphexOS/apps)) is
always there; anybody can host another one, and users add it in
**App Store › Sources › Add**.

A repository is nothing more than a folder of static files on an HTTPS
server: a GitHub repository, GitHub Pages, any web host.

```
<base URL>/
├── index.ini            the catalogue (required)
├── apps/<id>.gxa        the packages
└── icons/<id>.png       icons (optional, shown before an app is installed)
```

The **base URL** is the folder that contains `index.ini`, with a trailing
slash, e.g. `https://raw.githubusercontent.com/you/glyphex-apps/main/`.
For a GitHub repository the user may simply type `you/glyphex-apps` (or
`you/glyphex-apps/branch`); the store turns it into the raw.githubusercontent
address. Plain `http://` is refused.

## index.ini

`key = value` lines like `manifest.ini`; `#` and `;` start comments.

```ini
[repository]                     ; optional, describes the source
name = Example apps              ; shown in App Store > Sources
description = Small tools for the Kobo by Example Person.
maintainer = Example Person
homepage = https://example.com

[com.example.hello]              ; one section per app: its package id
name = Hello Kobo
version = 1.2.0                  ; compared with the installed version (1.10.0 > 1.9.2)
author = Example Person
category = Tools                 ; Reading, Internet, Writing, Drawing, Pictures, Games, Tools, Faith
description = One line or a paragraph shown on the app's page.
file = apps/com.example.hello.gxa      ; relative to the base URL
size = 5123                      ; bytes
sha256 = 64 hex digits           ; of the .gxa: checked before it is installed
icon = icons/com.example.hello.png     ; optional
api = 2                          ; the API level the app needs (manifest 'api')
permissions = files, network     ; shown on the app's page
; GlyphexOS 0.8+ (older stores ignore them), from the same keys in manifest.ini:
changes = What is new in this version: on the app's page and in the "updated" notification
changelog = changelogs/com.example.hello.md    ; all versions, newest first (0.13.1+)
requires = org.glyphex.files     ; apps installed together with this one
min_system = 0.8.0               ; the oldest GlyphexOS it runs on
```

To keep an app version away from readers whose GlyphexOS is too old, raise
its `api` (older App Stores refuse an API level they do not have) and set
`min_system`.

An app section without `name`, `version`, `file` or a 64-digit `sha256` is
ignored. The `id` must be the package's id from its `manifest.ini`.

## Making one

`tools/mkappsrepo.py` builds everything from a folder of package folders:

```bash
tools/mkappsrepo.py --packages my-packages --out my-repo \
    --name "Example apps" --description "Small tools for the Kobo." \
    --maintainer "Example Person" --homepage https://example.com
```

Push `my-repo` to a GitHub repository (or upload it anywhere) and give
people its address. Publishing a new version: bump `version` in the app's
`manifest.ini`, say what changed at the top of its `CHANGELOG.md`
([packages.md](packages.md)), run the tool again,
push. Devices see it at their next automatic check (hourly by default,
Settings > Updates) or when the store is opened, and can install it by
themselves (Settings > Updates > App updates).

The official catalogue is made the same way: the GlyphexOS/apps repository
keeps the sources in `src/` and its `make repo` writes `index.ini`, `apps/`
and `icons/` next to them.

## How the device uses sources

- The list is `~/.local/share/org.glyphex.store/repos.ini` (one `[name]`
  section per added source with `url =` and `enabled = yes|no`). The App
  Store writes it; the system's automatic update check reads it too.
- **Same app in two sources**: the first source in the list that offers the
  id is shown (the official one comes first).
- **Updates come only from where an app came from.** The store records the
  source of every app it installs (`origins.tsv` next to `repos.ini`), so an
  added source can never replace an app installed from another one.
- Installing from an added source asks once per session: apps run with the
  same rights as the built-in ones, and GlyphexOS does not review them.
- Removing a source keeps the apps installed from it (they just get no more
  updates).
- Downloads go through the system HTTPS client: certificates are checked,
  and the `.gxa` is only put into `~/Apps` when its SHA-256 matches.

For testing in the simulator, `GXSIM_STORE_URL=file:///path/to/repo/`
replaces the official source, and `file://` sources can be added too.
