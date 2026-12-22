#!/usr/bin/env bash
# Copies of Wine's unix libraries for several Windows processes in the app ("slots",
# docs/m5/multiprocess.md): one process needs its own copy of every global of ntdll.so,
# win32u.so and the drivers, and dyld gives that only to a library with its own path.
#
#   scripts/stage-slots.sh [N]      N = number of slots, default $WINE_SLOTS or 1
#   WINE_RUNTIME=<dir>              the staged runtime (default build/wine-runtime)
#
# Run by scripts/stage-all.sh (WINE_SLOTS=<n> scripts/stage-all.sh ...); can be run again on a
# staged runtime with another N.
#
# Layout under wine/lib/wine/aarch64-unix/:
#   *.so                 slot 0: the libraries as built, install names @rpath/<lib>.so
#   slot<k>/*.so         slots 1..N-1: copies with install names @rpath/slot<k>/<lib>.so that
#                        depend on each other by those names (rpath @loader_path/..)
#   mpzone.so, slot<k>/mpzone.so   (N >= 2) the slot's malloc zone, in place of libSystem
#   winedllcode*         signed code of the PE DLLs: shared by all slots, never copied
# With N = 1 nothing is added and the libraries are exactly the built ones.
#
# Every copy is a real file (no symlinks: re-signing tools such as Sideloadly sign each Mach-O
# file in the bundle, and dyld identifies a library by its real path). project.yml's "Bundle
# Wine runtime" phase signs every *.so below wine/, which includes the slots. The ad-hoc
# signatures made here are replaced there.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RT="${WINE_RUNTIME:-${ROOT}/build/wine-runtime}"
N="${1:-${WINE_SLOTS:-1}}"
[[ "$N" =~ ^[0-9]+$ ]] && (( N >= 1 && N <= 32 )) || { echo "error: number of slots must be 1..32, not '$N'" >&2; exit 2; }
U="${RT}/wine/lib/wine/aarch64-unix"
[[ -f "$U/ntdll.so" ]] || { echo "error: no staged runtime in ${RT} (scripts/stage-all.sh)" >&2; exit 1; }
SYS=/usr/lib/libSystem.B.dylib

LIBS=()
for f in "$U"/*.so; do
  b="$(basename "$f")"
  case "$b" in winedllcode-*|mpzone.so) ;; *) LIBS+=("$b") ;; esac
done

rename() {  # file, install_name_tool arguments...
  local f="$1" err; shift
  err="$(install_name_tool "$@" "$f" 2>&1 | grep -v 'invalidate the code signature' || true)"
  if [[ -n "$err" ]]; then
    echo "error: $(basename "$f"): $err" >&2
    echo "  (no room for longer install names: relink the unix libraries with scripts/build-wine-ios.sh, which" \
         "passes -headerpad_max_install_names; delete build/wine-ios/dlls/*/*.so first)" >&2
    exit 1
  fi
  codesign -f -s - "$f" 2>/dev/null || { echo "error: codesign $f" >&2; exit 1; }
}

rm -rf "$U"/slot[0-9]* "$U/mpzone.so"
if (( N == 1 )); then
  for l in "${LIBS[@]}"; do   # undo an earlier N >= 2
    if otool -L "$U/$l" | grep -q '@rpath/mpzone.so'; then rename "$U/$l" -change @rpath/mpzone.so "$SYS"; fi
  done
  echo "slots: 1 (one Windows program per app run)"
  exit 0
fi
nm -gU "$U/ntdll.so" | grep -q ___wine_mp_teardown || { echo "error: this ntdll.so has no slot support (patches/wine/mp)" >&2; exit 1; }

# For the platform the libraries were built for (tests/mp-app stages a macOS bundle).
if vtool -show-build "$U/ntdll.so" | grep -q 'platform MACOS'; then CC=(xcrun --sdk macosx clang -arch arm64)
else CC=(xcrun --sdk iphoneos clang -target arm64-apple-ios27.0 -isysroot "$(xcrun --sdk iphoneos --show-sdk-path)"); fi
"${CC[@]}" -O2 -Wall -dynamiclib -Wl,-reexport-lSystem -Wl,-headerpad_max_install_names -install_name @rpath/mpzone.so \
  -o "$U/mpzone.so" "${ROOT}/shared/slots/mp_slot_zone.c"
for l in "${LIBS[@]}"; do
  if ! otool -l "$U/$l" | grep -q __objc_imageinfo; then :; else
    echo "error: $l contains Objective-C code: dyld never unloads it, so its slot could be used only once" >&2; exit 1
  fi
done

for (( k = 1; k < N; k++ )); do
  mkdir "$U/slot$k"
  cp "$U/mpzone.so" "$U/slot$k/mpzone.so"
  rename "$U/slot$k/mpzone.so" -id "@rpath/slot$k/mpzone.so"
  for l in "${LIBS[@]}"; do
    cp "$U/$l" "$U/slot$k/$l"
    args=(-id "@rpath/slot$k/$l")
    for dep in $(otool -L "$U/$l" | awk '/^\t@rpath\// {print $1}'); do
      d="${dep#@rpath/}"
      [[ "$d" == "$l" || ! -f "$U/$d" || "$d" == mpzone.so ]] || args+=(-change "$dep" "@rpath/slot$k/$d")
    done
    if otool -L "$U/$l" | grep -q '@rpath/mpzone.so'; then args+=(-change @rpath/mpzone.so "@rpath/slot$k/mpzone.so")
    else args+=(-change "$SYS" "@rpath/slot$k/mpzone.so"); fi
    old="$(otool -l "$U/$l" | awk '/LC_RPATH/{r=1} r&&/ path /{print $2; exit}')"
    if [[ -n "$old" ]]; then args+=(-rpath "$old" @loader_path/..); else args+=(-add_rpath @loader_path/..); fi
    rename "$U/slot$k/$l" "${args[@]}"
  done
done
for l in "${LIBS[@]}"; do
  if ! otool -L "$U/$l" | grep -q '@rpath/mpzone.so'; then rename "$U/$l" -change "$SYS" @rpath/mpzone.so; fi
done

# No name may point into another slot: a mixed-up slot shares globals and can't be unloaded.
for (( k = 1; k < N; k++ )); do
  bad="$(for f in "$U/slot$k"/*.so; do otool -L "$f" | tail -n +2; done | awk '/@rpath\//{print $1}' | grep -v "^@rpath/slot$k/" || true)"
  [[ -z "$bad" ]] || { echo "error: slot$k depends on: $bad" >&2; exit 1; }
done
one=$(cat "$U"/slot1/*.so | wc -c)
line="slots: $N, ${#LIBS[@]} libraries each, $(awk -v b="$one" 'BEGIN{printf "%.1f", b/1048576}') MB per slot, $(awk -v b="$one" -v n="$N" 'BEGIN{printf "%.1f", b*(n-1)/1048576}') MB more than one slot"
echo "$line" | tee -a "$RT/MANIFEST.txt"
