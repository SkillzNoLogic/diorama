#!/usr/bin/env bash
# Runs the .NET test programs under the macOS host Wine with Wine Mono reached the way the app
# reaches it (docs/m4/dotnet.md): a fresh copy of the prefix template, C:\windows\mono\mono-2.0
# a symbolic link to the Mono files outside the prefix, the .NET registry keys and files
# (scripts/prefix-template/add-dotnet.py apply) added as wi_wine.c tops up an old bottle, the
# program copied to C:\Programs\dotnet\ and started by its C:\ path.
# WINE_HOST=<host Wine build> (default build/wine-host-display; build/wine-host-dotnet has the
# AnyCPU change of docs/m4/dotnet.md section 4).
#
#   tests/pe-dotnet/host-run.sh [--box64ec <dll>] [--mono <dir>] [--timeout <s>] [--keep]
#                               [--no-topup] [--log-all] <exe> [args...]
#
#   <exe>       a file in tests/pe-dotnet/build/ (dnhello-x64.exe, ...) or a path
#   --box64ec   box64ec.dll built for the host Wine (default build/box64-host-perf/arm64ec/box64ec.dll,
#               docs/perf/benchmarks.md section 3); never one built for the device
#   --mono      Wine Mono directory (default: the newest vendor/wine-mono-X.Y.Z; a staged
#               <runtime>/wine/share/wine/mono/wine-mono-X.Y.Z works too)
#   --no-topup  only the link, no registry keys or Microsoft.NET files
#   --keep      keep the prefix (build/dotnet-host/prefix) afterwards
# Environment passes through: BOX64_DYNAREC=0 (interpreter), WINE_MONO_AOT=interp (Mono's own
# interpreter), WINE_MONO_TRACE, WINE_MONO_VERBOSE, WINEDEBUG, DNHELLO_BENCH_MS, ...
# Uses build/wine-host-display read-only (tests/pe-gui/host/run-wine.sh builds it) and its own
# work directory build/dotnet-host/. Full log: build/dotnet-host/<name>.log
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
CLONE="${WINE_HOST:-${ROOT}/build/wine-host-display}"
WORK="${ROOT}/build/dotnet-host"
TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
BOX64EC="${ROOT}/build/box64-host-perf/arm64ec/box64ec.dll"
MONO="$(ls -d "${ROOT}"/vendor/wine-mono-*.*.[0-9] 2>/dev/null | sort | tail -1)"
TIMEOUT=300; KEEP=0; TOPUP=1; LOG_ALL=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --box64ec) BOX64EC="$2"; shift ;;
    --mono) MONO="$2"; shift ;;
    --timeout) TIMEOUT="$2"; shift ;;
    --keep) KEEP=1 ;;
    --no-topup) TOPUP=0 ;;
    --log-all) LOG_ALL=1 ;;
    -h|--help) sed -n 2,23p "$0"; exit 0 ;;
    -*) echo "unknown option $1" >&2; exit 2 ;;
    *) break ;;
  esac
  shift
done
[[ $# -ge 1 ]] || { sed -n 2,23p "$0" >&2; exit 2; }
EXE="$1"; shift
[[ -f "${EXE}" ]] || EXE="${HERE}/build/${EXE}"
[[ -f "${EXE}" ]] || { echo "error: no ${EXE} (tests/pe-dotnet/build.sh)" >&2; exit 1; }
[[ -x "${CLONE}/wine" ]] || { echo "error: no host Wine at ${CLONE#${ROOT}/}" >&2; exit 1; }
[[ -f "${MONO}/bin/libmono-2.0-x86_64.dll" ]] || { echo "error: no Wine Mono at ${MONO}" >&2; exit 1; }
[[ -f "${BOX64EC}" ]] || { echo "error: no ${BOX64EC}" >&2; exit 1; }

WINE="${CLONE}/wine"; SERVER="${CLONE}/server/wineserver"
mkdir -p "${WORK}/home"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
unset DISPLAY
export WINEPREFIX="${WORK}/prefix"
stop_server() { "${SERVER}" -k 2>/dev/null || true; "${SERVER}" -w 2>/dev/null || true; }
trap stop_server EXIT

stop_server
rm -rf "${WINEPREFIX}"
cp -Rc "${TEMPLATE}" "${WINEPREFIX}"
cp "${BOX64EC}" "${WINEPREFIX}/drive_c/windows/system32/box64ec.dll"
# what wi_wine.c refresh_mono() does at every launch
mkdir -p "${WINEPREFIX}/drive_c/windows/mono"
ln -s "${MONO}" "${WINEPREFIX}/drive_c/windows/mono/mono-2.0"
if [[ ${TOPUP} -eq 1 ]]; then
  # a staged runtime has the overlay next to Mono (scripts/stage-wine-mono.sh); else build it
  if [[ -f "$(dirname "${MONO}")/prefix/system.reg.add" ]]; then OV=(--overlay "$(dirname "${MONO}")/prefix"); else OV=(--mono "${MONO}"); fi
  python3 -I "${ROOT}/scripts/prefix-template/add-dotnet.py" apply "${WINEPREFIX}" "${OV[@]}"
fi
mkdir -p "${WINEPREFIX}/drive_c/Programs/dotnet"
cp "${EXE}" "${WINEPREFIX}/drive_c/Programs/dotnet/"
name="$(basename "${EXE}" .exe)"
mode="$([[ "${BOX64_DYNAREC:-1}" == 0 ]] && echo interp || echo dynarec)"
log="${WORK}/${name}.${mode}.log"
start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
status=0
(cd "${WINEPREFIX}/drive_c" && perl -e 'alarm shift; exec @ARGV' "${TIMEOUT}" "${WINE}" "C:\\Programs\\dotnet\\$(basename "${EXE}")" "$@") > "${log}" 2>&1 || status=$?
wall=$(perl -MTime::HiRes=time -e 'printf "%.1f", time - $ARGV[0]' "${start}")
stop_server
echo "# ${name}: Mac host Wine, box64ec ${mode}, Mono ${MONO#${ROOT}/}, wall ${wall} s, exit ${status}"
if [[ ${LOG_ALL} -eq 1 ]]; then cat "${log}"; else grep -aE '^\[(dotnet|winforms|xna)\]' "${log}" || true; fi
[[ ${KEEP} -eq 1 ]] || rm -rf "${WINEPREFIX}"
if [[ ${status} -ne 0 ]]; then
  echo "FAILED ${name}: exit ${status}, log ${log#${ROOT}/}" >&2
  grep -a 'err:' "${log}" | head -8 >&2 || true
  exit 1
fi
