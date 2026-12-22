#!/usr/bin/env bash
# Run pe-atomics under a macOS host Wine (ARM64EC + box64ec, Mac only).
#
#   tests/pe-atomics/host-run.sh [--wine <build dir>] [--box64ec <dll>] [--exe <exe>] [--tag <name>] [args...]
#
#   --wine      a host Wine build tree (default build/wine-host, the one docs/m5/steam.md used;
#               build/ma-wine-host is the one with the misaligned-atomics patches)
#   --box64ec   box64ec.dll built for the host Wine (default build/box64-host-perf/arm64ec/box64ec.dll)
#   --exe       default tests/pe-atomics/build/atomics-x86_64.exe
#   --tag       log name (default: wine dir name + dynarec/interp)
#   args        passed to the program (a test name and offset, or nothing for all cases)
# Environment passes through: BOX64_DYNAREC=0 for the interpreter, ATOMICS_FILTER, ATOMICS_ITERS, ...
# Work dir build/atomics-host/: a fresh copy of build/prefix-template per run, own HOME and wineserver.
# stdout: the program's PASS/FAIL lines. Full log: build/atomics-host/<tag>.log
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
WB="${ROOT}/build/wine-host"
BOX64EC="${ROOT}/build/box64-host-perf/arm64ec/box64ec.dll"
EXE="${HERE}/build/atomics-x86_64.exe"
TAG=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --wine) WB="$(cd "$2" && pwd)"; shift ;;
    --box64ec) BOX64EC="$2"; shift ;;
    --exe) EXE="$2"; shift ;;
    --tag) TAG="$2"; shift ;;
    -h|--help) sed -n 2,15p "$0"; exit 0 ;;
    *) break ;;
  esac
  shift
done
[[ -x "${WB}/wine" ]] || { echo "error: no Wine at ${WB}" >&2; exit 1; }
[[ -f "${EXE}" ]] || "${HERE}/build.sh" >/dev/null
MODE="$([[ "${BOX64_DYNAREC:-1}" == 0 ]] && echo interp || echo dynarec)"
TAG="${TAG:-$(basename "${WB}").${MODE}}"
WORK="${ROOT}/build/atomics-host"
mkdir -p "${WORK}/home"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINEPREFIX="${WORK}/prefix-${TAG}"
unset DISPLAY
rm -rf "${WINEPREFIX}"
mkdir -p "${WINEPREFIX}"; cp -Rc "${ROOT}/build/prefix-template/." "${WINEPREFIX}/"
cp "${BOX64EC}" "${WINEPREFIX}/drive_c/windows/system32/box64ec.dll"
cp "${EXE}" "${WINEPREFIX}/drive_c/atomics.exe"
stop_server() { "${WB}/server/wineserver" -k 2>/dev/null || true; "${WB}/server/wineserver" -w 2>/dev/null || true; }
trap stop_server EXIT
status=0
perl -e 'alarm shift; exec @ARGV' "${TIMEOUT:-1500}" "${WB}/wine" 'C:\atomics.exe' "$@" > "${WORK}/${TAG}.log" 2>&1 || status=$?
echo "# ${TAG}: $(basename "${WB}"), box64ec ${MODE} ($(basename "$(dirname "$(dirname "${BOX64EC}")")")), $(date '+%Y-%m-%d %H:%M'), exit ${status}"
grep -a -E '^(PASS|FAIL|\[atomics\])' "${WORK}/${TAG}.log" || true
exit ${status}
