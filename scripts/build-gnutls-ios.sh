#!/usr/bin/env bash
# Build GnuTLS (+ Nettle, GMP, libtasn1) for WiniOS, so that Wine's schannel (secur32)
# and crypt32 (PFX import) have a TLS provider. Docs: docs/m5/tls.md
#
#   scripts/build-gnutls-ios.sh [--host] [--clean] [-jN]
#
#   default   iOS arm64 (arm64-apple-ios27.0, iphoneos SDK) -> build/tls-gnutls-ios/
#             GnuTLS.framework/GnuTLS (install name @rpath/GnuTLS.framework/GnuTLS), to be
#             embedded and signed in WiniOS.app/Frameworks like MoltenVK.
#   --host    macOS (this Mac's arch) -> build/tls-gnutls-host/
#             lib/libgnutls.30.dylib (install name = its absolute path), for testing a
#             host Wine on the Mac.
#
# Both: <out>/include/gnutls/*.h, <out>/VERSION, <out>/wine-flags.sh (GNUTLS_CFLAGS,
#       GNUTLS_LIBS, GNUTLS_SONAME for Wine's configure / make).
#
# One dylib: GMP, Nettle/Hogweed and libtasn1 are built static (PIC) and linked into libgnutls, so
# the app carries a single library. GnuTLS is LGPL-2.1+, Nettle LGPL-3+/GPL-2+, GMP
# LGPL-3+/GPL-2+: shipping them as one separately replaceable dynamic library (Wine only
# dlopen()s it) is the simple compliant way; ship the licence texts and say where the
# sources are (docs/m5/tls.md, "Licences").
#
# Configuration: no p11-kit, no libidn2, no TPM, no zlib/brotli/zstd certificate
# compression, internal libunistring (libtasn1 LGPL-2.1+ is built static), no tools/docs/tests/C++.
# No GnuTLS hardware acceleration (its aarch64 asm is ELF-only); AES/SHA/GHASH come from
# Nettle's arm64 crypto-extension assembly instead (every Apple arm64 CPU has it).
# No trust store: Wine verifies server certificates with crypt32 (root bundle, 0031).
#
# Sources: pinned release tarballs (sha256 checked) in vendor/tls-dl/<name>/, unpacked into
# build/tls-src/. Nothing is patched.
set -euo pipefail

GMP_V="6.3.0";     GMP_SHA="a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898"
NETTLE_V="3.10.2"; NETTLE_SHA="fe9ff51cb1f2abb5e65a6b8c10a92da0ab5ab6eaf26e7fc2b675c45f1fb519b5"
TASN1_V="4.21.0";  TASN1_SHA="1d8a444a223cc5464240777346e125de51d8e6abf0b8bac742ac84609167dc87"
GNUTLS_V="3.8.14"; GNUTLS_SHA="7e2d258071f5db9620aa7ff34259331d004f7beafa3eb18560cfaf60acfbf02a"
GMP_URL="https://ftp.gnu.org/gnu/gmp/gmp-${GMP_V}.tar.xz"
NETTLE_URL="https://ftp.gnu.org/gnu/nettle/nettle-${NETTLE_V}.tar.gz"
TASN1_URL="https://ftp.gnu.org/gnu/libtasn1/libtasn1-${TASN1_V}.tar.gz"
GNUTLS_URL="https://www.gnupg.org/ftp/gcrypt/gnutls/v${GNUTLS_V%.*}/gnutls-${GNUTLS_V}.tar.xz"
IOS_MIN="27.0"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DL="${ROOT}/vendor/tls-dl"
SRCROOT="${ROOT}/build/tls-src"
TARGET="ios"
JOBS="-j6"
CLEAN=0
for a in "$@"; do
  case "$a" in
    --host) TARGET="host" ;;
    --clean) CLEAN=1 ;;
    -j*) JOBS="$a" ;;
    -h|--help) sed -n 2,31p "$0"; exit 0 ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done
