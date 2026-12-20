#!/usr/bin/env bash
# Verify the WiniOS fonts on the Mac with the macOS host Wine. Docs: docs/m3/fonts.md
#
#   tests/fonts/run-host.sh [--rebuild] [--list]
#
# build/wine-host (the prefix-template host build) has no FreeType, and it is not touched.
# This script works on an APFS clone of it, build/wine-host-fonts (no extra disk space):
#   1. win32u.so there is relinked with dlls/win32u/freetype.c from $FONTS_REF (default
#      winios/m3-fonts) and the static host FreeType (build/freetype-host), i.e. the same
#      --with-freetype=static code path as on iOS. The host build is compiled with
#      -D__WINIOS__, so the iOS system-font enumeration (CTFontCollection) is what runs.
#   2. build/fonts-runtime (scripts/stage-fonts.sh) is copied to <clone>/fonts, which is
#      where a Wine run from a build tree looks for <data_dir>/fonts.
#   3. fonttest.exe runs in a copy of build/prefix-template ($PREFIX_TEMPLATE overrides).
#      fonts.reg is imported with `reg import` unless the template already has it.
# Two runs: with the Mac's system fonts, and with WINIOS_SYSTEM_FONTS=0 (what an iOS sandbox
# that hides the system fonts would look like). Logs: build/fonts-test/*.log
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
HOST="${ROOT}/build/wine-host"
CLONE="${ROOT}/build/wine-host-fonts"
HOSTSRC="${ROOT}/vendor/wine-host-wt"
FONTS_REF="${FONTS_REF:-winios/m3-fonts}"
FT="${ROOT}/build/freetype-host"
RT="${ROOT}/build/fonts-runtime"
WORK="${ROOT}/build/fonts-test"
REBUILD=0; LIST=""
for a in "$@"; do
  case "$a" in
    --rebuild) REBUILD=1 ;;
    --list) LIST="--list" ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done
[[ -x "${HOST}/wine" ]] || { echo "error: no host Wine in ${HOST} (scripts/build-prefix-template.sh)" >&2; exit 1; }
[[ -f "${FT}/wine-flags.sh" ]] || "${ROOT}/scripts/build-freetype-ios.sh" --host
[[ -f "${RT}/fonts.reg" ]] || "${ROOT}/scripts/stage-fonts.sh"
[[ -f "${HERE}/build/fonttest-aarch64.exe" && "${HERE}/build/fonttest-aarch64.exe" -nt "${HERE}/fonttest.c" ]] || "${HERE}/build.sh" >/dev/null
# shellcheck disable=SC1091
source "${FT}/wine-flags.sh"

# ---- 1. host win32u.so with FreeType, in the clone ------------------------------------------
# Sources the font series changes in win32u (identical to the host branch otherwise).
PATCHED=(freetype.c font.c)
REV="$(git -C "${ROOT}/vendor/wine" rev-parse "${FONTS_REF}") $(cat "${FT}/VERSION")"
if [[ ${REBUILD} -eq 1 || "$(cat "${CLONE}/.fonts-rev" 2>/dev/null)" != "${REV}" ]]; then
  rm -rf "${CLONE}"
  cp -Rc "${HOST}" "${CLONE}"
  mkdir -p "${CLONE}/.fonts-src"
  WARGS=()
  for f in "${PATCHED[@]}"; do
    git -C "${ROOT}/vendor/wine" show "${FONTS_REF}:dlls/win32u/${f}" > "${CLONE}/.fonts-src/${f}"
    WARGS+=(-W "${HOSTSRC}/dlls/win32u/${f}")
  done
  # The exact compile and link commands of the host build, taken from its Makefile, with the
  # patched sources and what configure --with-freetype=static would add.
  (cd "${CLONE}" && make -n "${WARGS[@]}" dlls/win32u/win32u.so) \
    | python3 -I -c '
import sys
srcdir, newdir, cflags, libs = sys.argv[1:5]
names = sys.argv[5:]
cmds, cur = [], ""
for line in sys.stdin:
    line = line.rstrip("\n")
    cur += line[:-1] if line.endswith("\\") else line
    if not line.endswith("\\"):
        cmds.append(cur); cur = ""
