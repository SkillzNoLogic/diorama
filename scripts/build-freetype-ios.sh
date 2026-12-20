#!/usr/bin/env bash
# Build FreeType as a static library for WiniOS. Docs: docs/m3/fonts.md
#
#   scripts/build-freetype-ios.sh [--host] [--clean] [-jN]
#
#   default   iOS arm64 (arm64-apple-ios27.0, iphoneos SDK)  -> build/freetype-ios/
#   --host    macOS (this Mac's arch)                         -> build/freetype-host/
#             Needed for Wine's host tool sfnt2fon (generates the bitmap .fon fonts) and
#             for the FreeType-enabled host win32u.so used to verify fonts on the Mac.
#
# Output (both): <out>/lib/libfreetype.a, <out>/include/freetype2/, <out>/VERSION,
#                <out>/wine-flags.sh (FREETYPE_CFLAGS / FREETYPE_LIBS for Wine's configure).
#
# Source: the pinned release tarball (sha256 checked), cached in build/downloads/ and
# unpacked into vendor/freetype/freetype-<version>/. Nothing is patched.
#
# Static, not a dylib: Wine normally dlopen()s libfreetype (SONAME_LIBFREETYPE). On iOS a
# dylib would have to be signed inside the app bundle and found by absolute path; a static
# archive linked into win32u.so / dwrite.so (Wine configure: --with-freetype=static, patch
# series patches/wine/m3-fonts) needs neither.
#
# Configuration: zlib from the SDK (.fon/.ttf don't need it, gzip'ed PCF and WOFF do);
# no HarfBuzz, Brotli (WOFF2), libpng (colour bitmap glyphs: Wine's GDI can't draw them
# anyway) or bzip2. FreeType 2.15 finds Apple's HVF scaler (<hvf/Scaler.h> + libhvf in the
# SDK) and uses it for 'hvgl' fonts, which is what recent Apple system fonts such as
# PingFang are; it is kept, so users link -lhvf. Hidden visibility is applied at link time
# (-load_hidden), not here.
set -euo pipefail

FT_VERSION="2.15.0"
FT_SHA256="93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5"
FT_URLS=(
  "https://download.savannah.gnu.org/releases/freetype/freetype-${FT_VERSION}.tar.xz"
  "https://downloads.sourceforge.net/project/freetype/freetype2/${FT_VERSION}/freetype-${FT_VERSION}.tar.xz"
)
IOS_MIN="27.0"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DL="${ROOT}/build/downloads"
VENDOR="${ROOT}/vendor/freetype"
SRC="${VENDOR}/freetype-${FT_VERSION}"
TARGET="ios"
JOBS="-j3"
CLEAN=0

for a in "$@"; do
  case "$a" in
    --host) TARGET="host" ;;
    --clean) CLEAN=1 ;;
    -j*) JOBS="$a" ;;
    -h|--help) sed -n 2,24p "$0"; exit 0 ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done
OUT="${ROOT}/build/freetype-${TARGET}"
export PATH="/opt/homebrew/bin:${PATH}"
command -v cmake >/dev/null || { echo "error: cmake not found" >&2; exit 1; }

# ---- fetch + verify + unpack ---------------------------------------------------------
TARBALL="${DL}/freetype-${FT_VERSION}.tar.xz"
sha_ok() { [[ -f "$1" ]] && [[ "$(shasum -a 256 "$1" | cut -d' ' -f1)" == "${FT_SHA256}" ]]; }
if ! sha_ok "${TARBALL}"; then
  mkdir -p "${DL}"
  for url in "${FT_URLS[@]}"; do
    echo "fetching ${url}"
    curl -fL --retry 3 -o "${TARBALL}.part" "${url}" && mv "${TARBALL}.part" "${TARBALL}" && sha_ok "${TARBALL}" && break
    rm -f "${TARBALL}.part"
  done
  sha_ok "${TARBALL}" || { echo "error: could not fetch freetype-${FT_VERSION} with sha256 ${FT_SHA256}" >&2; exit 1; }
