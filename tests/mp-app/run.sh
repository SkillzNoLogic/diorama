#!/usr/bin/env bash
# MP-2 on the Mac: the app's own launcher code runs one Windows program after the other in one
# process, with several slots (docs/m5/multiprocess.md). Real parts: App/Runtime/wi_*.c, the
# staged PE DLLs of the app (build/wine-runtime), scripts/stage-slots.sh, signed code dylibs.
# Not the phone's: the unix libraries are the macOS build of the same source (tests/mp0 makes
# it), and a fake debugger stands in for the real one. The display and audio drivers are the
# phone's, built for the Mac; the desktop is only an image in memory, the sound is muted.
#
#   tests/mp-app/run.sh [SLOTS [TEST...]]     (default 3, all tests)
# Needs: tests/mp0/run.sh run once (build/mp0-wine-host, build/mp0-run), build/wine-runtime.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"; N="${1:-3}"; shift || true; ONLY=" $* "
OUT="$ROOT/build/mp-app"; B="$OUT/bundle"; BLD="$ROOT/build/mp0-wine-host"; RT="$ROOT/build/wine-runtime"
[[ -f "$BLD/dlls/ntdll/ntdll.so" && -f "$ROOT/build/mp0-run/server/wineserver_inproc.o" ]] || { echo "run tests/mp0/run.sh first" >&2; exit 2; }
[[ -d "$RT/wine/lib/wine/aarch64-windows" ]] || { echo "no build/wine-runtime (scripts/stage-all.sh)" >&2; exit 2; }
SRC="$(sed -n 's/^srcdir = //p' "$BLD/Makefile" | head -1)"
CC=(xcrun --sdk macosx clang -arch arm64)

# The Windows DLLs must be of the same source as the unix libraries (they once were not, unnoticed).
python3 - "$SRC/dlls/kernelbase/process.c" "$RT/wine/lib/wine/aarch64-windows/kernelbase.dll" <<'PY' || exit 2
import re, sys
dll = open(sys.argv[2], 'rb').read()
old = [n for n in set(re.findall(r'L"(WINIOS_\w+)"', open(sys.argv[1]).read())) if n.encode('utf-16le') not in dll]
if old: sys.exit('build/wine-runtime has an old kernelbase.dll (no %s): scripts/build-wine-ios.sh, scripts/stage-all.sh' % ', '.join(old))
PY

rm -rf "$OUT"; U="$B/wine/lib/wine/aarch64-unix"
mkdir -p "$U" "$B/Frameworks" "$B/wine/share"
cp -cR "$RT/wine/lib/wine/aarch64-windows" "$B/wine/lib/wine/"
cp -cR "$RT/wine/share/wine" "$B/wine/share/"
mkdir "$B/wine/prefix-template"; cp -cR "$RT/prefix-template/." "$B/wine/prefix-template/"   # (/.: the contents, also through a link)
cp -cR "$RT/tests" "$B/tests"
for so in "$BLD"/dlls/*/*.so; do [[ $so == */winemac.so ]] || cp "$so" "$U/"; done   # (Objective-C; not in the app)
# the audio driver of the phone, built for the Mac (as tests/audio/run.sh does: the default output
# unit instead of RemoteIO, no AVAudioSession); its output is muted (WINIOS_AUDIO_MUTE)
DRV="$SRC/dlls/winecoreaudio.drv"
"${CC[@]}" -std=gnu23 -dynamiclib -install_name @rpath/winecoreaudio.so -Wl,-headerpad_max_install_names \
  -Wl,-rpath,@loader_path/ -o "$U/winecoreaudio.so" -I"$DRV" -I"$BLD/include" -I"$ROOT/build/wine-host/include" -I"$SRC/include" \
  -D__WINESRC__ -DWINE_UNIX_LIB -D__WINIOS__ -DWINIOS_AUDIO_HOST_TEST -fvisibility=hidden \
  -fno-stack-protector -fno-strict-aliasing -O2 -g -w \
  "$DRV/ios_audio.c" "$DRV/ios_mixer.c" "$DRV/ios_output.c" "$BLD/dlls/ntdll/ntdll.so" \
  -framework Foundation -framework AudioToolbox -framework CoreFoundation
