#!/bin/bash
# Builds the audio test programs (docs/m4/audio.md) with vendor/llvm-mingw:
#   build/{wasapi,waveout,dsound,xaudio2}-{x86_64,aarch64}.exe
# Each plays 440 Hz for about 2 s through one API and ends with one line
# "[name] ok ..." or "[name] FAIL <call> hr=0x...".
set -euo pipefail
cd "$(dirname "$0")"
BIN=../../vendor/llvm-mingw/bin
mkdir -p build
for arch in x86_64 aarch64; do
  CC="$BIN/$arch-w64-mingw32-clang"
  # 64 KB sections (like Wine's own DLLs): the ARM64 code can be packed as signed pages and run
  # without a debugger (docs/m3/signed-dlls.md); harmless for x86-64
  LDF=(); [ $arch = aarch64 ] && LDF=(-Wl,--section-alignment,0x10000)
  "$CC" -O1 -Wall -o build/wasapi-$arch.exe  wasapi.c  ${LDF[@]+"${LDF[@]}"} -lole32
  "$CC" -O1 -Wall -o build/waveout-$arch.exe waveout.c ${LDF[@]+"${LDF[@]}"} -lwinmm
  "$CC" -O1 -Wall -o build/dsound-$arch.exe  dsound.c  ${LDF[@]+"${LDF[@]}"} -luser32
  "$CC" -O1 -Wall -o build/xaudio2-$arch.exe xaudio2.c ${LDF[@]+"${LDF[@]}"} -lole32
  "$CC" -O1 -Wall -o build/openal-$arch.exe  openal.c  ${LDF[@]+"${LDF[@]}"}   # needs OpenAL32.dll (scripts/build-openal-soft.sh)
done
ls -la build/*.exe | awk '{print $5, $9}'
