#!/usr/bin/env bash
# Cross-build Wine for iOS (WiniOS): Unix side as arm64-apple-ios27.0 Mach-O dylibs,
# PE side (aarch64 + arm64ec = ARM64X) with llvm-mingw.
#
# Prereqs: scripts/bootstrap-wine.sh, scripts/bootstrap-toolchain.sh,
#          scripts/build-wine-tools.sh, Xcode with an iPhoneOS SDK,
#          Homebrew bison >= 3 (/opt/homebrew/opt/bison) and autoconf 2.73.
#
# Branches in vendor/wine, each one on top of the previous (patches/wine/<series>/*.patch):
#   winios/ios-build     = wine-12.0-rc3 + patches/wine/ios-build       (iOS build fixes)
#   winios/m2-merge      = ios-build     + patches/wine/inproc-server   (in-process wineserver)
#   winios/m2-integrate  = m2-merge      + patches/wine/m2-integrate    (host hooks, exec memory,
#                                                                        JIT exports, KUSER move)
#   winios/m3-fonts      = m2-integrate  + patches/wine/m3-fonts        (static FreeType, CoreText
#                                                                        system fonts; docs/m3/fonts.md)
#   winios/m3-display    = m3-fonts      + patches/wine/m3-display      (wineuikit.drv display
#                                                                        driver, in-process desktop;
#                                                                        docs/m3/display-driver.md)
#   winios/m3            = m3-display    + patches/wine/m3-signed       (code of PE modules from
#                                                                        signed pages, hooks v3;
#                                                                        docs/m3/signed-dlls.md)
#   winios/apps          = m3            + patches/wine/apps            (fixes found running real
#                                                                        programs on the device)
# The script builds whatever vendor/wine has checked out (normally winios/apps).
# --apply-patches on a fresh checkout (at wine-12.0-rc3) creates the missing branches from
# the patch series up to --series (default apps = everything) and checks out the last
# one. --series takes a patch directory name or a branch name without "winios/".
#
# Usage: scripts/build-wine-ios.sh [--clean] [--apply-patches]
#                                  [--series=ios-build|inproc-server|m2-integrate|m3-fonts|m3-display|m3-signed|apps]
#                                  [--configure-only] [-jN] [make targets...]
#   default targets: everything (make all). Output: build/wine-ios. Keep -j at 6 or below.
#
# Environment: WINE_SRC (default vendor/wine) and WINE_OUT (default build/wine-ios) select
# another checkout / build dir, e.g. a worktree of a feature branch. WINE_ARCHS (default
# aarch64,arm64ec) is the PE architecture list; i386,aarch64,arm64ec adds the 32-bit x86 DLLs
# (docs/m4/wow64.md).
#
# FreeType (docs/m3/fonts.md): when build/freetype-ios exists (scripts/build-freetype-ios.sh)
# and the checkout has patches/wine/m3-fonts, configure gets --with-freetype=static, so
# win32u.so and dwrite.so contain FreeType. fonts/ stays off here either way: the .fon files
# need a host sfnt2fon with FreeType, which scripts/stage-fonts.sh builds itself.
#
# GnuTLS (docs/m5/tls.md): used when build/tls-gnutls-ios is built (WINE_GNUTLS=0 turns it off)
# (scripts/build-gnutls-ios.sh) configures --with-gnutls, so secur32.so (schannel: WinHTTP,
# WinINet, SSPI) and crypt32.so (PFX import) dlopen the app's GnuTLS.framework by its install
# name @rpath/GnuTLS.framework/GnuTLS. Nothing links against it.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${WINE_SRC:-${ROOT}/vendor/wine}"
TOOLS="${ROOT}/vendor/wine-build-tools"
MINGW="${ROOT}/vendor/llvm-mingw"
OUT="${WINE_OUT:-${ROOT}/build/wine-ios}"
SERIES="apps"
JOBS="-j6"
CONFIGURE_ONLY=0
APPLY=0
TARGETS=()

for a in "$@"; do
  case "$a" in
    --clean) rm -rf "${OUT}" ;;
    --apply-patches) APPLY=1 ;;
    --series=*) SERIES="${a#--series=}" ;;
    --configure-only) CONFIGURE_ONLY=1 ;;
    -j*) JOBS="$a" ;;
    -h|--help) sed -n 2,38p "$0"; exit 0 ;;
    *) TARGETS+=("$a") ;;
  esac
done

