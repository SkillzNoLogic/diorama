#!/usr/bin/env bash
# The Wine side of the input system on the Mac (docs/m4/input.md): the real win32u, user32,
# wineserver and xinput, the input branch's wineuikit driver and XInput backend, the app's
# App/Runtime/wi_input.c + wi_display.c as the "app", and tests/pe-input/inputcheck as the
# Windows program. Same approach as tests/pe-gui/host/run-wine.sh (read that header), on an
# APFS clone of build/wine-host-fonts: build/wine-host-input (blocks shared, a few MB of its own).
#
#   tests/pe-input/host/run-wine.sh [--rebuild] [--trace]
#
# What it checks (the expected lines are the list at the end):
#   keys W + D held together and released (scan codes, extended Right Ctrl), absolute pointer,
#   relative motion as WM_INPUT deltas, X1 / middle buttons, both wheels, ClipCursor + hidden
#   cursor reaching the app's cursor state, an XInput controller appearing, its buttons /
#   axes, XInputSetState reaching the app's rumble serial, the controller disappearing.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../../.." && pwd)"
BASE="${ROOT}/build/wine-host-fonts"
CLONE="${ROOT}/build/wine-host-input"
HOSTSRC="${ROOT}/vendor/wine-host-wt"
TOOLS="${ROOT}/vendor/wine-build-tools"
MINGW="${ROOT}/vendor/llvm-mingw/bin"
SRC="${WINE_INPUT_SRC:-${ROOT}/vendor/wine-input}"
DRV_FILES=(dllmain.c init.c window.c input.c uikitdrv.h unixlib.h)
WORK="${ROOT}/build/input-host-test"
REBUILD=0; TRACE=0
for a in "$@"; do
  case "$a" in
    --rebuild) REBUILD=1 ;;
    --trace) TRACE=1 ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done
[[ -x "${BASE}/wine" ]] || { echo "error: no ${BASE#${ROOT}/}; run tests/fonts/run-host.sh first" >&2; exit 1; }
[[ -f "${ROOT}/tests/pe-input/build/inputcheck-aarch64.exe" && "${ROOT}/tests/pe-input/build/inputcheck-aarch64.exe" -nt "${ROOT}/tests/pe-input/inputcheck.c" ]] \
  || "${ROOT}/tests/pe-input/build.sh" >/dev/null
export PATH="${MINGW}:${PATH}"

REV="$(cat "${BASE}/.fonts-rev") $(cat "${SRC}/dlls/win32u/winstation.c" "${SRC}/include/wine/winios_display.h" "${SRC}/include/wine/winios_input.h" \
  "${DRV_FILES[@]/#/${SRC}/dlls/wineuikit.drv/}" "${SRC}/dlls/xinput1_3/main.c" "${SRC}/dlls/xinput1_3/winios_pads.h" \
  "${HERE}/shim.c" "${ROOT}"/App/Runtime/wi_input.[ch] | shasum | cut -c1-16)"
if [[ ${REBUILD} -eq 1 || "$(cat "${CLONE}/.input-rev" 2>/dev/null)" != "${REV}" ]]; then
  rm -rf "${CLONE}"
  cp -Rc "${BASE}" "${CLONE}"
  S="${CLONE}/.input-src"; D="${CLONE}/dlls/wineuikit.drv"; X="${CLONE}/dlls/xinput1_4"
  mkdir -p "${S}/wine" "${S}/app" "${D}/aarch64-windows"
  cp "${SRC}/dlls/win32u/winstation.c" "${S}/winstation.c"
  cp "${SRC}/include/wine/winios_display.h" "${SRC}/include/wine/winios_input.h" "${S}/wine/"
  for f in "${DRV_FILES[@]}"; do cp "${SRC}/dlls/wineuikit.drv/$f" "${S}/$f"; done
  cp "${SRC}/dlls/xinput1_3/main.c" "${SRC}/dlls/xinput1_3/winios_pads.h" "${SRC}/dlls/xinput1_4/xinput1_4.spec" "${S}/"
  # the app side as committed (wi_display.c of the main tree may carry another workstream's
  # unfinished host-table fields that this branch's winios_display.h doesn't have)
  for f in wi_display.c wi_display.h; do git -C "${ROOT}" show "HEAD:App/Runtime/$f" > "${S}/app/$f"; done
  cp "${SRC}/include/wine/winios_display.h" "${SRC}/include/wine/winios_input.h" "${ROOT}/App/Runtime/wi_input.c" \
     "${ROOT}/App/Runtime/wi_input.h" "${ROOT}/App/Runtime/wi_wine.h" "${S}/app/"

  # win32u.so with the WiniOS desktop (as tests/pe-gui/host/run-wine.sh)
  (cd "${CLONE}" && make -n -W "${HOSTSRC}/dlls/win32u/winstation.c" dlls/win32u/winstation.o) \
    | python3 -I -c '
