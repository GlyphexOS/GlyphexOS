#!/bin/bash
# Prepare everything a new GlyphexOS version needs on GitHub (docs/updates.md):
#   1. the App Store repository: ../GlyphexOS-apps (pushed to GlyphexOS/apps)
#   2. the system update: build/release (a GitHub release on GlyphexOS/GlyphexOS)
# Commits the apps repository; pushing and creating the release are printed
# as commands to run (they publish, so a person runs them).
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
APPS="$(dirname "$REPO")/GlyphexOS-apps"
cd "$REPO"
VER=$(sed -n 's/#define GLYPHEX_VERSION *"\(.*\)"/\1/p' include/glyphex/kernel.h)
make -j"$(nproc)" >/dev/null
make release >/dev/null
[ -d "$APPS/.git" ] || git init -q -b main "$APPS"
find "$APPS" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
python3 -I tools/mkappsrepo.py --out "$APPS" | tail -1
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