export PATH="/opt/homebrew/opt/bison/bin:${MINGW}/bin:/opt/homebrew/bin:${PATH}"
[[ "$(bison --version | head -1 | awk '{print $NF}' | cut -d. -f1)" -ge 3 ]] || { echo "error: bison >= 3 required" >&2; exit 1; }
[[ -x "${TOOLS}/tools/winebuild/winebuild" ]] || { echo "error: run scripts/build-wine-tools.sh first" >&2; exit 1; }
[[ -x "${MINGW}/bin/aarch64-w64-mingw32-clang" ]] || { echo "error: run scripts/bootstrap-toolchain.sh first" >&2; exit 1; }

if [[ ${APPLY} -eq 1 ]]; then
  # branch:patch-dir pairs, in order; each branch starts from the previous one
  chain=("ios-build:ios-build" "m2-merge:inproc-server" "m2-integrate:m2-integrate" "m3-fonts:m3-fonts"
         "m3-display:m3-display" "m3:m3-signed" "apps:apps")
  known=0
  for entry in "${chain[@]}"; do
    [[ "${entry%%:*}" == "${SERIES}" || "${entry#*:}" == "${SERIES}" ]] && known=1
  done
  [[ ${known} -eq 1 ]] || { echo "error: unknown --series=${SERIES}" >&2; exit 1; }
  base="wine-12.0-rc3"
  for entry in "${chain[@]}"; do
    branch="winios/${entry%%:*}"; dir="${ROOT}/patches/wine/${entry#*:}"
    if git -C "${SRC}" rev-parse -q --verify "${branch}" >/dev/null; then
      echo "branch ${branch} already exists; not re-applying ${dir#${ROOT}/}"
    else
      git -C "${SRC}" checkout -q -b "${branch}" "${base}"
      git -C "${SRC}" am -q "${dir}"/*.patch
    fi
    base="${branch}"
    [[ "${entry%%:*}" == "${SERIES}" || "${entry#*:}" == "${SERIES}" ]] && break
  done
  git -C "${SRC}" checkout -q "${base}"
fi
echo "building ${SRC#${ROOT}/} at $(git -C "${SRC}" rev-parse --abbrev-ref HEAD) ($(git -C "${SRC}" rev-parse --short HEAD))"

# configure is generated; regenerate it if configure.ac is newer (the patch series
# carries both, so this normally does nothing).
if [[ "${SRC}/configure.ac" -nt "${SRC}/configure" ]]; then
  (cd "${SRC}" && autoconf)
fi
grep -q -- '--enable-winios' "${SRC}/configure" || { echo "error: ${SRC}/configure lacks --enable-winios (patches not applied?)" >&2; exit 1; }

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
IOS_TARGET="arm64-apple-ios27.0"
IOSCC="$(xcrun --sdk iphoneos -f clang)"
IOSCXX="$(xcrun --sdk iphoneos -f clang++)"

# Static FreeType for win32u.so / dwrite.so, if it has been built and this tree supports it.
FT_ARGS=(--without-freetype)
FT_STATE="none"
if [[ -f "${ROOT}/build/freetype-ios/wine-flags.sh" ]] && grep -q HAVE_FREETYPE_STATIC "${SRC}/configure"; then
  # shellcheck disable=SC1091
  source "${ROOT}/build/freetype-ios/wine-flags.sh"
  FT_ARGS=(--with-freetype=static --disable-fonts "FREETYPE_CFLAGS=${FREETYPE_CFLAGS}" "FREETYPE_LIBS=${FREETYPE_LIBS}")
  FT_STATE="static $(cat "${ROOT}/build/freetype-ios/VERSION")"
fi

# Vulkan through MoltenVK (docs/m4/graphics.md), if this tree supports it on iOS. Nothing of
# MoltenVK is needed to build: win32u.so loads the app's MoltenVK.framework by name at run time.
VK_ARG="--without-vulkan"
if grep -q 'MoltenVK\.framework' "${SRC}/configure"; then VK_ARG="--with-vulkan"; fi

# Sound (docs/m4/audio.md): only trees with the iOS port of winecoreaudio.drv (AVFAudio in
# configure) build it; every other tree gets --without-coreaudio as before.
CA_ARG="--without-coreaudio"
if grep -q 'framework AVFAudio' "${SRC}/configure"; then CA_ARG="--with-coreaudio"; fi

# GnuTLS for schannel (docs/m5/tls.md): on when it is built; WINE_GNUTLS=1/0 forces it. The cache variable gives
# configure the run-time name (its own soname probe only knows lib*.dylib names).
TLS_ARGS=(--without-gnutls)
if [[ -z "${WINE_GNUTLS:-}" && -f "${ROOT}/build/tls-gnutls-ios/wine-flags.sh" ]]; then WINE_GNUTLS=1; fi
if [[ "${WINE_GNUTLS:-0}" == 1 ]]; then
  [[ -f "${ROOT}/build/tls-gnutls-ios/wine-flags.sh" ]] || { echo "error: WINE_GNUTLS=1 needs scripts/build-gnutls-ios.sh first" >&2; exit 1; }
  # shellcheck disable=SC1091
  source "${ROOT}/build/tls-gnutls-ios/wine-flags.sh"
  TLS_ARGS=(--with-gnutls "GNUTLS_CFLAGS=${GNUTLS_CFLAGS}" "GNUTLS_LIBS=${GNUTLS_LIBS}"
            "ac_cv_lib_soname_gnutls=${GNUTLS_SONAME}")
  FT_STATE="${FT_STATE} gnutls $(cat "${ROOT}/build/tls-gnutls-ios/VERSION")"
fi

# Room in the Mach-O headers for the longer install names of the slot copies (several Windows
# processes in one app, docs/m5/multiprocess.md; scripts/stage-slots.sh renames the libraries).
HEADERPAD="-Wl,-headerpad_max_install_names"

mkdir -p "${OUT}"
cd "${OUT}"

# Reconfigure when configure changed or FreeType (or GnuTLS) appeared / went away since the last run.
if [[ ! -f Makefile || "${SRC}/configure" -nt Makefile || "$(cat .winios-freetype 2>/dev/null || echo none)" != "${FT_STATE}" ]]; then
  # --host=aarch64-apple-darwin (not -ios): configure keys all Darwin logic on darwin*.
  # --enable-winios then switches the macOS-only bits off (see configure.ac).
  "${SRC}/configure" \
    --host=aarch64-apple-darwin --build="$(uname -m | sed s/arm64/aarch64/)-apple-darwin$(uname -r)" \
    --enable-winios \
    --with-wine-tools="${TOOLS}" \
    --enable-archs="${WINE_ARCHS:-aarch64,arm64ec}" \
    --with-mingw=llvm-mingw \
    --disable-tests \
    --without-x "${FT_ARGS[@]}" --without-fontconfig "${TLS_ARGS[@]}" \
    --without-gstreamer --without-cups --without-sane --without-gphoto \
    --without-krb5 --without-netapi --without-opencl --without-pcap \
    --without-pcsclite --without-sdl --without-usb --without-v4l2 \
    "${VK_ARG}" --without-wayland --without-capi --without-dbus \
    --without-inotify --without-pulse --without-alsa --without-oss \
    --without-udev --without-opengl --without-ffmpeg "${CA_ARG}" \
    CC="${IOSCC} -target ${IOS_TARGET} -isysroot ${SDK}" \
    CXX="${IOSCXX} -target ${IOS_TARGET} -isysroot ${SDK}" \
    CFLAGS="-O2 -g" \
    LDFLAGS="-target ${IOS_TARGET} -isysroot ${SDK} ${HEADERPAD}" \
    > configure.log 2>&1 || { tail -25 configure.log; echo "error: configure failed (see ${OUT}/configure.log)" >&2; exit 1; }
  echo "${FT_STATE}" > .winios-freetype
  grep -A30 '^configure: Finished' configure.log || true
fi

[[ ${CONFIGURE_ONLY} -eq 1 ]] && exit 0

# Tune for A12 and newer (the oldest chip iOS 26 runs on; docs/perf/results.md: critical sections
# 2.8x, heap +35 %). Given to make, so it applies to whatever this run compiles: objects built
# before 2026-12-21 keep the generic code until their module is rebuilt. WINE_CPU= turns it off.
WINE_CPU="${WINE_CPU-apple-a12}"
CPU_ARGS=()
if [[ -n "${WINE_CPU}" ]]; then
  for var in CFLAGS aarch64_CFLAGS arm64ec_CFLAGS; do
    cur="$(sed -n "s/^${var} = //p" Makefile | head -1)"
    CPU_ARGS+=("${var}=${cur} -mcpu=${WINE_CPU}")
  done
fi
# Same for a build dir configured before HEADERPAD existed (used by whatever this run links).
cur="$(sed -n "s/^LDFLAGS = //p" Makefile | head -1)"
[[ "${cur}" == *headerpad* ]] || CPU_ARGS+=("LDFLAGS=${cur} ${HEADERPAD}")
rc=0
make ${JOBS} ${CPU_ARGS[@]+"${CPU_ARGS[@]}"} ${TARGETS[@]+"${TARGETS[@]}"} > build.log 2>&1 || rc=$?
if [[ ${rc} -ne 0 ]]; then
  grep -E 'error:|Error [0-9]' build.log | head -40
  echo "error: make failed (see ${OUT}/build.log)" >&2; exit 1
fi
echo "ok: build in ${OUT}"