import sys
src, new = sys.argv[1:3]
cmd = " ".join(l.rstrip("\n").rstrip("\\") for l in sys.stdin)
assert " -o dlls/win32u/winstation.o " in cmd and src in cmd, cmd
print(cmd.replace(src, new))' "${HOSTSRC}/dlls/win32u/winstation.c" "${S}/winstation.c" > "${S}/build-win32u.sh"
  tail -1 "${CLONE}/.fonts-src/build.sh" >> "${S}/build-win32u.sh"
  (cd "${CLONE}" && bash -e "${S}/build-win32u.sh")

  # wineuikit.so for macOS (with input.c)
  UNIX_FLAGS=(-std=gnu23 -I"${S}" -I"${CLONE}/include" -I"${HOSTSRC}/include" -D__WINESRC__ -DWINE_UNIX_LIB
              -D__WINIOS__ -Wall -fvisibility=hidden -fno-strict-aliasing -fPIC -O2 -g)
  for f in init window input; do xcrun clang "${UNIX_FLAGS[@]}" -c -o "${D}/$f.o" "${S}/$f.c"; done
  xcrun clang -dynamiclib -install_name @rpath/wineuikit.so -Wl,-rpath,@loader_path/ \
    -Wl,-rpath,"${CLONE}/dlls/ntdll" -Wl,-rpath,"${CLONE}/dlls/win32u" \
    -o "${D}/wineuikit.so" "${D}/init.o" "${D}/window.o" "${D}/input.o" "${CLONE}/dlls/ntdll/ntdll.so" "${CLONE}/dlls/win32u/win32u.so"

  PE_FLAGS=(-I"${S}" -I"${CLONE}/include" -I"${HOSTSRC}/include" -I"${HOSTSRC}/include/msvcrt" -D_UCRT -D__WINESRC__
            -D__WINE_PE_BUILD -D__WINIOS__ -Wall -fuse-ld=lld --no-default-config -fno-strict-aliasing -ffunction-sections -g -O2)
  L="${CLONE}"
  CRT=("${L}/libs/winecrt0/aarch64-windows/libwinecrt0.a" "${L}/libs/compiler-rt/aarch64-windows/libcompiler-rt.a"
       "${L}/dlls/ucrtbase/aarch64-windows/libucrtbase.a" "${L}/dlls/kernel32/aarch64-windows/libkernel32.a"
       "${L}/dlls/ntdll/aarch64-windows/libntdll.a")
  WINEGCC=("${TOOLS}/tools/winegcc/winegcc" --wine-objdir "${CLONE}" --winebuild "${TOOLS}/tools/winebuild/winebuild"
           -b aarch64-w64-mingw32 -Wl,--wine-builtin -shared)
  # wineuikit.drv, aarch64 only
  aarch64-w64-mingw32-clang -c -o "${D}/aarch64-windows/dllmain.o" "${S}/dllmain.c" "${PE_FLAGS[@]}"
  "${WINEGCC[@]}" -o "${D}/aarch64-windows/wineuikit.drv" "${D}/aarch64-windows/dllmain.o" \
    "${L}/dlls/user32/aarch64-windows/libuser32.a" "${L}/dlls/advapi32/aarch64-windows/libadvapi32.a" "${CRT[@]}" \
    --no-default-config -Wl,--build-id
  # xinput1_4.dll with the iOS backend, replacing the clone's own (aarch64 only)
  aarch64-w64-mingw32-clang -c -o "${X}/aarch64-windows/main-winios.o" "${S}/main.c" "${PE_FLAGS[@]}"
  "${WINEGCC[@]}" -o "${X}/aarch64-windows/xinput1_4.dll" "${S}/xinput1_4.spec" "${X}/aarch64-windows/main-winios.o" \
    "${L}/dlls/hid/aarch64-windows/libhid.a" "${L}/dlls/setupapi/aarch64-windows/libsetupapi.a" \
    "${L}/dlls/advapi32/aarch64-windows/libadvapi32.a" "${L}/dlls/user32/aarch64-windows/libuser32.a" "${CRT[@]}" \
    --no-default-config -Wl,--build-id

  # the "app"
  xcrun clang -dynamiclib -g -O1 -Wall -I"${S}/app" -o "${CLONE}/input-shim.dylib" \
    "${HERE}/shim.c" "${S}/app/wi_display.c" "${S}/app/wi_input.c" \
    -framework CoreGraphics -framework CoreFoundation -framework ImageIO
  echo "${REV}" > "${CLONE}/.input-rev"