OUT="${ROOT}/build/tls-gnutls-${TARGET}"
WORK="${OUT}/work"
DEPS="${OUT}/deps"
[[ ${CLEAN} -eq 1 ]] && rm -rf "${OUT}"
mkdir -p "${OUT}" "${WORK}" "${DEPS}" "${SRCROOT}"

# ---- fetch + verify + unpack ------------------------------------------------------------
fetch() { # name version sha url
  local dir="${DL}/$1-$2" file="${DL}/$1-$2/${4##*/}"
  if [[ ! -f "${file}" || "$(shasum -a 256 "${file}" | cut -d' ' -f1)" != "$3" ]]; then
    mkdir -p "${dir}"
    curl -fL --retry 3 -o "${file}.part" "$4" && mv "${file}.part" "${file}"
  fi
  [[ "$(shasum -a 256 "${file}" | cut -d' ' -f1)" == "$3" ]] || { echo "error: sha256 mismatch for ${file}" >&2; exit 1; }
  if [[ "$(cat "${SRCROOT}/$1-$2/.winios-sha256" 2>/dev/null)" != "$3" ]]; then
    rm -rf "${SRCROOT:?}/$1-$2"
    tar -xf "${file}" -C "${SRCROOT}"
    echo "$3" > "${SRCROOT}/$1-$2/.winios-sha256"
  fi
}
fetch gmp "${GMP_V}" "${GMP_SHA}" "${GMP_URL}"
fetch nettle "${NETTLE_V}" "${NETTLE_SHA}" "${NETTLE_URL}"
fetch libtasn1 "${TASN1_V}" "${TASN1_SHA}" "${TASN1_URL}"
fetch gnutls "${GNUTLS_V}" "${GNUTLS_SHA}" "${GNUTLS_URL}"

# ---- toolchain ----------------------------------------------------------------------------
BUILD_TRIPLE="aarch64-apple-darwin$(uname -r)"
if [[ "${TARGET}" == "ios" ]]; then
  SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
  CC="$(xcrun --sdk iphoneos -f clang) -target arm64-apple-ios${IOS_MIN} -isysroot ${SDK}"
  # a host triplet that differs from the build triplet as a string: autoconf then knows it is
  # cross-compiling and never tries to run iOS test programs on the Mac
  HOST_TRIPLE="aarch64-apple-darwin"
  CPUFLAGS="-mcpu=apple-a12"
else
  SDK="$(xcrun --sdk macosx --show-sdk-path)"
  CC="$(xcrun --sdk macosx -f clang) -isysroot ${SDK}"
  HOST_TRIPLE="${BUILD_TRIPLE}"
  CPUFLAGS=""
fi
export CC CFLAGS="-O2 -g -fPIC ${CPUFLAGS}" CPPFLAGS="-I${DEPS}/include" LDFLAGS="-L${DEPS}/lib"
export PKG_CONFIG_LIBDIR="${DEPS}/lib/pkgconfig" PKG_CONFIG_PATH=""   # never Homebrew's
XARGS=(--build="${BUILD_TRIPLE}" --host="${HOST_TRIPLE}")

step() { # name dir log cmd...
  local name="$1" dir="$2" log="$3"; shift 3
  echo "  ${name}"
  (cd "${dir}" && "$@") > "${log}" 2>&1 || { tail -40 "${log}"; echo "error: ${name} failed, log ${log}" >&2; exit 1; }
}

# ---- GMP (static, C only) -----------------------------------------------------------------
if [[ ! -f "${DEPS}/lib/libgmp.a" ]]; then
  echo "GMP ${GMP_V}"
  B="${WORK}/gmp"; rm -rf "${B}"; mkdir -p "${B}"
  step configure "${B}" "${B}/configure.log" "${SRCROOT}/gmp-${GMP_V}/configure" "${XARGS[@]}" \
    --prefix="${DEPS}" --disable-shared --enable-static --with-pic --disable-assembly --disable-cxx
  step make "${B}" "${B}/make.log" make ${JOBS}
  step install "${B}" "${B}/install.log" make install
fi

