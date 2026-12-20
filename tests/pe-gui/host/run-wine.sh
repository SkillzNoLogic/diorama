#!/usr/bin/env bash
# End-to-end check of the display driver on the Mac: the real win32u, user32, wineserver and
# a real Windows program, with the driver drawing into the app's wi_display.c instead of a
# phone screen. Docs: docs/m3/display-driver.md
#
#   tests/pe-gui/host/run-wine.sh [--rebuild] [--trace] [wingui|msgbox|all]
#
# build/wine-host and build/wine-host-fonts (tests/fonts/run-host.sh) are not touched. This
# works on an APFS clone, build/wine-host-display:
#   1. win32u.so is relinked with dlls/win32u/winstation.c from vendor/wine (the checked-out
#      winios/m3-display): the host build is compiled with -D__WINIOS__, so
#      get_desktop_window() starts the in-process desktop instead of explorer.exe.
#   2. wineuikit.drv (PE, aarch64) and wineuikit.so (macOS) are built from vendor/wine with
#      the host tree's headers and import libraries. The iOS build's PE can't be used: it
#      finds the TEB through the TSD slot, the host Wine keeps it in x18.
#   3. shim.c + App/Runtime/wi_display.c are inserted into the wine process as the "app".
# Then the test programs run in a fresh copy of build/prefix-template, with scripted clicks.
# Output: build/display-test/*.log, PNG snapshots in docs/m3/host-wine-*.png.
#
# Differences from the phone: separate wineserver process, ARM64 program (no box64ec), no
# JIT priming, macOS instead of iOS. Same: driver sources, win32u patch, app display host.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../../.." && pwd)"
BASE="${ROOT}/build/wine-host-fonts"
CLONE="${ROOT}/build/wine-host-display"
HOSTSRC="${ROOT}/vendor/wine-host-wt"
TOOLS="${ROOT}/vendor/wine-build-tools"
MINGW="${ROOT}/vendor/llvm-mingw/bin"
SRC="${ROOT}/vendor/wine"
DRV_FILES=(dllmain.c init.c window.c uikitdrv.h unixlib.h)
WORK="${ROOT}/build/display-test"
PNG="${PNG_DIR:-${ROOT}/docs/m3}"
REBUILD=0; TRACE=0; WHAT=all
for a in "$@"; do
  case "$a" in
    --rebuild) REBUILD=1 ;;
    --trace) TRACE=1 ;;
    wingui|msgbox|all) WHAT="$a" ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done
[[ -x "${BASE}/wine" ]] || { echo "error: no ${BASE#${ROOT}/}; run tests/fonts/run-host.sh first" >&2; exit 1; }
[[ -f "${HERE}/../build/wingui-aarch64.exe" && "${HERE}/../build/wingui-aarch64.exe" -nt "${HERE}/../wingui.c" ]] || "${HERE}/../build.sh" >/dev/null
export PATH="${MINGW}:${PATH}"

