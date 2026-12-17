#!/bin/bash
# Prepare everything a new GlyphexOS version needs on GitHub (docs/updates.md):
#   1. the system update: build/release (a GitHub release on GlyphexOS/GlyphexOS)
#   2. the App Store: ../GlyphexOS-apps (pushed to GlyphexOS/apps): its apps are
#      built against this kernel (native libraries checked against the kernel's
#      exports) and the catalogue (index.ini, apps/, icons/) regenerated
# Commits the apps repository; pushing and creating the release are printed
# as the commands to run.
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
APPS="$(dirname "$REPO")/GlyphexOS-apps"
cd "$REPO"
VER=$(sed -n 's/#define GLYPHEX_VERSION *"\(.*\)"/\1/p' include/glyphex/kernel.h)
# every text in every language (CLAUDE.md "Texts and languages")
python3 tools/i18n.py missing
[ -d "$APPS/src" ] && python3 tools/i18n.py missing "$APPS"/src/*/
make -j"$(nproc)" >/dev/null
make release >/dev/null
if [ ! -f "$APPS/Makefile" ]; then
  echo "publish: $APPS has no Makefile: clone GlyphexOS/apps next to this repository" >&2
  exit 1
fi
make -C "$APPS" -j"$(nproc)" GLYPHEX="$REPO" repo | tail -2
if [ -n "$(git -C "$APPS" status --porcelain)" ]; then
  git -C "$APPS" add -A
  git -C "$APPS" commit -q -m "Apps for GlyphexOS $VER"
  echo "apps repository: committed"
else
  echo "apps repository: no changes"
fi
echo
echo "To publish GlyphexOS $VER:"
echo "  git -C $APPS push -u origin main"
echo "  gh release create v$VER --repo GlyphexOS/GlyphexOS --title \"GlyphexOS $VER\" --notes-file $REPO/build/release/release-notes.md $REPO/build/release/glyphexos-$VER.gxu $REPO/build/release/glyphexos-update.ini"
