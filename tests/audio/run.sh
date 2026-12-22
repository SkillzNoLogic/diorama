#!/bin/bash
# Host tests of the WiniOS audio driver (docs/m4/audio.md).
#
#   tests/audio/run.sh            mixer tests (conversion, downmix, volume, resampler, meter) and
#                                 unloading the output code after it has played (almost silent)
#   tests/audio/run.sh --wine     also: build the driver for macOS against the host Wine
#                                 (build/wine-host, read only) and run the aarch64 test programs
#                                 of tests/pe-audio through the real mmdevapi / winmm / dsound /
#                                 xaudio2 (and OpenAL Soft when scripts/build-openal-soft.sh
#                                 built it) with the driver's output muted after measuring
#                                 (WINIOS_AUDIO_MUTE=1; --audible to hear it)
#
# The macOS build differs from the iOS one only in ios_output.c: the default output unit instead
# of RemoteIO, no AVAudioSession. Output: build/audio-test/.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="${WINE_AUDIO_SRC:-$ROOT/vendor/wine-audio}"
DRV="$SRC/dlls/winecoreaudio.drv"
OUT="$ROOT/build/audio-test"
HOST="$ROOT/build/wine-host"
WINE_RUN=0; MUTE=1
for a in "$@"; do
  case "$a" in
    --wine) WINE_RUN=1 ;;
    --audible) MUTE=0 ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done
mkdir -p "$OUT"

echo "== mixer"
clang -O2 -Wall -Wextra -Wno-unused-parameter -I"$DRV" -o "$OUT/mixer_test" "$ROOT/tests/audio/mixer_test.c" "$DRV/ios_mixer.c" -lm
"$OUT/mixer_test"

# dyld must be able to unload the output code after it has played (several Windows programs in one
# app run). Twice: the Mac's build, and the iPhone's code path (AVAudioSession, RemoteIO,
# notification observers) as Mac Catalyst.
echo "== play, tear down, unload"
SDK="$(xcrun --sdk macosx --show-sdk-path)"
for v in macos catalyst; do
  if [ $v = catalyst ]; then
    T=(-target arm64-apple-ios17.0-macabi -isysroot "$SDK" -iframework "$SDK/System/iOSSupport/System/Library/Frameworks"); X=(-framework AVFAudio)
  else T=(-target arm64-apple-macos14 -isysroot "$SDK"); X=(-framework AudioToolbox); fi
  xcrun clang "${T[@]}" -O2 -Wall -Wno-deprecated-declarations -D__WINIOS__ -DWINIOS_AUDIO_HOST_TEST -DUNLOAD_LIB -fvisibility=hidden \
    -include objc/objc.h -I"$DRV" -dynamiclib -install_name "$OUT/unload-$v.dylib" -o "$OUT/unload-$v.dylib" \
    "$ROOT/tests/audio/unload_test.c" "$DRV/ios_output.c" \
    -framework Foundation -framework AudioToolbox -framework CoreFoundation "${X[@]}" -lobjc
  xcrun clang "${T[@]}" -O2 -Wall -o "$OUT/unload_test-$v" "$ROOT/tests/audio/unload_test.c"
  "$OUT/unload_test-$v" "$OUT/unload-$v.dylib"
done

[ $WINE_RUN = 1 ] || exit 0

echo "== driver for macOS (host Wine: ${HOST#$ROOT/})"
[ -x "$HOST/wine" ] || { echo "no host Wine in $HOST (scripts/build-prefix-template.sh)" >&2; exit 1; }
LIB="$OUT/dlls"
mkdir -p "$LIB" "$OUT/obj"
FLAGS=(-I"$DRV" -I"$HOST/include" -I"$SRC/include" -D__WINESRC__ -DWINE_UNIX_LIB -D__WINIOS__
       -DWINIOS_AUDIO_HOST_TEST -Wall -fvisibility=hidden -fno-stack-protector -fno-strict-aliasing
       -Wno-deprecated-declarations -fPIC -O2 -g)
for f in ios_audio.c ios_mixer.c coreaudio.c coremidi.c; do
  clang -std=gnu23 -c -o "$OUT/obj/${f%.*}.o" "$DRV/$f" "${FLAGS[@]}"