# ---- 1-3. clone, win32u.so, driver, shim ---------------------------------------------------
REV="$(cat "${BASE}/.fonts-rev") $(cat "${SRC}/dlls/win32u/winstation.c" "${SRC}/include/wine/winios_display.h" \
  "${DRV_FILES[@]/#/${SRC}/dlls/wineuikit.drv/}" "${HERE}/shim.c" "${ROOT}"/App/Runtime/wi_display.[ch] | shasum | cut -c1-16)"
if [[ ${REBUILD} -eq 1 || "$(cat "${CLONE}/.display-rev" 2>/dev/null)" != "${REV}" ]]; then
  rm -rf "${CLONE}"
  cp -Rc "${BASE}" "${CLONE}"
  S="${CLONE}/.display-src"; D="${CLONE}/dlls/wineuikit.drv"
  mkdir -p "${S}/wine" "${D}/aarch64-windows"
  cp "${SRC}/dlls/win32u/winstation.c" "${S}/winstation.c"
  cp "${SRC}/include/wine/winios_display.h" "${S}/wine/winios_display.h"
  for f in "${DRV_FILES[@]}"; do cp "${SRC}/dlls/wineuikit.drv/$f" "${S}/$f"; done

  # win32u.so: the host build's own compile command for winstation.c, then the link line
  # of the fonts clone (which has the FreeType libraries on it).
  (cd "${CLONE}" && make -n -W "${HOSTSRC}/dlls/win32u/winstation.c" dlls/win32u/winstation.o) \
    | python3 -I -c '
import sys
src, new = sys.argv[1:3]
cmd = " ".join(l.rstrip("\n").rstrip("\\") for l in sys.stdin)
assert " -o dlls/win32u/winstation.o " in cmd and src in cmd, cmd
print(cmd.replace(src, new))' "${HOSTSRC}/dlls/win32u/winstation.c" "${S}/winstation.c" > "${S}/build-win32u.sh"
  tail -1 "${CLONE}/.fonts-src/build.sh" >> "${S}/build-win32u.sh"
  (cd "${CLONE}" && bash -e "${S}/build-win32u.sh")

  # wineuikit.so for macOS, against the clone's ntdll.so and win32u.so
  UNIX_FLAGS=(-std=gnu23 -I"${S}" -I"${CLONE}/include" -I"${HOSTSRC}/include" -D__WINESRC__ -DWINE_UNIX_LIB
              -D__WINIOS__ -Wall -fvisibility=hidden -fno-strict-aliasing -fPIC -O2 -g)
  for f in init window; do xcrun clang "${UNIX_FLAGS[@]}" -c -o "${D}/$f.o" "${S}/$f.c"; done
  xcrun clang -dynamiclib -install_name @rpath/wineuikit.so -Wl,-rpath,@loader_path/ \
    -Wl,-rpath,"${CLONE}/dlls/ntdll" -Wl,-rpath,"${CLONE}/dlls/win32u" \
    -o "${D}/wineuikit.so" "${D}/init.o" "${D}/window.o" "${CLONE}/dlls/ntdll/ntdll.so" "${CLONE}/dlls/win32u/win32u.so"

  # wineuikit.drv, aarch64 only
  aarch64-w64-mingw32-clang -c -o "${D}/aarch64-windows/dllmain.o" "${S}/dllmain.c" -I"${S}" -I"${CLONE}/include" \
    -I"${HOSTSRC}/include" -I"${HOSTSRC}/include/msvcrt" -D_UCRT -D__WINESRC__ -D__WINE_PE_BUILD -D__WINIOS__ -Wall \
    -fuse-ld=lld --no-default-config -fno-strict-aliasing -ffunction-sections -g -O2
  L="${CLONE}"
  "${TOOLS}/tools/winegcc/winegcc" -o "${D}/aarch64-windows/wineuikit.drv" --wine-objdir "${CLONE}" \
    --winebuild "${TOOLS}/tools/winebuild/winebuild" -b aarch64-w64-mingw32 -Wl,--wine-builtin -shared \
    "${D}/aarch64-windows/dllmain.o" "${L}/dlls/user32/aarch64-windows/libuser32.a" \
    "${L}/dlls/advapi32/aarch64-windows/libadvapi32.a" "${L}/libs/winecrt0/aarch64-windows/libwinecrt0.a" \
    "${L}/libs/compiler-rt/aarch64-windows/libcompiler-rt.a" "${L}/dlls/ucrtbase/aarch64-windows/libucrtbase.a" \
    "${L}/dlls/kernel32/aarch64-windows/libkernel32.a" "${L}/dlls/ntdll/aarch64-windows/libntdll.a" \
    --no-default-config -Wl,--build-id

  # the "app"
  xcrun clang -dynamiclib -g -O1 -Wall -I"${ROOT}/App/Runtime" -o "${CLONE}/display-shim.dylib" \
    "${HERE}/shim.c" "${ROOT}/App/Runtime/wi_display.c" \
    -framework CoreGraphics -framework CoreFoundation -framework ImageIO
  echo "${REV}" > "${CLONE}/.display-rev"
fi

# ---- runs ------------------------------------------------------------------------------------
TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
[[ -d "${TEMPLATE}/drive_c" ]] || { echo "error: no prefix template at ${TEMPLATE}" >&2; exit 1; }
rm -rf "${WORK}"; mkdir -p "${WORK}/home" "${PNG}"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
if [[ ${TRACE} -eq 1 ]]; then export WINEDEBUG="${WINEDEBUG:-+uikit,err+all,fixme-all}"; else export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"; fi
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINIOS_SYSTEM_FONTS="${WINIOS_SYSTEM_FONTS:-0}"     # bundled fonts only: what the phone surely has
unset DISPLAY
WINE="${CLONE}/wine"
SERVER="${CLONE}/server/wineserver"
stop_server() { "${SERVER}" -k 2>/dev/null || true; "${SERVER}" -w 2>/dev/null || true; }

rc=0; BAD_METRICS=0
run() { # name, exe, actions, expected log lines...
  local name="$1" exe="$2" actions="$3"; shift 3
  export WINEPREFIX="${WORK}/prefix-${name}"
  cp -Rc "${TEMPLATE}" "${WINEPREFIX}"
  # as the app does (wi_wine_prepare_prefix): the driver isn't in the template
  cp "${CLONE}/dlls/wineuikit.drv/aarch64-windows/wineuikit.drv" "${WINEPREFIX}/drive_c/windows/system32/"
  # A template made by a host Wine without fonts has caption and menu heights of 147 px
  # baked in (win32u derives them from font metrics it could not get). Drop them in this
  # copy so that win32u computes them again; the template itself is not this test's to fix.
  if grep -qE '^"(Sm)?CaptionHeight"="1[0-9][0-9]"' "${WINEPREFIX}/user.reg"; then
    sed -i '' -E '/^"(CaptionHeight|SmCaptionHeight|MenuHeight)"="1[0-9][0-9]"$/d' "${WINEPREFIX}/user.reg"
    BAD_METRICS=1
  fi
  echo "== ${name}: ${exe}"
  local status=0
  # DYLD_INSERT_LIBRARIES is set by perl itself: macOS strips it from the environment of
  # protected binaries such as /usr/bin/env and /usr/bin/perl.
  WINIOS_DISPLAY_TEST_DRIVER_DIR="${CLONE}/dlls/wineuikit.drv" WINIOS_DISPLAY_TEST_OUT="${PNG}" \
  WINIOS_DISPLAY_TEST_ACTIONS="${actions}" \
      perl -e 'alarm 60; $ENV{DYLD_INSERT_LIBRARIES} = shift; exec @ARGV' "${CLONE}/display-shim.dylib" \
      "${WINE}" "${HERE}/../build/${exe}" > "${WORK}/${name}.log" 2>&1 || status=$?
  stop_server
  grep -E '^\[host\]|^\[wingui\]|err:|hello' "${WORK}/${name}.log" | grep -v "tick\|move " | head -60 || true
  echo "exit status ${status}"
  [[ ${status} -eq 0 ]] || { echo "FAIL ${name}: exit status ${status}"; rc=1; }
  local want
  for want in "$@"; do
    grep -qF -- "${want}" "${WORK}/${name}.log" || { echo "FAIL ${name}: no '${want}' in the log"; rc=1; }
  done
}
stop_server
if [[ ${WHAT} != msgbox ]]; then
  # wingui: client area origin is printed by the program; these coordinates assume 23,62
  # (window at 20,40 + 3 px frame + 19 px caption) and are checked against the log below.
  run wingui wingui-aarch64.exe \
    "shot:host-wine-wingui-1@1.0;tap:173,182@1.2;rtap:273,182@1.6;drag:63,202,203,232@2.0;wheel:173,182,-120@2.6;key:1e@2.8;shot:host-wine-wingui-2@3.2;tap:83,303@3.5" \
    "[wingui] created" "[wingui] paint 1" "[wingui] L down 150 120" "[wingui] L up 150 120" "[wingui] R down 250 120" \
    "[wingui] move " "[wingui] wheel -120" "[wingui] key down vk 41 scan 1e" "[wingui] char 61" \
    "[wingui] button clicked" "[wingui] bye"
fi
if [[ ${WHAT} != wingui ]]; then
  # MessageBox: Enter presses the default button; then the same with a tap on OK. The box
  # is centred, so the button position depends only on the desktop size and the fonts
  # (bundled fonts, WINIOS_SYSTEM_FONTS=0): OK is at 177,406-231,431.
  run msgbox-key msgbox-aarch64.exe "shot:host-wine-msgbox@1.5;key:1c@2.0"
  run msgbox-tap msgbox-aarch64.exe "tap:204,419@1.5"
fi
[[ ${BAD_METRICS} -eq 1 ]] && echo "note: ${TEMPLATE#${ROOT}/} has 147 px caption/menu heights in WindowMetrics; removed in the test prefixes"
echo "logs: ${WORK}/*.log"
[[ ${rc} -eq 0 ]] && echo "ok" || echo "FAILED"
exit ${rc}