fi
if [[ "$(cat "${VENDOR}/.winios-version" 2>/dev/null)" != "${FT_VERSION} ${FT_SHA256}" ]]; then
  rm -rf "${VENDOR}"; mkdir -p "${VENDOR}"
  tar -xJf "${TARBALL}" -C "${VENDOR}"
  [[ -f "${SRC}/CMakeLists.txt" ]] || { echo "error: unexpected tarball layout" >&2; exit 1; }
  echo "${FT_VERSION} ${FT_SHA256}" > "${VENDOR}/.winios-version"
fi

# ---- configure + build ------------------------------------------------------------------
[[ ${CLEAN} -eq 1 ]] && rm -rf "${OUT}"
mkdir -p "${OUT}"
COMMON=(
  -S "${SRC}" -B "${OUT}/cmake" -G "Unix Makefiles"
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -g -DNDEBUG"
  -DCMAKE_INSTALL_PREFIX="${OUT}" -DCMAKE_INSTALL_LIBDIR=lib
  -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
  -DFT_REQUIRE_ZLIB=ON
  -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON -DFT_DISABLE_PNG=ON -DFT_DISABLE_BZIP2=ON
  # never pick up Homebrew's zlib/png/... for either target
  -DCMAKE_IGNORE_PREFIX_PATH="/opt/homebrew;/usr/local"
)
if [[ "${TARGET}" == "ios" ]]; then
  SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
  cmake "${COMMON[@]}" \
    -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="${SDK}" \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET="${IOS_MIN}" \
    > "${OUT}/configure.log" 2>&1 || { tail -30 "${OUT}/configure.log"; exit 1; }
else
  SDK="$(xcrun --sdk macosx --show-sdk-path)"
  cmake "${COMMON[@]}" -DCMAKE_OSX_SYSROOT="${SDK}" \
    > "${OUT}/configure.log" 2>&1 || { tail -30 "${OUT}/configure.log"; exit 1; }
fi
cmake --build "${OUT}/cmake" -- ${JOBS} > "${OUT}/build.log" 2>&1 || { tail -30 "${OUT}/build.log"; exit 1; }
cmake --install "${OUT}/cmake" > "${OUT}/install.log" 2>&1

LIB="${OUT}/lib/libfreetype.a"
[[ -f "${LIB}" && -f "${OUT}/include/freetype2/ft2build.h" ]] || { echo "error: install incomplete" >&2; exit 1; }
FTOPTION="${OUT}/include/freetype2/freetype/config/ftoption.h"
grep -q '^#define FT_CONFIG_OPTION_SYSTEM_ZLIB' "${FTOPTION}" || { echo "error: zlib from the SDK was not used (see ${OUT}/configure.log)" >&2; exit 1; }
EXTRA_LIBS="-lz"
HVF="no-hvf"
if grep -q '^#define FT_CONFIG_OPTION_HVF' "${FTOPTION}"; then
  # Weak: a missing /usr/lib/libhvf.dylib must not keep win32u.so from loading.
  EXTRA_LIBS="${EXTRA_LIBS} -Wl,-weak-lhvf"; HVF="hvf"
fi
echo "freetype ${FT_VERSION} sha256 ${FT_SHA256} target ${TARGET} ${HVF}" > "${OUT}/VERSION"
# What Wine's configure needs for --with-freetype=static. -load_hidden keeps FreeType's
# symbols out of the export tables of win32u.so and dwrite.so (each has a private copy).
cat > "${OUT}/wine-flags.sh" <<EOF
# source this file, then pass both variables to Wine's configure with --with-freetype=static
FREETYPE_CFLAGS="-I${OUT}/include/freetype2"
FREETYPE_LIBS="-Wl,-load_hidden,${LIB} ${EXTRA_LIBS}"
EOF

echo "ok: ${LIB} ($(stat -f %z "${LIB}") bytes)"
xcrun vtool -show-build "${LIB}" 2>/dev/null | grep -E 'platform|minos' | sort -u | sed 's/^ */  /'
