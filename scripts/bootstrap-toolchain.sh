#!/usr/bin/env bash
# Download and install the pinned llvm-mingw toolchain (macOS universal, UCRT)
# into vendor/llvm-mingw. Idempotent: does nothing if the pinned version is
# already installed. Usage: scripts/bootstrap-toolchain.sh [--force]
set -euo pipefail

LLVM_MINGW_VERSION="20261215"
LLVM_MINGW_SHA256="b4351e7d29b9b0a706802a29e9006b0c617e06608d8d781d521d463c783bf46c"
LLVM_MINGW_NAME="llvm-mingw-${LLVM_MINGW_VERSION}-ucrt-macos-universal"
LLVM_MINGW_URL="https://github.com/mstorsjo/llvm-mingw/releases/download/${LLVM_MINGW_VERSION}/${LLVM_MINGW_NAME}.tar.xz"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${ROOT}/vendor/llvm-mingw"
STAMP="${DEST}/.winios-version"
CACHE="${ROOT}/build/downloads"

if [[ "${1:-}" != "--force" && -x "${DEST}/bin/clang" && -f "${STAMP}" \
      && "$(cat "${STAMP}")" == "${LLVM_MINGW_VERSION}" ]]; then
  echo "llvm-mingw ${LLVM_MINGW_VERSION} already installed at ${DEST}"
  exit 0
fi

mkdir -p "${CACHE}"
TARBALL="${CACHE}/${LLVM_MINGW_NAME}.tar.xz"

verify() { [[ "$(shasum -a 256 "$1" | awk '{print $1}')" == "${LLVM_MINGW_SHA256}" ]]; }

if [[ -f "${TARBALL}" ]] && verify "${TARBALL}"; then
  echo "Using cached ${TARBALL}"
else
  echo "Downloading ${LLVM_MINGW_URL}"
  curl -fL --retry 3 -o "${TARBALL}.part" "${LLVM_MINGW_URL}"
  mv "${TARBALL}.part" "${TARBALL}"
  if ! verify "${TARBALL}"; then
    echo "error: sha256 mismatch for ${TARBALL}" >&2
    rm -f "${TARBALL}"
    exit 1
  fi
fi

TMP="$(mktemp -d "${ROOT}/vendor/.llvm-mingw.XXXXXX")"
trap 'rm -rf "${TMP}"' EXIT
tar -xJf "${TARBALL}" -C "${TMP}"
[[ -x "${TMP}/${LLVM_MINGW_NAME}/bin/clang" ]] || { echo "error: unexpected tarball layout" >&2; exit 1; }
# Downloaded via curl, so no quarantine xattr is expected; clear it anyway.
xattr -rd com.apple.quarantine "${TMP}/${LLVM_MINGW_NAME}" 2>/dev/null || true
echo "${LLVM_MINGW_VERSION}" > "${TMP}/${LLVM_MINGW_NAME}/.winios-version"

rm -rf "${DEST}"
mv "${TMP}/${LLVM_MINGW_NAME}" "${DEST}"
echo "Installed llvm-mingw ${LLVM_MINGW_VERSION} at ${DEST}"
"${DEST}/bin/clang" --version | head -1
