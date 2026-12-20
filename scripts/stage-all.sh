#!/usr/bin/env bash
# Stages everything the app bundles from the Wine build into build/wine-runtime/, in the
# order the steps depend on each other. Run it after scripts/build-wine-ios.sh (and
# scripts/build-prefix-template.sh when the template changed), before building the app.
#
#   scripts/stage-all.sh [--x64] [options for stage-wine-runtime.sh...]
#
#   1. scripts/stage-wine-runtime.sh --gui [--x64] ...   wipes build/wine-runtime; ntdll.so,
#        win32u.so, wineuikit.so, the PE DLLs, NLS files, the in-process server, the test
#        programs and the prefix template                (docs/m2, docs/m3/display-driver.md)
#   2. scripts/stage-fonts.sh --into build/wine-runtime   fonts, licences, fonttest
#                                                         (docs/m3/fonts.md)
#   3. scripts/stage-signed-dll-code.sh                   code of all staged PE files as signed
#        dylibs + index, so that they run without a debugger (docs/m3/signed-dlls.md). It
#        identifies PE files by content, so it has to come last and has to be run again
#        whenever a staged PE file changes: a file that is not in the index is silently
#        primed by the debugger, and cannot load at all without one.
#
#   --x64  also stage Box64's box64ec.dll and the x86-64 test programs.
# Every other option goes to stage-wine-runtime.sh (--no-strip, --min-nls, --dlls "...",
# --no-prefix-template). The windowed set (--gui) is always staged.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RT="${ROOT}/build/wine-runtime"
case "${1:-}" in -h|--help) sed -n 2,21p "$0"; exit 0 ;; esac

echo "== 1/3 stage-wine-runtime.sh --gui $*"
"${ROOT}/scripts/stage-wine-runtime.sh" --gui "$@" > "${ROOT}/build/stage-wine-runtime.log" 2>&1 \
  || { tail -20 "${ROOT}/build/stage-wine-runtime.log" >&2; exit 1; }
grep -E '^WARNING|^ntdll.so:|^gui:|^total:' "${ROOT}/build/stage-wine-runtime.log" | awk '!seen[$0]++' || true

echo "== 2/3 stage-fonts.sh --into build/wine-runtime"
"${ROOT}/scripts/stage-fonts.sh" --into "${RT}" > "${ROOT}/build/stage-fonts.log" 2>&1 \
  || { tail -20 "${ROOT}/build/stage-fonts.log" >&2; exit 1; }
tail -3 "${ROOT}/build/stage-fonts.log"

echo "== 3/3 stage-signed-dll-code.sh"
"${ROOT}/scripts/stage-signed-dll-code.sh" -q

# The app must be able to start without a debugger: every staged Wine module has to be in
# the index with all of its code (the test programs with 4 KB sections can't be).
IDX_TXT="${RT}/wine/lib/wine/aarch64-unix/winedllcode.txt"
[[ -f "${RT}/wine/lib/wine/aarch64-unix/winedllcode.idx" ]] || { echo "error: no winedllcode.idx was written" >&2; exit 1; }
if grep -q WARNING "${ROOT}/build/stage-wine-runtime.log"; then
  echo "error: the app's copy of an interface header differs from vendor/wine (see above)" >&2; exit 1
fi
echo "ok: ${RT} ($(du -sh "${RT}" | cut -f1)); signed code report: ${IDX_TXT#${ROOT}/}"