done
clang -c -o "$OUT/obj/ios_output.o" "$DRV/ios_output.c" "${FLAGS[@]}"
clang -o "$LIB/winecoreaudio.so" -dynamiclib -install_name @rpath/winecoreaudio.so \
  "$OUT"/obj/*.o "$HOST/dlls/ntdll/ntdll.so" \
  -framework Foundation -framework AudioToolbox -framework AudioUnit -framework CoreAudio -framework CoreFoundation
nm -gU "$LIB/winecoreaudio.so" | grep -q __wine_unix_call_funcs || { echo "no __wine_unix_call_funcs" >&2; exit 1; }

echo "== test programs"
"$ROOT/tests/pe-audio/build.sh" >/dev/null
export WINEPREFIX="$OUT/prefix" WINEDLLPATH="$LIB" WINEDEBUG="${WINEDEBUG:-err+all}"
export WINEDLLOVERRIDES="mscoree,mshtml=;winemac.drv=d"
[ $MUTE = 1 ] && export WINIOS_AUDIO_MUTE=1
if [ ! -d "$WINEPREFIX/drive_c" ]; then
  echo "   creating $WINEPREFIX (wineboot)"
  "$HOST/wine" wineboot --init > "$OUT/wineboot.log" 2>&1 || { tail -20 "$OUT/wineboot.log"; exit 1; }
fi
# The port also changes mmdevapi's PE side (endpoint volume): use the iOS build's mmdevapi.dll
# (PE files don't depend on the host) as a native DLL in the prefix, when there is one.
IOS_MMDEVAPI="${WINE_IOS_BUILD:-$ROOT/build/wine-ios-audio}/dlls/mmdevapi/aarch64-windows/mmdevapi.dll"
if [ -f "$IOS_MMDEVAPI" ]; then
  # as a native DLL: Wine refuses a file with the builtin marker under "native" load order
  python3 -I -c 'import sys; d = bytearray(open(sys.argv[1], "rb").read()); i = d.find(b"Wine builtin DLL")
if i >= 0: d[i:i + 16] = b"Not builtin DLL\0"
open(sys.argv[2], "wb").write(d)' "$IOS_MMDEVAPI" "$WINEPREFIX/drive_c/windows/system32/mmdevapi.dll"
  export WINEDLLOVERRIDES="$WINEDLLOVERRIDES;mmdevapi=n"
  echo "   mmdevapi.dll from ${IOS_MMDEVAPI#$ROOT/}"
fi
rc=0
run() {   # run <test> <log name> [VAR=value]: one test program, print the lines that matter
  local t="$1" log="$OUT/$2.log"; shift 2
  env "$@" "$HOST/wine" "$ROOT/tests/pe-audio/build/$t-aarch64.exe" > "$log" 2>&1 || true
  grep -E '^audio: (stream [0-9]+: [0-9]+ Hz.*\((stopped|released)\)|session|interruption|no output|output back|output did not)|^\['"$t"'\] (ok|FAIL)' "$log" || true
  grep -q "^\[$t\] ok" "$log" || { echo "   $t: no ok line, see ${log#$ROOT/}"; rc=1; }
}
for t in wasapi waveout dsound xaudio2; do echo "-- $t"; run $t $t; done
# OpenAL Soft (scripts/build-openal-soft.sh), when built: aarch64 DLL into the prefix
OAL="$ROOT/build/audio-test/openal-soft/aarch64/OpenAL32.dll"
if [ -f "$OAL" ]; then
  cp "$OAL" "$WINEPREFIX/drive_c/windows/system32/OpenAL32.dll"
  echo "-- openal"; run openal openal
fi
# recovery paths: an interruption in the middle of the tone, and an output that never starts
echo "-- wasapi, simulated interruption (WINIOS_AUDIO_TEST=interrupt)"
run wasapi wasapi-interrupt WINIOS_AUDIO_TEST=interrupt
echo "-- waveout, no output at all (WINIOS_AUDIO_TEST=nooutput)"
run waveout waveout-nooutput WINIOS_AUDIO_TEST=nooutput
"$HOST/server/wineserver" -k 2>/dev/null || true
exit $rc