print("set -e")
for n in names:
    cc = [c for c in cmds if " -o dlls/win32u/%s.o " % n[:-2] in c]
    assert len(cc) == 1, (n, len(cc))
    print(cc[0].replace(srcdir + "/" + n, newdir + "/" + n) + " -DHAVE_FREETYPE_STATIC=1 -DHAVE_FT2BUILD_H=1 " + cflags)
ld = [c for c in cmds if " -o dlls/win32u/win32u.so " in c]
assert len(ld) == 1, len(ld)
print(ld[0].replace("\\/", "/") + " " + libs)
' "${HOSTSRC}/dlls/win32u" "${CLONE}/.fonts-src" "${FREETYPE_CFLAGS}" "${FREETYPE_LIBS}" "${PATCHED[@]}" \
    > "${CLONE}/.fonts-src/build.sh"
  (cd "${CLONE}" && bash .fonts-src/build.sh)
  echo "${REV}" > "${CLONE}/.fonts-rev"
fi
[[ "$(nm "${CLONE}/dlls/win32u/win32u.so" | grep -c ' t _FT_Init_FreeType')" -eq 1 ]] || { echo "error: win32u.so has no FreeType" >&2; exit 1; }

# ---- 2. fonts where a build-tree Wine looks for them ---------------------------------------
rm -rf "${CLONE}/fonts"; mkdir -p "${CLONE}/fonts"
cp "${RT}"/wine/share/wine/fonts/* "${CLONE}/fonts/"

# ---- 3. prefixes + runs ------------------------------------------------------------------------
# One fresh prefix per run: win32u records the external fonts it found in the registry
# (HKLM\...\Fonts), so a second run in the same prefix would still see the first run's fonts.
TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
[[ -d "${TEMPLATE}/drive_c" ]] || { echo "error: no prefix template at ${TEMPLATE}" >&2; exit 1; }
rm -rf "${WORK}"; mkdir -p "${WORK}/home"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
export WINEDEBUG="${WINEDEBUG:--all}"
# As on iOS: no wineboot, no menu builder; the Mac driver isn't needed for memory DCs.
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
unset DISPLAY
WINE="${CLONE}/wine"
SERVER="${CLONE}/server/wineserver"
stop_server() { "${SERVER}" -k 2>/dev/null || true; "${SERVER}" -w 2>/dev/null || true; }

run() { # name, description, extra environment...
  local name="$1" desc="$2"; shift 2
  export WINEPREFIX="${WORK}/prefix-${name}"
  cp -Rc "${TEMPLATE}" "${WINEPREFIX}"
  if ! grep -q 'Software\\\\Wine\\\\Fonts\\\\Replacements' "${WINEPREFIX}/user.reg"; then
    # Template built before fonts.reg existed: import it the way build-prefix-template.sh does.
    # WINIOS_SYSTEM_FONTS=0 keeps this helper process from registering the Mac's fonts.
    WINIOS_SYSTEM_FONTS=0 "${WINE}" reg import "${RT}/fonts.reg" > "${WORK}/reg-import-${name}.log" 2>&1 \
      || { cat "${WORK}/reg-import-${name}.log"; exit 1; }
    stop_server
    IMPORTED=1
  fi
  echo "== ${name}: ${desc}"
  env WINIOS_FONT_DIAG=1 "$@" "${WINE}" "${HERE}/build/fonttest-aarch64.exe" ${LIST} > "${WORK}/${name}.log" 2>&1 || rc=$?
  stop_server
  grep -E '^winios:|^fonttest:|FAIL' "${WORK}/${name}.log" | sort -u || true
}
rc=0; IMPORTED=0
stop_server
run system-fonts "bundled fonts + the Mac's system fonts (CTFontCollection path)"
run bundled-only "bundled fonts only, as if the iOS sandbox hid the system fonts" WINIOS_SYSTEM_FONTS=0
[[ ${IMPORTED} -eq 1 ]] && echo "note: ${TEMPLATE#${ROOT}/} has no font replacements yet; fonts.reg was imported here"
echo "logs: ${WORK}/system-fonts.log ${WORK}/bundled-only.log"
exit ${rc}
