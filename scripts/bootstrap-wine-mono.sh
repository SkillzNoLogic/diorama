#!/usr/bin/env bash
# Fetch the pinned Wine Mono release (Wine's .NET Framework replacement) into
# vendor/wine-mono-<version>/, in the form that needs no installer: the "shared" tarball, which
# mscoree uses straight from Wine's data directory (<data_dir>/mono/wine-mono-<version>, see
# dlls/mscoree/metahost.c get_mono_path_datadir()). Docs: docs/m4/dotnet.md
#
#   scripts/bootstrap-wine-mono.sh [--force] [--arm64]
#
#   --force   unpack again (and download again if the cached file's checksum is wrong)
#   --arm64   also fetch the arm64 tarball into vendor/wine-mono-<version>-arm64/ (experiments
#             with the native ARM64 runtime only; nothing stages from it by default)
#
# The version is the one this Wine asks for: WINE_MONO_VERSION in dlls/mscoree/mscoree_private.h
# and MONO_VERSION in dlls/appwiz.cpl/addons.c (both "11.3.0" in Wine 12.0-rc3). The script
# fails when vendor/wine disagrees, so a Wine update can't silently pair with the wrong Mono
# (mscoree looks for a directory named after its own version and finds nothing otherwise).
#
# Which tarball: wine-mono-<v>-x86.tar.xz. Everything native in it is plain x86 / x86-64 code
# (libmono-2.0-x86_64.dll and lib/x86_64/*.dll), which is what Box64 runs, with and without a
# debugger. wine-mono-<v>-arm64.tar.xz has the same managed assemblies (byte for byte) and the
# same libmono-2.0-x86_64.dll, adds a native ARM64 runtime (libmono-2.0-arm64.dll, lib/arm64),
# but its lib/x86_64 helpers (SDL3, FNA3D, FAudio, ...) are ARM64EC builds: native code that is
# not signed with the app (no start without a debugger) and reads the TEB through x18, which
# iOS zeroes. See docs/m4/dotnet.md, "ARM64 runtime".
#
# Checksums: WineHQ publishes none for the tarballs (addons.c only has the .msi ones), so the
# values below are those of the files as downloaded over HTTPS from dl.winehq.org on 2026-12-21.
set -euo pipefail

MONO_VERSION="11.3.0"
MONO_URL="https://dl.winehq.org/wine/wine-mono/${MONO_VERSION}"
MONO_ARM64_TAR="wine-mono-${MONO_VERSION}-arm64.tar.xz"
MONO_ARM64_SHA256="227cbeef943c71d9bbcbd9d00ea026decbc4ecfb758346f13d2a34a7fd8ecfcf"
MONO_X86_TAR="wine-mono-${MONO_VERSION}-x86.tar.xz"
MONO_X86_SHA256="54a1b0111c3fe4b785eae688af94d27e64995707ad648b6fee8000381b80d298"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DL="${ROOT}/build/downloads"
FORCE=0; ALSO_ARM64=0
for a in "$@"; do
  case "$a" in
    --force) FORCE=1 ;;
    --arm64) ALSO_ARM64=1 ;;
    -h|--help) sed -n 2,26p "$0"; exit 0 ;;
    *) echo "usage: $0 [--force] [--arm64]" >&2; exit 2 ;;
  esac
done

# The Wine this is for must want exactly this version.
for f in dlls/mscoree/mscoree_private.h:WINE_MONO_VERSION dlls/appwiz.cpl/addons.c:MONO_VERSION; do
  file="${ROOT}/vendor/wine/${f%%:*}"; macro="${f##*:}"
  [[ -f "${file}" ]] || continue
  want="$(sed -n "s/^#define ${macro} \"\(.*\)\"/\1/p" "${file}" | head -1)"
  if [[ "${want}" != "${MONO_VERSION}" ]]; then
    echo "error: vendor/wine ${f%%:*} wants Wine Mono ${want}, this script pins ${MONO_VERSION}" >&2
    exit 1
  fi
done

fetch() { # tarball sha256 destination-directory
  local tar="$1" sha="$2" dest="$3" have tmp
  if [[ ${FORCE} -eq 0 && -f "${dest}/.winios-sha256" && "$(cat "${dest}/.winios-sha256")" == "${sha}" ]]; then
    echo "Wine Mono ${MONO_VERSION} (${tar}) already present at ${dest#${ROOT}/}"
    return 0
  fi
  mkdir -p "${DL}"
  if [[ ! -f "${DL}/${tar}" || "$(shasum -a 256 "${DL}/${tar}" | cut -d' ' -f1)" != "${sha}" ]]; then
    echo "downloading ${MONO_URL}/${tar}"
    curl -fL --retry 3 -A curl -o "${DL}/${tar}.part" "${MONO_URL}/${tar}"
    mv "${DL}/${tar}.part" "${DL}/${tar}"
  fi
  have="$(shasum -a 256 "${DL}/${tar}" | cut -d' ' -f1)"
  if [[ "${have}" != "${sha}" ]]; then
    echo "error: ${tar} has sha256 ${have}, expected ${sha}" >&2
    exit 1
  fi
  # Unpack into a new, empty directory and move the one top-level folder into place.
  tmp="$(mktemp -d "${ROOT}/vendor/.wine-mono-unpack.XXXXXX")"
  tar -xJf "${DL}/${tar}" -C "${tmp}"
  [[ -f "${tmp}/wine-mono-${MONO_VERSION}/bin/libmono-2.0-x86_64.dll" ]] \
    || { echo "error: ${tar} has no wine-mono-${MONO_VERSION}/bin/libmono-2.0-x86_64.dll" >&2; rm -rf "${tmp}"; exit 1; }
  rm -rf "${dest}"
  mv "${tmp}/wine-mono-${MONO_VERSION}" "${dest}"
  rmdir "${tmp}"
  echo "${sha}" > "${dest}/.winios-sha256"
  echo "Wine Mono ${MONO_VERSION} unpacked to ${dest#${ROOT}/} ($(du -sh "${dest}" | cut -f1))"
}

mkdir -p "${ROOT}/vendor"
fetch "${MONO_X86_TAR}" "${MONO_X86_SHA256}" "${ROOT}/vendor/wine-mono-${MONO_VERSION}"
if [[ ${ALSO_ARM64} -eq 1 ]]; then
  fetch "${MONO_ARM64_TAR}" "${MONO_ARM64_SHA256}" "${ROOT}/vendor/wine-mono-${MONO_VERSION}-arm64"
fi