# win32u with the desktop in the program's own process, as on the phone (WINIOS_HOST_TEST), and with
# MoltenVK; the display driver of the phone. The PE side of the driver is build/wine-ios's.
MVK="$ROOT/vendor/MoltenVK/macos/libMoltenVK.dylib"
[[ -f "$MVK" ]] || scripts/bootstrap-moltenvk.sh --macos
WFLAGS=(-std=gnu23 -I"$BLD/include" -I"$SRC/include" -D__WINESRC__ -DWINE_UNIX_LIB -D__WINIOS__ -DWINIOS_HOST_TEST
        -fvisibility=hidden -fno-stack-protector -fno-strict-aliasing -O2 -g -w)
WOBJ=()
for f in winstation vulkan; do
  "${CC[@]}" "${WFLAGS[@]}" -D_WIN32U_ -DSONAME_LIBVULKAN="\"$MVK\"" -I"$BLD/dlls/win32u" -I"$SRC/dlls/win32u" -c -o "$OUT/$f.o" "$SRC/dlls/win32u/$f.c"
done
for o in $(find "$BLD/dlls/win32u" -name '*.o' -not -path '*windows/*'); do
  case "$(basename "$o")" in winstation.o|vulkan.o) ;; *) WOBJ+=("$o") ;; esac
done
"${CC[@]}" -dynamiclib -install_name @rpath/win32u.so -Wl,-rpath,@loader_path/ -Wl,-headerpad_max_install_names -o "$U/win32u.so" \
  "${WOBJ[@]}" "$OUT/winstation.o" "$OUT/vulkan.o" "$BLD/dlls/ntdll/ntdll.so" -framework CoreText -framework AppKit
"${CC[@]}" "${WFLAGS[@]}" -dynamiclib -install_name @rpath/wineuikit.so -Wl,-rpath,@loader_path/ -Wl,-headerpad_max_install_names \
  -I"$SRC/dlls/wineuikit.drv" -o "$U/wineuikit.so" "$SRC"/dlls/wineuikit.drv/{init,input,vulkan,window}.c "$U/win32u.so" "$BLD/dlls/ntdll/ntdll.so"
UIKIT_PE="$ROOT/build/wine-ios/dlls/wineuikit.drv/aarch64-windows/wineuikit.drv"
[[ "$UIKIT_PE" -nt "$SRC/dlls/wineuikit.drv/dllmain.c" ]] || { echo "build/wine-ios has an old wineuikit.drv" >&2; exit 2; }
cp "$UIKIT_PE" "$B/wine/lib/wine/aarch64-windows/"
tests/pe-multiproc/build.sh 2>/dev/null
"$ROOT/vendor/llvm-mingw/bin/aarch64-w64-mingw32-clang" -O1 -Wall -Wl,--section-alignment,0x10000 \
  -o "$OUT/reload-audio.exe" tests/mp-app/reload.c -lole32 -luuid
WINE_RUNTIME="$B" scripts/stage-signed-dll-code.sh --macos -q
for f in "$U"/winedllcode-*.so; do codesign -f -s - "$f" 2>/dev/null; done
WINE_RUNTIME="$B" scripts/stage-slots.sh "$N"
"${CC[@]}" -dynamiclib -install_name @rpath/libwineserver_inproc.dylib -o "$B/Frameworks/libwineserver_inproc.dylib" \
  -fvisibility=hidden "$ROOT/shared/slots/mp_slot_zone.c" "$ROOT/build/mp0-run/server/wineserver_inproc.o"
R="$ROOT/App/Runtime"
"${CC[@]}" -g -O1 -Wall -fobjc-arc -DWI_JIT_HOST_TEST -DLEFTOVER_SECONDS=3 -I"$R" -o "$B/mp_app" tests/mp-app/mp_app.c \
  "$R/wi_wine.c" "$R/wi_slots.c" "$R/wi_mem.c" "$R/wi_stacks.c" "$R/wi_jit.c" "$R/wi_jit_plan.c" "$R/wi_signed.c" "$R/wi_display.c" "$R/wi_input.c" "$R/wi_vulkan.m" \
  -framework Foundation -framework CoreGraphics -framework ImageIO -framework QuartzCore -framework Metal