# ---- Nettle + Hogweed (static, arm64 crypto-extension asm) ----------------------------------
if [[ ! -f "${DEPS}/lib/libhogweed.a" ]]; then
  echo "Nettle ${NETTLE_V}"
  B="${WORK}/nettle"; rm -rf "${B}"; mkdir -p "${B}"
  NETTLE_ASM=(--enable-arm64-crypto)
  [[ -n "${NETTLE_NO_ASM:-}" ]] && NETTLE_ASM=(--disable-assembler)
  step configure "${B}" "${B}/configure.log" "${SRCROOT}/nettle-${NETTLE_V}/configure" "${XARGS[@]}" \
    --prefix="${DEPS}" --libdir="${DEPS}/lib" --disable-shared --enable-static --enable-pic \
    --disable-documentation --disable-openssl "${NETTLE_ASM[@]}"
  step make "${B}" "${B}/make.log" make ${JOBS}
  step install "${B}" "${B}/install.log" make install
fi

# ---- libtasn1 (static; GnuTLS 3.8 no longer has an internal copy) ------------------------
if [[ ! -f "${DEPS}/lib/libtasn1.a" ]]; then
  echo "libtasn1 ${TASN1_V}"
  B="${WORK}/libtasn1"; rm -rf "${B}"; mkdir -p "${B}"
  step configure "${B}" "${B}/configure.log" "${SRCROOT}/libtasn1-${TASN1_V}/configure" "${XARGS[@]}" \
    --prefix="${DEPS}" --disable-shared --enable-static --with-pic --disable-doc
  # only the library: the tools (asn1Parser...) are not needed
  step make "${B}" "${B}/make.log" make ${JOBS} -C lib
  step install "${B}" "${B}/install.log" make -C lib install
fi

# ---- GnuTLS (shared, with the static deps inside) -------------------------------------------
if [[ ! -f "${WORK}/gnutls/lib/.libs/libgnutls.30.dylib" ]]; then
  echo "GnuTLS ${GNUTLS_V}"
  B="${WORK}/gnutls"; rm -rf "${B}"; mkdir -p "${B}"
  step configure "${B}" "${B}/configure.log" env \
    NETTLE_CFLAGS="-I${DEPS}/include" NETTLE_LIBS="-L${DEPS}/lib -lnettle" \
    HOGWEED_CFLAGS="-I${DEPS}/include" HOGWEED_LIBS="-L${DEPS}/lib -lhogweed -lgmp" \
    GMP_CFLAGS="-I${DEPS}/include" GMP_LIBS="-L${DEPS}/lib -lgmp" \
    LIBTASN1_CFLAGS="-I${DEPS}/include" LIBTASN1_LIBS="-L${DEPS}/lib -ltasn1" \
    LDFLAGS="${LDFLAGS} -Wl,-headerpad_max_install_names" \
    "${SRCROOT}/gnutls-${GNUTLS_V}/configure" "${XARGS[@]}" \
    --prefix="${OUT}/install" --enable-shared --disable-static --with-pic \
    --with-included-unistring --without-p11-kit --without-idn \
    --without-tpm2 --without-tpm --without-zlib --without-brotli --without-zstd \
    --without-leancrypto --disable-hardware-acceleration \
    --disable-doc --disable-manpages --disable-tools --disable-tests --disable-cxx \
    --disable-nls --disable-libdane \
    --with-default-trust-store-file= --with-default-trust-store-dir= \
    --disable-full-test-suite --disable-valgrind-tests
  step make "${B}" "${B}/make.log" make ${JOBS}
fi
B="${WORK}/gnutls"
rm -rf "${OUT}/include/gnutls"; mkdir -p "${OUT}/include/gnutls" "${OUT}/lib"
cp "${SRCROOT}/gnutls-${GNUTLS_V}/lib/includes/gnutls/"*.h "${OUT}/include/gnutls/"
cp "${B}/lib/includes/gnutls/gnutls.h" "${OUT}/include/gnutls/"   # generated from gnutls.h.in
DYLIB="${B}/lib/.libs/libgnutls.30.dylib"

