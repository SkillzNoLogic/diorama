#!/usr/bin/env bash
# Rebuilds build/celeste64 (git-ignored) from the owner's Celeste folder: a copy of the game
# that Wine Mono runs as a 64-bit .NET program (docs/m4/celeste64.md). The original folder is
# only read. Nothing of the game, and no third-party binary, goes into the repository.
#
#   scripts/prepare-celeste64.sh [--src DIR] [--out DIR]
#
#   --src  the game folder (default ~/Downloads/Celeste, else ~/Downloads/Celeste-SteamRIP.com/Celeste)
#   --out  default build/celeste64 (wiped and rebuilt)
#
# What it does:
#   1. copies Celeste.exe, Celeste.exe.config, Steamworks.NET.dll and Content/ (APFS clones, so
#      the 1.1 GB of content take no extra space), and nothing else: not the 32-bit native DLLs
#      (fmod.dll, fmodstudio.dll, CSteamworks.dll: a 64-bit process cannot load them), not
#      steam_api.dll / steam_api.dll.bak / steam_interfaces.txt / steam_settings/ (this copy's
#      steam_api.dll is not Valve's: never used), not the soundtrack folder, not error_log.txt;
#   2. clears 32BITREQUIRED (and 32BITPREFERRED) in Celeste.exe and Steamworks.NET.dll
#      (scripts/corflags.py; both are IL-only and not strong-name signed), so that Wine runs the
#      program as an x86-64 process (server/mapping.c ComPlusNativeReady, WiniOS patch 0011);
#   3. writes build/celeste64.MANIFEST.txt (hashes before and after).
#
# STOPPED HERE ON PURPOSE (docs/m4/celeste64.md section 2): the Steam build of Celeste ends in
# Celeste.Main unless SteamAPI.RestartAppIfNecessary(504230) returns false and SteamAPI.Init()
# returns true, i.e. unless a logged-in Steam client is running. There is no Steam client for
# WiniOS, and pretending one is there is not allowed (owner's rule). So no 64-bit FMOD is
# downloaded: it would not change the outcome. A DRM-free build of the game would need it.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC=""; OUT="${ROOT}/build/celeste64"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --src) SRC="$2"; shift ;;
    --out) OUT="$2"; shift ;;
    -h|--help) sed -n 2,26p "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
if [[ -z "${SRC}" ]]; then
  for d in "${HOME}/Downloads/Celeste" "${HOME}/Downloads/Celeste-SteamRIP.com/Celeste"; do
    [[ -f "${d}/Celeste.exe" ]] && { SRC="${d}"; break; }
  done
fi
[[ -n "${SRC}" && -f "${SRC}/Celeste.exe" && -d "${SRC}/Content" ]] || { echo "error: no Celeste folder (--src DIR)" >&2; exit 1; }
case "${OUT}" in "${ROOT}/build/"*) ;; *) echo "error: --out must be under build/ (git-ignored)" >&2; exit 1 ;; esac

# The files this was worked out on (Celeste 1.4.0.0, Steam build). Another version may work,
# but its IL was not read: warn.
KNOWN="Celeste.exe 1a1e117add967c0f26ad470a49d4ff442435209265bf1fdda623821d797e80b5
Celeste.exe.config 8cb08774b9bbbf8ec00ac48273bd883a9f1b034e7566f94824299807dd61939a
Steamworks.NET.dll 6c6b307e907294003014da3ed4610e362a9b6ee4093a20e514b0e23454da3085"
while read -r f want; do
  [[ -f "${SRC}/${f}" ]] || { echo "error: ${SRC}/${f} missing" >&2; exit 1; }
  h="$(shasum -a 256 "${SRC}/${f}" | cut -d' ' -f1)"
  [[ "${h}" == "${want}" ]] || echo "warning: ${f} differs from the inspected 1.4.0.0 file (${h})" >&2
done <<< "${KNOWN}"

rm -rf "${OUT}"
mkdir -p "${OUT}"
for f in Celeste.exe Celeste.exe.config Steamworks.NET.dll; do cp -c "${SRC}/${f}" "${OUT}/${f}"; done
cp -Rc "${SRC}/Content" "${OUT}/Content"
chmod -R u+w "${OUT}"

python3 -I "${ROOT}/scripts/corflags.py" --clear-32bit "${OUT}/Celeste.exe" "${OUT}/Steamworks.NET.dll"

MAN="${OUT}.MANIFEST.txt"
{
  echo "# build/celeste64 made $(date '+%Y-%m-%d %H:%M') by scripts/prepare-celeste64.sh from ${SRC/#${HOME}/~}"
  echo "## originals (sha256)"
  (cd "${SRC}" && shasum -a 256 Celeste.exe Celeste.exe.config Steamworks.NET.dll)
  echo "## copy (sha256)"
  (cd "${OUT}" && shasum -a 256 Celeste.exe Celeste.exe.config Steamworks.NET.dll)
  echo "## headers"
  python3 -I "${ROOT}/scripts/corflags.py" "${OUT}/Celeste.exe" "${OUT}/Steamworks.NET.dll" | sed "s|${OUT}/||"
  echo "## size"
  echo "$(find "${OUT}" -type f | wc -l | tr -d ' ') files, $(du -sk "${OUT}" | cut -f1) KB"
  echo "## left out: native 32-bit fmod.dll fmodstudio.dll CSteamworks.dll; steam_api.dll(.bak), steam_interfaces.txt, steam_settings/, soundtrack, error_log.txt"
} > "${MAN}"
cat "${MAN}"
echo "note: the Steam build cannot start without a running Steam client (docs/m4/celeste64.md section 2)" >&2