for p in a b g; do      # g: with the display driver
  cp -cR "$B/wine/prefix-template" "$OUT/prefix-$p"
  [[ ! -L "$OUT/prefix-$p" ]] || { echo "prefix-$p is a link" >&2; exit 2; }
  mkdir -p "$OUT/prefix-$p/drive_c/mp"
  cp "$ROOT"/build/mp0-run/pe/*.exe "$B"/tests/*.exe "$OUT/reload-audio.exe" tests/pe-multiproc/build/*.exe "$OUT/prefix-$p/drive_c/mp/"
  [[ $p == g ]] || printf '\n[Software\\\\Wine\\\\Drivers] 1797752453\n"Graphics"="null"\n' >> "$OUT/prefix-$p/user.reg"
done

export WINIOS_MP_NO_WINEBOOT=1   # as on the phone, where wineboot is never run
fails=0; count=0
run() {  # name, expected exit code, arguments...
  SKIP=; [[ "$ONLY" == "  " || "$ONLY" == *" $1 "* ]] || { SKIP=1; return 0; }
  CUR=$1; local want=$2 rc=0; shift 2
  mkdir -p "$OUT/$CUR"
  MP_APP_LOGS="$OUT/$CUR" HOME="$OUT/$CUR" timeout 120 "$B/mp_app" "$@" > "$OUT/$CUR/out" 2> "$OUT/$CUR/err" || rc=$?
  echo "== $CUR"; sed 's/^/  | /' "$OUT/$CUR/out"
  check "ends with $want" "[[ $rc -eq $want ]]"
}
check() { [[ -z $SKIP ]] || return 0; count=$((count + 1)); if eval "$2"; then echo "  ok    $1"; else echo "  FAIL  $1"; fails=$((fails + 1)); fi; }
out() { cat "$OUT/$CUR/out"; }
log() { cat "$OUT/$CUR/run-$1.log"; }
A="$OUT/prefix-a" P="$OUT/prefix-b"
fds_after() { grep -ho 'mem (after the session).*' "$OUT/$CUR"/run-*.log | sed -E 's/.* ([0-9]+) fds.*/\1/' | tr '\n' ' '; }
for mode in jit nojit; do
  run "$mode" 0 $mode "$A" 'C:\mp\hello-aarch64-64k.exe' "$P" 'C:\mp\hello-aarch64-64k.exe' "$A" 'C:\mp\hello-x86_64.exe'
  check "three programs, two bottles, one app run" '[[ $(out | grep -c "can launch again") -eq 3 ]]'
  check "environment and directory restored each time" '[[ $(out | grep -c "environment restored, directory restored") -eq 3 ]]'
  for n in 1 2 3; do check "program $n printed into its own log" "log $n | grep -qi 'hello'"; done
  check "slot 0 used three times" 'out | grep -q "slot 0 use 3"'
  [[ -n $SKIP ]] || set -- $(fds_after); [[ -n $SKIP ]] || echo "  file descriptors after each session: $*"
  check "no file descriptors left by a session" "[[ ${3:-0} -le ${1:-0} ]]"
  check "server started anew for each" '[[ $(cat "$OUT/$CUR"/run-*.log | grep -c "wineserver: stopped (status 0), registry saved, library unloaded") -eq 3 ]]'
