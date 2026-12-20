#!/usr/bin/env bash
# Packs the code of the staged Wine PE modules into signed-code dylibs for the app
# (docs/m3/signed-dlls.md). Run after scripts/stage-wine-runtime.sh, before building the app:
#
#   scripts/stage-signed-dll-code.sh [--macos] [extra PE files or directories...]
#
# Input:  build/wine-runtime/wine/lib/wine/aarch64-windows/  (the PE modules the app ships)
#         build/wine-runtime/tests/                           (bundled test programs)
# Output: build/wine-runtime/wine/lib/wine/aarch64-unix/winedllcode-<n>.so, winedllcode.idx,
#         winedllcode.txt (what was packed, what was skipped and why)
# The app's "Bundle Wine runtime" build phase copies that directory and signs every *.so,
# so nothing else has to change. The index identifies PE files by content: run this again
# whenever a staged PE file changes, or the changed file silently goes back to priming.
# Remove the output (rm .../aarch64-unix/winedllcode*) to build an app without signed code.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RT="${WINE_RUNTIME:-${ROOT}/build/wine-runtime}"
PLATFORM=ios
if [ "${1:-}" = "--macos" ]; then PLATFORM=macos; shift; fi
PE="${RT}/wine/lib/wine/aarch64-windows"
[ -d "${PE}" ] || { echo "error: no ${PE} (run scripts/stage-wine-runtime.sh first)" >&2; exit 1; }
INPUTS=("${PE}")
[ -d "${RT}/tests" ] && INPUTS+=("${RT}/tests")
exec python3 "${ROOT}/scripts/make-signed-dll-code.py" --platform "${PLATFORM}" \
     --out "${RT}/wine/lib/wine/aarch64-unix" "${INPUTS[@]}" "$@"