fi

TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
[[ -d "${TEMPLATE}/drive_c" ]] || { echo "error: no prefix template at ${TEMPLATE}" >&2; exit 1; }
rm -rf "${WORK}"; mkdir -p "${WORK}/home"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
if [[ ${TRACE} -eq 1 ]]; then export WINEDEBUG="${WINEDEBUG:-+uikit,+xinput,err+all,fixme-all}"; else export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"; fi
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINIOS_SYSTEM_FONTS=0
unset DISPLAY
WINE="${CLONE}/wine"
SERVER="${CLONE}/server/wineserver"
stop_server() { "${SERVER}" -k 2>/dev/null || true; "${SERVER}" -w 2>/dev/null || true; }
export WINEPREFIX="${WORK}/prefix"
cp -Rc "${TEMPLATE}" "${WINEPREFIX}"
cp "${CLONE}/dlls/wineuikit.drv/aarch64-windows/wineuikit.drv" "${WINEPREFIX}/drive_c/windows/system32/"

# The window is at the work area's top left, client area from about 3,29 (frame + caption).
ACTIONS="key:11:down@1.5;key:20:down@1.7;key:11:up@1.9;key:20:up@2.1;key:1d+:down@2.2;key:1d+:up@2.3;"
ACTIONS+="abs:200,200@2.4;rel:40,-10@2.6;rel:-15,25@2.7;btn:x1:down@2.8;btn:x1:up@2.85;btn:middle:down@2.9;btn:middle:up@2.95;"
ACTIONS+="wheel:-120@3.0;hwheel:120@3.1;cursor@3.2;pad:1:on@3.3;pad:1:buttons:1000@3.5;rumble:1@3.7;"
ACTIONS+="pad:1:axes:-32768,0,0,32767,0,255@3.8;pad:1:buttons:0@3.9;rumble:1@4.1;pad:1:off@4.3;cursor@5.0"
stop_server
echo "== inputcheck (aarch64) under the host Wine with the input branch's driver and xinput"
status=0
INPUTCHECK_SECONDS=6 INPUTCHECK_CAPTURE=1 WINIOS_DISPLAY_TEST_DRIVER_DIR="${CLONE}/dlls/wineuikit.drv" \
WINIOS_INPUT_TEST_ACTIONS="${ACTIONS}" \
    perl -e 'alarm 60; $ENV{DYLD_INSERT_LIBRARIES} = shift; exec @ARGV' "${CLONE}/input-shim.dylib" \
    "${WINE}" "${ROOT}/tests/pe-input/build/inputcheck-aarch64.exe" > "${WORK}/inputcheck.log" 2>&1 || status=$?
stop_server
grep -E '^\[host\]|^\[inputcheck\]|err:' "${WORK}/inputcheck.log" | grep -v "\] +[0-9]* move " | head -120 || true
echo "exit status ${status}"
rc=0
[[ ${status} -eq 0 ]] || { echo "FAIL: exit status ${status}"; rc=1; }
for want in "driver input entry points: yes" "raw input mouse: registered" "xinput loaded" \
    "key down vk 57 scan 11 ext 0" "key down vk 44 scan 20 ext 0" "key up vk 57 scan 11" "key up vk 44 scan 20" \
    "key down vk 11 scan 1d ext 1" \
    "raw mouse dx 40 dy -10" "raw mouse dx -15 dy 25" "X1 down" "X1 up" "M down" "wheel -120" "hwheel 120" \
    "cursor: known 1 visible 0 clipped 1" \
    "pad1 connected" "pad1 buttons 1000" "pad1 rumble 40000/20000 -> 0" "rumble pad1: serial 1 left 40000 right 20000" \
    "pad1 buttons 0000 lt 0 rt 255 lx -32768 ly 0 rx 0 ry 32767" "rumble pad1: serial 2 left 0 right 0" "pad1 disconnected" \
    "[inputcheck]" "bye"; do
  grep -qF -- "${want}" "${WORK}/inputcheck.log" || { echo "FAIL: no '${want}' in the log"; rc=1; }
done
echo "log: ${WORK}/inputcheck.log"
[[ ${rc} -eq 0 ]] && echo "ok" || echo "FAILED"
exit ${rc}