done
check "no-JIT: nothing was primed" '! cat "$OUT/nojit"/run-*.log | grep -q "make_executable_at"; out | grep -q "0 KB primed"'
run crash 0 jit "$A" 'C:\mp\crash-aarch64-64k.exe' "$A" 'C:\mp\hello-aarch64-64k.exe'
check "the crash is reported with its status" 'out | grep -q "run 1.*abnormal 0xc0000005"'
run child 0 jit "$A" 'C:\mp\mp_parent.exe' "$A" 'C:\mp\hello-aarch64-64k.exe'
check "parent and child in the first session" 'out | grep -q "run 1.*2 process(es), can launch again"'
# (the app's own kernelbase and iphlpapi: build/wine-runtime)
run env 0 jit "$A" 'C:\mp\mp_env.exe env' "$A" 'C:\mp\mp_env.exe net'
check "settings for one program reach it from another program (WINIOS_APP_ENV)" 'log 1 | grep -q "mp_env: PASS"'
check "adapters, routes, TOS and TTL of received messages" 'log 2 | grep -q "mp_env: PASS"'
export WINIOS_AUDIO_MUTE=1
run sound 0 jit "$A" 'C:\mp\wasapi-aarch64.exe' "$P" 'C:\mp\wasapi-aarch64.exe' "$A" 'C:\mp\reload-audio.exe' "$A" 'C:\mp\hello-aarch64-64k.exe'
for n in 1 2; do check "program $n really played (the output unit called the driver)" "log $n | grep -q '\[wasapi\] ok' && log $n | grep -qE 'audio: output .* [1-9][0-9]* callbacks'"; done
check "the driver goes away within a process, three times" '[[ $(log 3 | grep -c "audio: stream 1: opened") -eq 4 ]] && log 3 | grep -q "reload-audio ok 3"'
check "everything unloaded after sound" '[[ $(out | grep -c "can launch again") -eq 4 ]] && ! cat "$OUT/$CUR"/run-*.log | grep -q "still loaded"'
# MP-3: several processes at once (tests/pe-multiproc); a tap and the colours on the screen as well
passes() { log "$1" | grep -v ": [0-9]* passed" | grep -c '\[multiproc\] PASS'; }
clean() { ! log "$1" | grep -q '\[multiproc\] FAIL' && ! cat "$OUT/$CUR"/run-*.log | grep -q 'NOT CLEAN\|still loaded'; }
G="$OUT/prefix-g"
for arch in aarch64 x86_64; do
  run "multi-console-$arch" 0 jit "$A" "C:\\mp\\multiproc-$arch.exe console" "$A" 'C:\mp\hello-aarch64-64k.exe'
  check "$(passes 1 2>/dev/null) checks of the program passed, none failed" 'clean 1 && log 1 | grep -q "PASS console: "'
  export MP_APP_DISPLAY=402x800 MULTIPROC_FAST=1
  export MP_APP_SCRIPT='log:LOOK 1;pix:20,15,e02020;pix:80,50,20c020;pix:50,32,20c020;save:look-1;log:LOOK 2;save:look-2;log:LOOK 3;pix:80,50,256f95;pix:50,32,e02020;save:look-3;log:LOOK 4;pix:20,15,256f95;pix:20,90,e0a000;save:look-4;tap:50,80'
  run "multi-gui-$arch" 0 jit "$G" "C:\\mp\\multiproc-$arch.exe gui" "$A" 'C:\mp\hello-aarch64-64k.exe'
  check "$(passes 1 2>/dev/null) checks of the program passed, none failed" 'clean 1 && log 1 | grep -q "PASS gui: " && log 1 | grep -q "PASS orphan: "'
  check "the screen looked right at every step" 'log 1 | grep -q "user: ok tap" && ! log 1 | grep "user: FAIL"'
  check "input moved to another process when the first ended" 'log 1 | grep -q "slot 1 delivers the input now"'
  check "part of the parent's Vulkan surface was cut out" 'log 1 | grep -q "is partly covered"'
  check "both played at once, the session closed once" '[[ $(log 1 | grep -c "audio: session inactive") -eq 1 ]]'
  unset MP_APP_SCRIPT
  run "multi-stress-$arch" 0 jit "$G" "C:\\mp\\multiproc-$arch.exe stress" "$A" 'C:\mp\hello-aarch64-64k.exe'
  check "20 children terminated while they drew and played; nothing stuck, all slots clean" 'clean 1 && log 1 | grep -q "PASS stress: 2 passed"'
  unset MP_APP_DISPLAY MULTIPROC_FAST
