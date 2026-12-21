#!/usr/bin/env bash
# Fetch the pinned MoltenVK release (Vulkan on Metal; Apache-2.0) into vendor/MoltenVK.
# docs/m4/graphics.md says how it is used: the app embeds the dynamic iOS framework, and
# Wine's win32u.so loads it by name ("@rpath/MoltenVK.framework/MoltenVK").
#
#   scripts/bootstrap-moltenvk.sh [--force] [--macos]
#
#   --macos  also fetch the macOS build (libMoltenVK.dylib) that the host tests use
#            (tests/gfx-host/run.sh). Not needed for the app.
#   --force  fetch and unpack again even if vendor/MoltenVK has the pinned version.
#
# Result:
#   vendor/MoltenVK/VERSION                      the pinned tag
#   vendor/MoltenVK/LICENSE                      Apache-2.0 (bundled into the app for the
#                                                acknowledgements screen)
#   vendor/MoltenVK/include/{vulkan,MoltenVK,vk_video}/   headers of this release
#   vendor/MoltenVK/ios/MoltenVK.xcframework     dynamic framework, ios-arm64 (device only:
#                                                the release has no simulator slice)
#   vendor/MoltenVK/ios/libMoltenVK.a            static library, ios-arm64 (not used; kept
#                                                for experiments)
#   vendor/MoltenVK/macos/libMoltenVK.dylib      with --macos (universal arm64 + x86_64)
#
# Official release binaries from https://github.com/KhronosGroup/MoltenVK/releases, checked
# against the SHA-256 below (the digests GitHub publishes for the release assets).
set -euo pipefail

MVK_TAG="v1.4.2"            # 2026-07-24, Vulkan 1.4
MVK_URL="https://github.com/KhronosGroup/MoltenVK/releases/download/${MVK_TAG}"
MVK_IOS_SHA256="b5d947b1660e6e9fed40b9cd2387e160aaab9e80b775c0cef7e14059405178c1"     # MoltenVK-ios.tar
MVK_MACOS_SHA256="f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e"   # MoltenVK-macos.tar

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${ROOT}/vendor/MoltenVK"
DL="${ROOT}/build/downloads"
FORCE=0; MACOS=0
for a in "$@"; do
  case "$a" in
    --force) FORCE=1 ;;
    --macos) MACOS=1 ;;
    -h|--help) sed -n 2,24p "$0"; exit 0 ;;
    *) echo "usage: $0 [--force] [--macos]" >&2; exit 2 ;;
  esac
done

fetch() { # asset sha256 -> path of the verified file
  local asset="$1" want="$2" file="${DL}/${1%.tar}-${MVK_TAG}.tar" have
  mkdir -p "${DL}"
  if [[ -f "${file}" ]]; then
    have="$(shasum -a 256 "${file}" | cut -d' ' -f1)"
    [[ "${have}" == "${want}" ]] || rm -f "${file}"
  fi
  if [[ ! -f "${file}" ]]; then
    echo "downloading ${MVK_URL}/${asset}" >&2
    curl -fsSL --retry 3 -o "${file}.part" "${MVK_URL}/${asset}"
    have="$(shasum -a 256 "${file}.part" | cut -d' ' -f1)"
    if [[ "${have}" != "${want}" ]]; then
      rm -f "${file}.part"
      echo "error: ${asset} has SHA-256 ${have}, expected ${want}" >&2; exit 1
    fi
    mv "${file}.part" "${file}"
  fi
  echo "${file}"
}

unpack() { # tar -> fresh directory with its contents
  local dir; dir="$(mktemp -d "${ROOT}/build/moltenvk-unpack.XXXXXX")"
  tar -xf "$1" -C "${dir}"
  echo "${dir}"
}

if [[ ${FORCE} -eq 1 ]]; then rm -rf "${DEST}"; fi

if [[ "$(cat "${DEST}/VERSION" 2>/dev/null || true)" == "${MVK_TAG}" && -f "${DEST}/ios/MoltenVK.xcframework/ios-arm64/MoltenVK.framework/MoltenVK" ]]; then
  echo "MoltenVK ${MVK_TAG} (iOS) already present at ${DEST#${ROOT}/}"
else
  tarball="$(fetch MoltenVK-ios.tar "${MVK_IOS_SHA256}")"
  tmp="$(unpack "${tarball}")"
  rm -rf "${DEST}"; mkdir -p "${DEST}/ios"
  cp "${tmp}/MoltenVK/LICENSE" "${DEST}/LICENSE"
  cp -R "${tmp}/MoltenVK/MoltenVK/include" "${DEST}/include"
  cp -R "${tmp}/MoltenVK/Docs" "${DEST}/Docs"
  cp -R "${tmp}/MoltenVK/MoltenVK/dynamic/MoltenVK.xcframework" "${DEST}/ios/MoltenVK.xcframework"
  cp "${tmp}/MoltenVK/MoltenVK/static/MoltenVK.xcframework/ios-arm64/libMoltenVK.a" "${DEST}/ios/libMoltenVK.a"
  rm -rf "${tmp}"
  echo "${MVK_TAG}" > "${DEST}/VERSION"
  echo "MoltenVK ${MVK_TAG} (iOS) in ${DEST#${ROOT}/}"
fi

if [[ ${MACOS} -eq 1 ]]; then
  if [[ -f "${DEST}/macos/libMoltenVK.dylib" ]]; then
    echo "MoltenVK ${MVK_TAG} (macOS) already present"
  else
    tarball="$(fetch MoltenVK-macos.tar "${MVK_MACOS_SHA256}")"
    tmp="$(unpack "${tarball}")"
    mkdir -p "${DEST}/macos"
    cp "${tmp}/MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib" "${DEST}/macos/libMoltenVK.dylib"
    rm -rf "${tmp}"
    echo "MoltenVK ${MVK_TAG} (macOS) in ${DEST#${ROOT}/}/macos"
  fi
fi

FW="${DEST}/ios/MoltenVK.xcframework/ios-arm64/MoltenVK.framework/MoltenVK"
echo "iOS framework: $(lipo -archs "${FW}"), $(du -h "${FW}" | cut -f1 | tr -d ' '), install name $(otool -D "${FW}" | tail -1)"