if [[ "${TARGET}" == "ios" ]]; then
  FW="${OUT}/GnuTLS.framework"
  rm -rf "${FW}"; mkdir -p "${FW}"
  cp "${DYLIB}" "${FW}/GnuTLS"
  install_name_tool -id "@rpath/GnuTLS.framework/GnuTLS" "${FW}/GnuTLS"
  strip -x "${FW}/GnuTLS" 2>/dev/null   # local symbols only (3.9 -> 2.7 MB); exports stay for dlsym
  cat > "${FW}/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleExecutable</key><string>GnuTLS</string>
  <key>CFBundleIdentifier</key><string>dev.winios.gnutls</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>GnuTLS</string>
  <key>CFBundlePackageType</key><string>FMWK</string>
  <key>CFBundleShortVersionString</key><string>${GNUTLS_V}</string>
  <key>CFBundleVersion</key><string>${GNUTLS_V}</string>
  <key>CFBundleSupportedPlatforms</key><array><string>iPhoneOS</string></array>
  <key>MinimumOSVersion</key><string>${IOS_MIN}</string>
</dict>
</plist>
EOF
  # licence texts for the app's licence screen (kept outside the framework: nothing but the
  # binary and Info.plist inside, the shape iOS code signing expects)
  L="${OUT}/licenses"; rm -rf "${L}"; mkdir -p "${L}"
  cp "${SRCROOT}/gnutls-${GNUTLS_V}/LICENSE" "${L}/gnutls-LICENSE" 2>/dev/null || true
  cp "${SRCROOT}/gnutls-${GNUTLS_V}/COPYING.LESSERv2" "${L}/gnutls-COPYING.LESSERv2"
  cp "${SRCROOT}/nettle-${NETTLE_V}/COPYING.LESSERv3" "${L}/nettle-COPYING.LESSERv3"
  cp "${SRCROOT}/gmp-${GMP_V}/COPYING.LESSERv3" "${L}/gmp-COPYING.LESSERv3"
  cp "${SRCROOT}/libtasn1-${TASN1_V}/COPYING.LESSERv2" "${L}/libtasn1-COPYING.LESSERv2" 2>/dev/null || true
  LINKLIB="${FW}/GnuTLS"
  SONAME="@rpath/GnuTLS.framework/GnuTLS"
else
  cp "${DYLIB}" "${OUT}/lib/libgnutls.30.dylib"
  install_name_tool -id "${OUT}/lib/libgnutls.30.dylib" "${OUT}/lib/libgnutls.30.dylib"
  ln -sf libgnutls.30.dylib "${OUT}/lib/libgnutls.dylib"
  LINKLIB="${OUT}/lib/libgnutls.30.dylib"
  SONAME="${OUT}/lib/libgnutls.30.dylib"
fi
# the copy only kept the old signature of the linker; re-sign ad hoc (the app re-signs anyway)
codesign --force --sign - "${LINKLIB}" >/dev/null 2>&1

echo "gnutls ${GNUTLS_V} nettle ${NETTLE_V} gmp ${GMP_V} target ${TARGET}" > "${OUT}/VERSION"
cat > "${OUT}/wine-flags.sh" <<EOF
# source this file. Wine's configure: GNUTLS_CFLAGS, GNUTLS_LIBS and the cache variable
# ac_cv_lib_soname_gnutls=\${GNUTLS_SONAME} (Wine dlopen()s that name at run time).
GNUTLS_CFLAGS="-I${OUT}/include"
GNUTLS_LIBS="${LINKLIB}"
GNUTLS_SONAME="${SONAME}"
EOF

echo "ok: ${LINKLIB} ($(stat -f %z "${LINKLIB}") bytes)"
otool -L "${LINKLIB}" | sed 's/^/  /'
xcrun vtool -show-build "${LINKLIB}" 2>/dev/null | grep -E 'platform|minos' | sort -u | sed 's/^ */  /'
