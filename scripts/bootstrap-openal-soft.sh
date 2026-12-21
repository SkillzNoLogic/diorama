#!/usr/bin/env bash
# Fetch the pinned OpenAL Soft source (LGPL-2.0-or-later) into vendor/openal-soft-<version>.
# Wine has no openal32.dll; scripts/build-openal-soft.sh builds OpenAL Soft as a Windows DLL
# whose WASAPI backend goes through Wine's mmdevapi into the iOS sound driver
# (docs/m4/audio.md, section 7).
#
#   scripts/bootstrap-openal-soft.sh [--force]
#
# Source: the tag's archive from https://github.com/kcat/openal-soft, checked against the
# SHA-256 below (computed when it was pinned; GitHub archives are normally byte-stable).
# Licence for the acknowledgements screen: vendor/openal-soft-<version>/COPYING.
set -euo pipefail

OALS_VERSION="1.25.2"       # 2026-05-12
OALS_URL="https://github.com/kcat/openal-soft/archive/refs/tags/${OALS_VERSION}.tar.gz"
OALS_SHA256="fb27e5839aa11f0e5b9d33756965291fad5d6909ab928ea1f796f4a1a6877894"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${ROOT}/vendor/openal-soft-${OALS_VERSION}"
DL="${ROOT}/build/downloads"
TAR="${DL}/openal-soft-${OALS_VERSION}.tar.gz"
FORCE=0
for a in "$@"; do
  case "$a" in
    --force) FORCE=1 ;;
    -h|--help) sed -n 2,11p "$0"; exit 0 ;;
    *) echo "unknown option $a" >&2; exit 2 ;;
  esac
done

if [[ ${FORCE} -eq 0 && -f "${DEST}/CMakeLists.txt" ]]; then
  echo "vendor/openal-soft-${OALS_VERSION} is there"; exit 0
fi
mkdir -p "${DL}"
[[ -f "${TAR}" ]] || curl -sSfL -A "generic-client" -o "${TAR}" "${OALS_URL}"
echo "${OALS_SHA256}  ${TAR}" | shasum -a 256 -c - >/dev/null || { echo "error: checksum mismatch for ${TAR}" >&2; exit 1; }
rm -rf "${DEST}"
mkdir -p "${DEST}"
tar -xzf "${TAR}" -C "${DEST}" --strip-components=1
for p in "${ROOT}"/patches/openal-soft/*.patch; do
  patch -s -p1 -d "${DEST}" < "${p}" || { echo "error: ${p#${ROOT}/} does not apply" >&2; exit 1; }
done
# not VERSION: the source root is an include directory and APFS ignores case (<version>)
echo "${OALS_VERSION}" > "${DEST}/.winios-version"
echo "ok: vendor/openal-soft-${OALS_VERSION}"
