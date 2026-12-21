#!/usr/bin/env bash
# Fetch a dated Mozilla CA bundle from curl.se (https://curl.se/docs/caextract.html) into
# scripts/root-certs/cacert-<date>.pem, checked against a pinned SHA-256.
# stage-wine-runtime.sh ships the newest cacert-*.pem as wine/share/wine/ca-certificates.crt;
# crypt32 (patches/wine/apps/0031) syncs every bottle's ROOT store with it. docs/m5/root-certificates.md
#
#   scripts/root-certs/update-ca-bundle.sh                 verify/fetch the pinned bundle below
#   scripts/root-certs/update-ca-bundle.sh <date> <sha256>  fetch another dated bundle (YYYY-MM-DD);
#       take the hash from https://curl.se/ca/cacert-<date>.pem.sha256 and compare it with a
#       second source (e.g. the Mozilla certdata date in the file header), then update PIN_* here.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PIN_DATE=2026-12-03
PIN_SHA256=e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12
DATE="${1:-$PIN_DATE}" SHA="${2:-$PIN_SHA256}"
OUT="${HERE}/cacert-${DATE}.pem"
if [[ ! -f "${OUT}" ]]; then
  tmp="$(mktemp -d)"; trap 'rm -rf "${tmp}"' EXIT
  curl -fsSL --proto =https -o "${tmp}/cacert.pem" "https://curl.se/ca/cacert-${DATE}.pem"
  mv "${tmp}/cacert.pem" "${OUT}.part"
  if [[ "$(shasum -a 256 "${OUT}.part" | cut -d' ' -f1)" != "${SHA}" ]]; then
    echo "error: SHA-256 mismatch for cacert-${DATE}.pem" >&2; rm -f "${OUT}.part"; exit 1
  fi
  mv "${OUT}.part" "${OUT}"
fi
[[ "$(shasum -a 256 "${OUT}" | cut -d' ' -f1)" == "${SHA}" ]] || { echo "error: ${OUT} does not match ${SHA}" >&2; exit 1; }
echo "ok: ${OUT#${HERE}/} ($(grep -c 'BEGIN CERTIFICATE' "${OUT}") certificates, $(sed -n 's/^## Certificate data from Mozilla as of: //p' "${OUT}"))"
