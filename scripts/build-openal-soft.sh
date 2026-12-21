#!/usr/bin/env bash
# Build OpenAL Soft (scripts/bootstrap-openal-soft.sh) as a Windows DLL with vendor/llvm-mingw:
# WASAPI backend only, so it plays through Wine's mmdevapi and the iOS sound driver
# (docs/m4/audio.md, section 7). Static libc++, 64 KB section alignment (signed-code staging),
# emulated TLS: WiniOS keeps no TEB in x18 (iOS zeroes it), so native Windows TLS access
# ([x18, #0x58]) would fault; the result is checked for x18 uses.
#
#   scripts/build-openal-soft.sh [aarch64] [arm64ec] [x86_64]     (default: aarch64 arm64ec)
#
# Output: build/audio-test/openal-soft/<arch>/OpenAL32.dll (+ build tree). arm64ec is the one
# x86-64 games use natively; aarch64 is for ARM64 programs and the host test.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VER="$(cat "${ROOT}"/vendor/openal-soft-*/.winios-version 2>/dev/null | tail -1)"
SRC="${ROOT}/vendor/openal-soft-${VER}"
[[ -n "${VER}" && -f "${SRC}/CMakeLists.txt" ]] || { echo "run scripts/bootstrap-openal-soft.sh first" >&2; exit 1; }
OUT="${ROOT}/build/audio-test/openal-soft"
BIN="${ROOT}/vendor/llvm-mingw/bin"
ARCHS=("$@"); [[ ${#ARCHS[@]} -gt 0 ]] || ARCHS=(aarch64 arm64ec)
for arch in "${ARCHS[@]}"; do
  B="${OUT}/${arch}"
  mkdir -p "${B}"
  cat > "${B}/toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ${arch})
set(CMAKE_C_COMPILER ${BIN}/${arch}-w64-mingw32-clang)
set(CMAKE_CXX_COMPILER ${BIN}/${arch}-w64-mingw32-clang++)
set(CMAKE_RC_COMPILER ${BIN}/${arch}-w64-mingw32-windres)
set(CMAKE_AR ${BIN}/${arch}-w64-mingw32-ar)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
EOF
  # patches/openal-soft/winios-tls.c: emutls for arm64ec, libc++abi's exception globals without x18
  "${BIN}/${arch}-w64-mingw32-clang" -O2 -femulated-tls -c -o "${B}/winios-tls.o" "${ROOT}/patches/openal-soft/winios-tls.c"
  EXTRA_LD=" ${B}/winios-tls.o"
  cmake -S "${SRC}" -B "${B}/build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="${B}/toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DLIBTYPE=SHARED \
    -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF -DALSOFT_INSTALL=OFF \
    -DALSOFT_UPDATE_BUILD_VERSION=OFF -DALSOFT_BACKEND_WASAPI=ON -DALSOFT_REQUIRE_WASAPI=ON \
    -DALSOFT_BACKEND_DSOUND=OFF -DALSOFT_BACKEND_WINMM=OFF -DALSOFT_BACKEND_PIPEWIRE=OFF \
    -DALSOFT_BACKEND_PULSEAUDIO=OFF -DALSOFT_BACKEND_JACK=OFF -DALSOFT_BACKEND_SDL2=OFF \
    -DALSOFT_BACKEND_SDL3=OFF -DALSOFT_BACKEND_PORTAUDIO=OFF -DALSOFT_BACKEND_WAVE=OFF \
    -DCMAKE_SHARED_LINKER_FLAGS="-static -Wl,--section-alignment,0x10000${EXTRA_LD}" \
    -DCMAKE_C_FLAGS="-femulated-tls" -DCMAKE_CXX_FLAGS="-femulated-tls" \
    > "${B}/cmake.log" 2>&1 || { tail -30 "${B}/cmake.log"; exit 1; }
  ninja -C "${B}/build" -j4 > "${B}/build.log" 2>&1 || { grep -E 'error' "${B}/build.log" | head -20; exit 1; }
  cp "${B}/build/OpenAL32.dll" "${B}/OpenAL32.dll"
  if [[ ${arch} != x86_64 ]]; then
    n=$("${BIN}/llvm-objdump" -d "${B}/OpenAL32.dll" | grep -cE '\[x18[],]|[ ,]x18(,|$)' || true)
    [[ ${n} -eq 0 ]] || echo "WARNING: ${n} instructions use x18 (the Windows TEB register): they fault on WiniOS"
  fi
  echo "ok: ${B#${ROOT}/}/OpenAL32.dll ($(stat -f %z "${B}/OpenAL32.dll") bytes)"
done
