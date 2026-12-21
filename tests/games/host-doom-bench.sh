#!/usr/bin/env bash
# Crispy Doom timedemo as a real-game CPU benchmark on the macOS host Wine with a host-built
# box64ec (docs/perf/game-bench.md). Headless: SDL's dummy video and audio drivers, so no window
# is created and the host's aarch64-only wineuikit.drv is never needed. Numbers are NOT
# comparable with the device (different CPU, macOS, RWX emulation for the dynarec).
#
#   tests/games/host-doom-bench.sh [--box64ec <dll>] [--runs N] [--demo demo1] [--timeout s]
#                                  [--label text] [--keep] [-- <extra crispy-doom args>]
#
#   --box64ec   box64ec.dll built for the host Wine (default build/box64-host-perf-lto/arm64ec/box64ec.dll)
#   --runs      runs per configuration (default 3)
#   --demo      demo lump to time (default demo1; Freedoom 2 has demo1..demo3)
#   --label     free text echoed in the result line (e.g. the env vars of a sweep point)
#   --keep      keep the prefix (build/doom-bench-host/prefix) for inspection
#   extra args  after --, e.g. -noblit (skip the SDL blit) or -nodraw (game logic only)
#
# Environment variables pass through to box64ec (BOX64_DYNAREC=0, BOX64_DYNAREC_BIGBLOCK=3 ...).
# One result line per run on stdout:
#   doom <demo> run <i> gametics <g> realtics <r> fps <f> wall <s> exit <e> [label]
# Crispy ends a timedemo with I_Error("timed %i gametics in %i realtics (%f fps)"), so the exit
# status is 1 (or 255) by design; a run counts as OK when that line is in the log.
# Files: build/games/doom (scripts/prepare-doom.sh), build/wine-host-display (read-only),
# build/prefix-template; work dir build/doom-bench-host/ or $DOOM_BENCH_WORK (logs: run-<i>.log).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
CLONE="${ROOT}/build/wine-host-display"
WORK="${DOOM_BENCH_WORK:-${ROOT}/build/doom-bench-host}"
TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
GAME="${ROOT}/build/games/doom"
BOX64EC="${ROOT}/build/box64-host-perf-lto/arm64ec/box64ec.dll"
RUNS=3; DEMO=demo1; TIMEOUT=600; LABEL=""; KEEP=0; EXTRA=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --box64ec) BOX64EC="$2"; shift ;;
    --runs) RUNS="$2"; shift ;;
    --demo) DEMO="$2"; shift ;;
    --timeout) TIMEOUT="$2"; shift ;;
    --label) LABEL="$2"; shift ;;
    --keep) KEEP=1 ;;
    -h|--help) sed -n 2,23p "$0"; exit 0 ;;
    --) shift; EXTRA=("$@"); break ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
[[ -x "${CLONE}/wine" ]] || { echo "error: no host Wine at ${CLONE#${ROOT}/} (tests/pe-gui/host/run-wine.sh)" >&2; exit 1; }
[[ -f "${GAME}/crispy-doom.exe" ]] || { echo "error: no ${GAME#${ROOT}/} (scripts/prepare-doom.sh)" >&2; exit 1; }
[[ -f "${BOX64EC}" ]] || { echo "error: no such file: ${BOX64EC}" >&2; exit 1; }

WINE="${CLONE}/wine"; SERVER="${CLONE}/server/wineserver"
mkdir -p "${WORK}/home"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINIOS_SYSTEM_FONTS="${WINIOS_SYSTEM_FONTS:-0}"
unset DISPLAY
export WINEPREFIX="${WORK}/prefix"
stop_server() { "${SERVER}" -k 2>/dev/null || true; "${SERVER}" -w 2>/dev/null || true; }
cleanup() { stop_server; [[ ${KEEP} -eq 1 ]] || rm -rf "${WINEPREFIX}"; }
trap cleanup EXIT

rm -rf "${WINEPREFIX}"
cp -Rc "${TEMPLATE}" "${WINEPREFIX}"
cp "${BOX64EC}" "${WINEPREFIX}/drive_c/windows/system32/box64ec.dll"
cp -Rc "${GAME}" "${WINEPREFIX}/drive_c/doom"
CPU="$(sysctl -n machdep.cpu.brand_string 2>/dev/null || echo unknown CPU)"
echo "# Crispy Doom timedemo ${DEMO}, Mac host Wine (${CPU}), box64ec ${BOX64EC#${ROOT}/}," \
     "BOX64_* = [$(env | grep '^BOX64_' | sort | tr '\n' ' ' | sed 's/ $//')], $(date '+%Y-%m-%d %H:%M')," \
     "load $(sysctl -n vm.loadavg | tr -d '{}' | awk '{print $1}')"

rc=0
for ((i = 1; i <= RUNS; i++)); do
  log="${WORK}/run-${i}.log"
  # Wine drops SDL_VIDEODRIVER / SDL_AUDIODRIVER from the Unix environment (is_ignored_env_var in
  # ntdll/unix/env.c), so they go into HKCU\Environment, which Wine adds to every new process.
  # This first wine start also brings up the wineserver, which stays up between runs.
  if [[ ${i} -eq 1 ]]; then
    for v in SDL_VIDEODRIVER SDL_AUDIODRIVER; do
      "${WINE}" reg add 'HKCU\Environment' /v "${v}" /d dummy /f >/dev/null 2>&1
    done
  fi
  start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
  status=0
  (cd "${WINEPREFIX}/drive_c/doom" && perl -e 'alarm shift; exec @ARGV' "${TIMEOUT}" "${WINE}" crispy-doom.exe \
      -iwad freedoom2.wad -timedemo "${DEMO}" -nosound -nogui ${EXTRA[@]+"${EXTRA[@]}"} > "${log}" 2>&1) || status=$?
  wall=$(perl -MTime::HiRes=time -e 'printf "%.1f", time - $ARGV[0]' "${start}")
  line="$(grep -a -o 'timed [0-9]* gametics in [0-9]* realtics ([0-9.]* fps)' "${log}" | tail -1 || true)"
  if [[ -n "${line}" ]]; then
    read -r g r f <<< "$(sed 's/timed \([0-9]*\) gametics in \([0-9]*\) realtics (\([0-9.]*\) fps)/\1 \2 \3/' <<< "${line}")"
    echo "doom ${DEMO} run ${i} gametics ${g} realtics ${r} fps ${f} wall ${wall} exit ${status} ${LABEL}"
  else
    echo "doom ${DEMO} run ${i} FAILED wall ${wall} exit ${status} ${LABEL} (see ${log#${ROOT}/})"
    grep -a -E 'err:|Error|error' "${log}" | head -5 >&2 || true
    rc=1
  fi
done
exit ${rc}
