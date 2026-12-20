#!/usr/bin/env bash
# Fetch the pinned Box64 source into vendor/box64 (shallow fetch of one commit) and
# put WiniOS's patches (patches/box64/*.patch) on top as commits of branch
# winios/jit-split; for reference only (not built), the pinned FEX source into vendor/fex.
# Idempotent: does nothing for a repo that already contains its pinned commit.
# Usage: scripts/bootstrap-box64.sh [--force] [--no-fex]
set -euo pipefail

# Box64: snapshot of upstream main (2026-12-19, "Made BX64_NODYNAREC multi-range...").
# Re-pinned from tag v0.4.5-2 (76a690cf) to pick up 141 commits, ~20 of them Box64EC/WoA
# fixes plus the dynarec emission/allocation split (#4905) the W^X port builds on.
# See docs/m2/box64ec-port.md. BOX64_TAG is only a label (main has no tag here).
BOX64_TAG="main@2026-12-19"
BOX64_COMMIT="3f6699e5c763aa68bce9b86f81410b4bbd789918"
BOX64_BRANCH="winios/jit-split"
BOX64_URL="https://github.com/ptitSeb/box64"

# FEX: reference for the ARM64EC/WoW64 DLL design (libarm64ecfex.dll / libwow64fex.dll).
FEX_TAG="FEX-2612.1"
FEX_COMMIT="89de358992ff7d14a789010f320d067866d9697d"
FEX_URL="https://github.com/FEX-Emu/FEX"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FORCE=0; WANT_FEX=1
for a in "$@"; do
  case "$a" in
    --force) FORCE=1 ;;
    --no-fex) WANT_FEX=0 ;;
    *) echo "usage: $0 [--force] [--no-fex]" >&2; exit 2 ;;
  esac
done

fetch() { # name tag commit url dest
  local name="$1" tag="$2" commit="$3" url="$4" dest="$5" have
  if [[ ${FORCE} -eq 0 && -d "${dest}/.git" ]]; then
    have="$(git -C "${dest}" rev-parse HEAD 2>/dev/null || true)"
    if [[ "${have}" == "${commit}" ]]; then
      echo "${name} ${tag} (${have}) already present at ${dest}"
      return 0
    fi
    echo "${dest} is at ${have:-?}, not ${tag}; re-fetching"
    git -C "${dest}" fetch --depth 1 origin "refs/tags/${tag}:refs/tags/${tag}"
    git -C "${dest}" checkout -q --detach "${tag}^{commit}"
  else
    rm -rf "${dest}"
    git clone --depth 1 --branch "${tag}" -c advice.detachedHead=false "${url}" "${dest}"
  fi
  have="$(git -C "${dest}" rev-parse HEAD)"
  if [[ "${have}" != "${commit}" ]]; then
    echo "error: ${name} ${tag} resolved to ${have}, expected ${commit} (tag moved?)" >&2
    exit 1
  fi
  echo "${name} ${tag} at ${have} in ${dest}"
}

fetch_commit() { # name commit url dest  (shallow fetch of one commit by SHA)
  local name="$1" commit="$2" url="$3" dest="$4"
  if [[ ${FORCE} -eq 0 && -d "${dest}/.git" ]] && git -C "${dest}" cat-file -e "${commit}^{commit}" 2>/dev/null; then
    echo "${name} ${commit} already present in ${dest} (branch $(git -C "${dest}" branch --show-current))"
    return 1
  fi
  if [[ ${FORCE} -eq 1 || ! -d "${dest}/.git" ]]; then
    rm -rf "${dest}"; git init -q "${dest}"; git -C "${dest}" remote add origin "${url}"
  fi
  git -C "${dest}" fetch --depth 1 origin "${commit}"
  git -C "${dest}" checkout -q -B "${BOX64_BRANCH}" "${commit}"
  echo "${name} ${commit} in ${dest}"
}

if fetch_commit Box64 "${BOX64_COMMIT}" "${BOX64_URL}" "${ROOT}/vendor/box64"; then
  shopt -s nullglob
  pats=("${ROOT}"/patches/box64/*.patch)
  shopt -u nullglob
  if [[ ${#pats[@]} -gt 0 ]]; then
    git -C "${ROOT}/vendor/box64" -c user.name=winios -c user.email=winios@localhost am -q "${pats[@]}"
    echo "applied ${#pats[@]} patches as commits on ${BOX64_BRANCH}"
  fi
fi
if [[ ${WANT_FEX} -eq 1 ]]; then
  fetch FEX "${FEX_TAG}" "${FEX_COMMIT}" "${FEX_URL}" "${ROOT}/vendor/fex"
fi
