#!/usr/bin/env bash
# MP-2 on the Mac: the app's own launcher code runs one Windows program after the other in one
# process, with several slots (docs/m5/multiprocess.md). Real parts: App/Runtime/wi_*.c, the
# staged PE DLLs of the app (build/wine-runtime), scripts/stage-slots.sh, signed code dylibs.
# Not the phone's: the unix libraries are the macOS build of the same source (tests/mp0 makes
# it), there is no wineuikit.so (no window), and a fake debugger stands in for the real one.
#
#   tests/mp-app/run.sh [SLOTS]     (default 3)
# Needs: tests/mp0/run.sh run once (build/mp0-wine-host, build/mp0-run), build/wine-runtime.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"; N="${1:-3}"
OUT="$ROOT/build/mp-app"; B="$OUT/bundle"; BLD="$ROOT/build/mp0-wine-host"; RT="$ROOT/build/wine-runtime"
[[ -f "$BLD/dlls/ntdll/ntdll.so" && -f "$ROOT/build/mp0-run/server/wineserver_inproc.o" ]] || { echo "run tests/mp0/run.sh first" >&2; exit 2; }
[[ -d "$RT/wine/lib/wine/aarch64-windows" ]] || { echo "no build/wine-runtime (scripts/stage-all.sh)" >&2; exit 2; }
SRC="$(sed -n 's/^srcdir = //p' "$BLD/Makefile" | head -1)"
CC=(xcrun --sdk macosx clang -arch arm64)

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
"$ROOT/vendor/llvm-mingw/bin/aarch64-w64-mingw32-clang" -O1 -Wall -Wl,--section-alignment,0x10000 \
  -o "$OUT/reload-audio.exe" tests/mp-app/reload.c -lole32 -luuid
WINE_RUNTIME="$B" scripts/stage-signed-dll-code.sh --macos -q
for f in "$U"/winedllcode-*.so; do codesign -f -s - "$f" 2>/dev/null; done
WINE_RUNTIME="$B" scripts/stage-slots.sh "$N"
"${CC[@]}" -dynamiclib -install_name @rpath/libwineserver_inproc.dylib -o "$B/Frameworks/libwineserver_inproc.dylib" \
  -fvisibility=hidden "$ROOT/shared/slots/mp_slot_zone.c" "$ROOT/build/mp0-run/server/wineserver_inproc.o"
R="$ROOT/App/Runtime"
"${CC[@]}" -g -O1 -Wall -fobjc-arc -DWI_JIT_HOST_TEST -I"$R" -o "$B/mp_app" tests/mp-app/mp_app.c \
  "$R/wi_wine.c" "$R/wi_slots.c" "$R/wi_jit.c" "$R/wi_signed.c" "$R/wi_display.c" "$R/wi_input.c" "$R/wi_vulkan.m" \
  -framework Foundation -framework CoreGraphics -framework ImageIO -framework QuartzCore -framework Metal
for p in a b; do
  cp -cR "$B/wine/prefix-template" "$OUT/prefix-$p"
  [[ ! -L "$OUT/prefix-$p" ]] || { echo "prefix-$p is a link" >&2; exit 2; }
  mkdir -p "$OUT/prefix-$p/drive_c/mp"
  cp "$ROOT"/build/mp0-run/pe/*.exe "$B"/tests/*.exe "$OUT/reload-audio.exe" "$OUT/prefix-$p/drive_c/mp/"
  printf '\n[Software\\\\Wine\\\\Drivers] 1797752453\n"Graphics"="null"\n' >> "$OUT/prefix-$p/user.reg"
done

export WINIOS_MP_NO_WINEBOOT=1   # as on the phone, where wineboot is never run
fails=0; count=0
run() {  # name, expected exit code, arguments...
  CUR=$1; local want=$2 rc=0; shift 2
  mkdir -p "$OUT/$CUR"
  MP_APP_LOGS="$OUT/$CUR" HOME="$OUT/$CUR" timeout 120 "$B/mp_app" "$@" > "$OUT/$CUR/out" 2> "$OUT/$CUR/err" || rc=$?
  echo "== $CUR"; sed 's/^/  | /' "$OUT/$CUR/out"
  check "ends with $want" "[[ $rc -eq $want ]]"
}
check() { count=$((count + 1)); if eval "$2"; then echo "  ok    $1"; else echo "  FAIL  $1"; fails=$((fails + 1)); fi; }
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
  set -- $(fds_after); echo "  file descriptors after each session: $*"
  check "no file descriptors left by a session" "[[ $3 -le $1 ]]"
  check "server started anew for each" '[[ $(cat "$OUT/$CUR"/run-*.log | grep -c "wineserver: stopped (status 0), registry saved, library unloaded") -eq 3 ]]'
done
check "no-JIT: nothing was primed" '! cat "$OUT/nojit"/run-*.log | grep -q "make_executable_at"; out | grep -q "0 KB primed"'
run crash 0 jit "$A" 'C:\mp\crash-aarch64-64k.exe' "$A" 'C:\mp\hello-aarch64-64k.exe'
check "the crash is reported with its status" 'out | grep -q "run 1.*abnormal 0xc0000005"'
run child 0 jit "$A" 'C:\mp\mp_parent.exe' "$A" 'C:\mp\hello-aarch64-64k.exe'
check "parent and child in the first session" 'out | grep -q "run 1.*2 process(es), can launch again"'
export WINIOS_AUDIO_MUTE=1
run sound 0 jit "$A" 'C:\mp\wasapi-aarch64.exe' "$P" 'C:\mp\wasapi-aarch64.exe' "$A" 'C:\mp\reload-audio.exe' "$A" 'C:\mp\hello-aarch64-64k.exe'
for n in 1 2; do check "program $n really played (the output unit called the driver)" "log $n | grep -q '\[wasapi\] ok' && log $n | grep -qE 'audio: output .* [1-9][0-9]* callbacks'"; done
check "the driver goes away within a process, three times" '[[ $(log 3 | grep -c "audio: stream 1: opened") -eq 4 ]] && log 3 | grep -q "reload-audio ok 3"'
check "everything unloaded after sound" '[[ $(out | grep -c "can launch again") -eq 4 ]] && ! cat "$OUT/$CUR"/run-*.log | grep -q "still loaded"'
run one-slot 0 -wine-slots=1 jit "$A" 'C:\mp\hello-aarch64-64k.exe'
check "one slot: the app ends with the program, as before" 'log 1 | grep -q "ended callback" && ! out | grep -q "run 1:"'
echo; echo "mp-app (Mac only): $((count - fails)) of $count checks passed"
((fails == 0))
