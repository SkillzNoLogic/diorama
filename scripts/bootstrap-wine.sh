#!/usr/bin/env bash
# Fetch the pinned upstream Wine source into vendor/wine (shallow clone of a tag).
# Idempotent: does nothing if vendor/wine is already at the pinned tag/commit.
# Usage: scripts/bootstrap-wine.sh [--force]
set -euo pipefail

WINE_TAG="wine-12.0-rc3"
# Commit the (annotated) tag pointed to when pinned; verified after checkout.
WINE_COMMIT="c8cb72863a2413b76c292ed9f2bd79cfcd1ecb32"
WINE_URL="https://gitlab.winehq.org/wine/wine.git"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${ROOT}/vendor/wine"

current_commit() { git -C "${DEST}" rev-parse HEAD 2>/dev/null || true; }

if [[ "${1:-}" != "--force" && -d "${DEST}/.git" ]]; then
  have="$(current_commit)"
  if [[ -n "${have}" && "$(git -C "${DEST}" describe --tags --exact-match 2>/dev/null || true)" == "${WINE_TAG}" ]]; then
    if [[ -z "${WINE_COMMIT}" || "${have}" == "${WINE_COMMIT}" ]]; then
      echo "Wine ${WINE_TAG} (${have}) already present at ${DEST}"
      exit 0
    fi
  fi
  echo "vendor/wine exists but is not at ${WINE_TAG}; re-fetching"
  git -C "${DEST}" fetch --depth 1 origin "refs/tags/${WINE_TAG}:refs/tags/${WINE_TAG}"
  git -C "${DEST}" checkout -q --detach "${WINE_TAG}"
else
  rm -rf "${DEST}"
  git clone --depth 1 --branch "${WINE_TAG}" -c advice.detachedHead=false "${WINE_URL}" "${DEST}"
fi

have="$(current_commit)"
if [[ -n "${WINE_COMMIT}" && "${have}" != "${WINE_COMMIT}" ]]; then
  echo "error: ${WINE_TAG} resolved to ${have}, expected ${WINE_COMMIT} (tag moved?)" >&2
  exit 1
fi
echo "Wine ${WINE_TAG} at ${have} in ${DEST}"
