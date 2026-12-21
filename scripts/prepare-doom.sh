#!/bin/bash
# Test game for WiniOS (docs/m4/device-results.md, "First game"): Crispy Doom 7.2 (GPL-2.0, official
# win64 build) with Freedoom: Phase 2 0.13.0 (BSD-3-Clause game data, no original Doom files needed).
# Downloads into vendor/games/dl (pinned SHA-256) and assembles build/games/doom.
# Phone: xcrun devicectl device copy to ... --source build/games/doom --destination Documents/doom, then
#   -run-bottle=games -import-from-documents=doom '-run-exe=Programs\doom\crispy-doom.exe'
#   '-run-args=-iwad freedoom2.wad -warp 1 -skill 2' -run-screen=fit-landscape
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DL="$ROOT/vendor/games/dl"; OUT="$ROOT/build/games/doom"
mkdir -p "$DL"
fetch() {  # url sha256
  local f="$DL/$(basename "$1")"
  [ -f "$f" ] || curl -sSL -o "$f" "$1"
  echo "$2  $f" | shasum -a 256 -c - >/dev/null || { echo "checksum mismatch: $f" >&2; exit 1; }
}
# Crispy Doom publishes no checksum; this is the SHA-256 of the file fetched on 2026-12-21.
fetch https://github.com/fabiangreffrath/crispy-doom/releases/download/crispy-doom-7.2/crispy-doom-7.2.0-win64.zip \
      c04feca63c00fd4c381c53cce8444a2bb520020be38368ce80da60484c94f2ab
# Freedoom's own freedoom-0.13.0-CHECKSUM file lists this value.
fetch https://github.com/freedoom/freedoom/releases/download/v0.13.0/freedoom-0.13.0.zip \
      3f9b264f3e3ce503b4fb7f6bdcb1f419d93c7b546f4df3e874dd878db9688f59
rm -rf "$OUT"; mkdir -p "$OUT"
unzip -q -o "$DL/crispy-doom-7.2.0-win64.zip" -d "$OUT"
unzip -q -j -o "$DL/freedoom-0.13.0.zip" 'freedoom-0.13.0/freedoom2.wad' 'freedoom-0.13.0/COPYING.txt' -d "$OUT"
echo "ok: $OUT ($(du -sh "$OUT" | cut -f1))"
