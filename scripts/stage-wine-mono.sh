#!/usr/bin/env bash
# Stages Wine Mono (the .NET runtime, docs/m4/dotnet.md) into a staged Wine runtime, as the
# app bundles it once for every bottle:
#
#   <runtime>/wine/share/wine/mono/wine-mono-<version>/   the runtime, trimmed (below)
#   <runtime>/wine/share/wine/mono/prefix/                 what every bottle gets besides it:
#       drive_c/windows/Microsoft.NET/Framework64/...      (scripts/prefix-template/add-dotnet.py)
#       system.reg.add                                     (scripts/prefix-template/dotnet-system.reg)
#
# At launch App/Runtime/wi_wine.c refresh_mono() links C:\windows\mono\mono-2.0 in the bottle to
# the runtime (mscoree's first place to look) and adds the prefix part when a bottle lacks it.
#
#   scripts/stage-wine-mono.sh [--into DIR] [--mono DIR] [--wine-build DIR] [--full] [--keep-32bit]
#
#   --into        staged runtime (default: $WINE_RUNTIME, else build/wine-runtime)
#   --mono        Wine Mono directory (default: newest vendor/wine-mono-X.Y.Z, scripts/bootstrap-wine-mono.sh)
#   --wine-build  Wine build whose builtins become the Microsoft.NET placeholder files
#                 (default: $WINE_BUILD, else build/wine-ios)
#   --full        copy everything (default: leave out what a program never loads, below)
#   --keep-32bit  keep the 32-bit runtime (bin/libmono-2.0-x86.dll, lib/x86)
# Left out by default: the reference assemblies lib/mono/*-api (only for compilers), the
# compilers and tools (lib/mono/4.5/*.exe, Roslyn Microsoft.CodeAnalysis.*: a program could only
# start them as a child process, which the app can't run), xbuild/msbuild, lldb, the MSI in
# support/, and the 32-bit half (no 32-bit programs yet). Sizes go to MONO-MANIFEST.txt.
# Mono's files are x86-64 PE code run by Box64: nothing here is signed or primed.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RT="${WINE_RUNTIME:-${ROOT}/build/wine-runtime}"
MONO="$(ls -d "${ROOT}"/vendor/wine-mono-*.*.[0-9] 2>/dev/null | sort | tail -1 || true)"
WB="${WINE_BUILD:-${ROOT}/build/wine-ios}"
FULL=0; KEEP32=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --into) RT="$2"; shift ;;
    --mono) MONO="$2"; shift ;;
    --wine-build) WB="$2"; shift ;;
    --full) FULL=1 ;;
    --keep-32bit) KEEP32=1 ;;
    -h|--help) sed -n 2,26p "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
[[ -n "${MONO}" && -f "${MONO}/bin/libmono-2.0-x86_64.dll" ]] || {
  echo "error: no Wine Mono (scripts/bootstrap-wine-mono.sh, or --mono DIR)" >&2; exit 1; }
[[ -d "${RT}/wine" ]] || { echo "error: no staged runtime at ${RT} (scripts/stage-wine-runtime.sh)" >&2; exit 1; }
NAME="$(basename "${MONO}")"
case "${NAME}" in wine-mono-*) ;; *) echo "error: ${MONO}: the directory must be named wine-mono-<version>" >&2; exit 1 ;; esac
DST="${RT}/wine/share/wine/mono"
rm -rf "${DST}"
mkdir -p "${DST}"

EXCL=()
if [[ ${FULL} -eq 0 ]]; then
  EXCL+=(--exclude '/lib/mono/*-api' --exclude '/lib/mono/xbuild' --exclude '/lib/mono/xbuild-frameworks'
         --exclude '/lib/mono/msbuild' --exclude '/lib/mono/lldb' --exclude '/lib/mono/4.5/*.exe'
         --exclude '/lib/mono/4.5/*.exe.config' --exclude '/lib/mono/4.5/Microsoft.CodeAnalysis*'
         --exclude '/lib/mono/4.5/MSBuild' --exclude '/lib/mono/4.5/*.targets' --exclude '/lib/mono/4.5/*.tasks'
         --exclude '/lib/mono/4.5/*.rsp' --exclude '/support')
  [[ ${KEEP32} -eq 1 ]] || EXCL+=(--exclude '/bin/libmono-2.0-x86.dll' --exclude '/lib/x86')
fi
rsync -a ${EXCL[@]+"${EXCL[@]}"} "${MONO}/" "${DST}/${NAME}/"
python3 -I "${ROOT}/scripts/prefix-template/add-dotnet.py" overlay "${DST}/prefix" --mono "${MONO}" --wine-build "${WB}"

MAN="${DST}/MONO-MANIFEST.txt"
{
  echo "# Wine Mono staged $(date '+%Y-%m-%d %H:%M') from ${MONO#${ROOT}/} ($([[ ${FULL} -eq 1 ]] && echo full || echo trimmed)$([[ ${KEEP32} -eq 1 ]] && echo ', with 32-bit'))"
  echo "source: $(du -sk "${MONO}" | cut -f1) KB, $(find "${MONO}" -type f | wc -l | tr -d ' ') files"
  echo "staged: $(du -sk "${DST}/${NAME}" | cut -f1) KB, $(find "${DST}/${NAME}" -type f | wc -l | tr -d ' ') files; prefix part $(du -sk "${DST}/prefix" | cut -f1) KB"
  (cd "${DST}/${NAME}" && du -sk bin etc lib/* 2>/dev/null)
} > "${MAN}"
cat "${MAN}"