done
export MP_APP_DISPLAY=402x800 MULTIPROC_FAST=1
export MP_APP_SCRIPT='log:LOOK 4;pix:20,15,256f95;pix:20,90,e0a000;tap:50,80'
run one-slot-gui 0 -wine-slots=1 jit "$G" 'C:\mp\multiproc-aarch64.exe child:orphan'
check "one slot: a window and a tap" 'log 1 | grep -q "PASS orphan: 3 passed" && ! log 1 | grep "user: FAIL"'
export MP_APP_SCRIPT='log:LOOK 1;pix:20,15,e02020;pix:80,50,20c020;log:LOOK 4;pix:20,90,e0a000;tap:50,80'
run multi-nojit 0 nojit "$G" 'C:\mp\multiproc-x86_64.exe all'
check "without a debugger (x64 interpreted): $(passes 1 2>/dev/null) checks passed, none failed" 'clean 1 && log 1 | grep -q "PASS all: " && log 1 | grep -q "PASS orphan: " && ! log 1 | grep "user: FAIL"'
unset MP_APP_DISPLAY MULTIPROC_FAST MP_APP_SCRIPT
# "Prepare N MB, then detach" (docs/m5/jit-detach.md)
X='C:\mp\hello-x86_64.exe'
export MP_APP_JIT=pool
used() { log "$1" | grep 'jit: final' | sed -E 's/.*\(peak ([0-9.]+)\).*/\1/'; }
run pool 0 jit "$A" "$X" "$P" "$X" "$A" 'C:\mp\mp_parent.exe'
check "x64 program: 128 MB, then the debugger leaves" 'log 1 | grep -q "mode: jit pool (128 MB prepared" && log 1 | grep -q "debugger has left"'
check "the next one runs from the same pool" 'log 2 | grep -q "mode: jit pool (128 MB prepared by an earlier launch, 0 MB in use"'
check "both used translated code (peak $(used 1), $(used 2) MB)" '[[ $(used 1) != 0.0 && $(used 2) != 0.0 ]]'
check "an imported ARM64 program after that is refused, with the reason" 'log 3 | grep -q "native code needs JIT"'
export MP_APP_REATTACH=2
run pool-arm64 0 jit "$A" "$X" "$A" 'C:\mp\mp_parent.exe' "$A" "$X"
check "JIT enabled again: the ARM64 program runs with the debugger attached" 'log 2 | grep -q "imported ARM64 program: the debugger stays" && log 2 | grep -q "mode: jit attached" && out | grep -q "run 2.*exit 0x7, 2 process"'
check "and an x64 one lets it go again" 'log 3 | grep -q "debugger has left"'
unset MP_APP_REATTACH
run pool-multi 0 jit "$A" 'C:\mp\multiproc-x86_64.exe console' "$A" "$X"
check "several x64 processes (peak $(used 1) MB): $(passes 1 2>/dev/null) checks passed, none failed" 'clean 1 && log 1 | grep -q "PASS console: " && log 1 | grep -q "mode: jit pool"'
check "all blocks came back" '! cat "$OUT/$CUR"/run-*.log | grep "jit: final" | grep -v "used 0.0 MB"'
run pool-short 0 -wine-jit-pool-mb=3 jit "$A" 'C:\mp\multiproc-x86_64.exe console'
check "3 MB are too little: said in the log, the rest is interpreted, $(passes 1 2>/dev/null) checks passed" 'clean 1 && log 1 | grep -q "PASS console: " && log 1 | grep -q "code cache exhausted (only 3 MB"'
export MP_APP_JIT=detach
run detach 0 jit "$A" "$X"
check "-wine-jit=detach still interprets" '[[ $(used 1) == 0.0 ]] && log 1 | grep -q "mode: jit detached"'
unset MP_APP_JIT
run leftover 0 jit "$A" 'C:\mp\multiproc-aarch64.exe leftover' "$A" 'C:\mp\hello-aarch64-64k.exe'
check "a child without a window is ended some time after the program, then another can start" 'log 1 | grep -q "ending the 1 process" && [[ $(out | grep -c "can launch again") -eq 2 ]]'
run one-slot 0 -wine-slots=1 jit "$A" 'C:\mp\hello-aarch64-64k.exe'
check "one slot: the app ends with the program, as before" 'log 1 | grep -q "ended callback" && ! out | grep -q "run 1:"'
echo; echo "mp-app (Mac only): $((count - fails)) of $count checks passed"
((fails == 0))
