#!/usr/bin/env bash
# Run the performance test programs under the macOS host Wine, as a sanity check of the
# programs themselves. The numbers are NOT comparable with the device (different CPU, macOS
# instead of iOS, a separate wineserver process, no JIT pool or signed-code mapping).
#
#   tests/perf/host-run.sh [--box64ec <box64ec.dll>] [--timeout <s>] [--log-all] [--args "<ms> [filter]"] <exe>...
#
#   <exe>       a file name in tests/perf/build/ (perf-aarch64.exe, perfgui-x86_64.exe, ...) or a path
#   --box64ec   needed for x86_64 programs: a box64ec.dll built for the host Wine (its
#               KUSER_SHARED_DATA address, no WINIOS dual mapping needed); it is copied into the
#               private prefix as system32/box64ec.dll, the name the host Wine's registry
#               (Software\Microsoft\Wow64\amd64) asks for. The file itself is not modified.
#   --timeout   seconds before the run is killed (default 180)
#   --log-all   print the whole log instead of only the [perf] lines
#   --args      program arguments: milliseconds per test and a test-name filter (same as the
#               environment variables PERF_MS and PERF_FILTER, which is what works on the device)
#
# Environment variables are passed through to the program and to box64ec, for example
#   PERF_MS=50 PERF_FILTER=simd PERF_VERBOSE=1    (tests/perf/perf_harness.h)
#   BOX64_DYNAREC=0                               (Box64 interpreter instead of the dynarec)
#   BOX64_LOG=1 BOX64_DYNAREC_BIGBLOCK=... etc.
#
# Uses the Wine clone that tests/pe-gui/host/run-wine.sh builds (build/wine-host-display)
# read-only, and its own work directory build/perf-host/ (a fresh copy of build/prefix-template
# per run, its own HOME and wineserver; the server is stopped at the end). Windowed programs
# (perfgui) get the display shim and wineuikit.drv exactly as run-wine.sh sets them up; that
# driver is aarch64-only, so windowed x86_64 programs are refused (console ones work).
# stdout: one comment line, then the program's [perf] lines. Full logs: build/perf-host/*.log
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
CLONE="${ROOT}/build/wine-host-display"
WORK="${ROOT}/build/perf-host"
TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
READOBJ="${ROOT}/vendor/llvm-mingw/bin/llvm-readobj"
BOX64EC=""; TIMEOUT=180; LOG_ALL=0; ARGS=(); EXES=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --box64ec) BOX64EC="$2"; shift ;;
    --timeout) TIMEOUT="$2"; shift ;;
    --log-all) LOG_ALL=1 ;;
    --args) read -r -a ARGS <<< "$2"; shift ;;
    -h|--help) sed -n 2,29p "$0"; exit 0 ;;
    -*) echo "unknown option $1" >&2; exit 2 ;;
    *) EXES+=("$1") ;;
  esac
  shift
done
[[ ${#EXES[@]} -gt 0 ]] || { sed -n 2,29p "$0" >&2; exit 2; }
[[ -x "${CLONE}/wine" && -f "${CLONE}/.display-rev" ]] || {
  echo "error: no host Wine at ${CLONE#${ROOT}/}; run tests/pe-gui/host/run-wine.sh once to build it" >&2; exit 1; }
[[ -d "${TEMPLATE}/drive_c" ]] || { echo "error: no prefix template at ${TEMPLATE}" >&2; exit 1; }
[[ -z "${BOX64EC}" || -f "${BOX64EC}" ]] || { echo "error: no such file: ${BOX64EC}" >&2; exit 1; }

WINE="${CLONE}/wine"
SERVER="${CLONE}/server/wineserver"
mkdir -p "${WORK}/home"
export HOME="${WORK}/home" USER=winios LOGNAME=winios
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINIOS_SYSTEM_FONTS="${WINIOS_SYSTEM_FONTS:-0}"
unset DISPLAY
CPU="$(sysctl -n machdep.cpu.brand_string 2>/dev/null || echo unknown CPU)"

stop_server() { [[ -n "${WINEPREFIX:-}" ]] || return 0; "${SERVER}" -k 2>/dev/null || true; "${SERVER}" -w 2>/dev/null || true; }
trap stop_server EXIT

rc=0
for exe in "${EXES[@]}"; do
  [[ -f "${exe}" ]] || exe="${HERE}/build/${exe}"
  [[ -f "${exe}" ]] || { echo "error: no ${exe} (run tests/perf/build.sh)" >&2; exit 1; }
  name="$(basename "${exe}" .exe)"
  machine="$("${READOBJ}" --file-headers "${exe}" | sed -n 's/^ *Machine: IMAGE_FILE_MACHINE_\([A-Z0-9]*\).*/\1/p')"
  subsystem="$("${READOBJ}" --file-headers "${exe}" | sed -n 's/^ *Subsystem: IMAGE_SUBSYSTEM_\([A-Z_]*\).*/\1/p')"
  mode="native"
  if [[ "${machine}" == AMD64 || "${machine}" == ARM64EC ]]; then
    # an x86-64 process (ARM64EC programs are one too): Wine loads the emulator DLL at start
    [[ -n "${BOX64EC}" ]] || {
      echo "error: ${name}.exe is ${machine}: it needs --box64ec <box64ec.dll built for the host Wine>;" \
           "without it Wine fails with load_arm64ec_module c0000135" >&2; exit 1; }
    if [[ "${machine}" == ARM64EC ]]; then
      mode="native ARM64EC code in an x86-64 process"
    else
      mode="box64ec $([[ "${BOX64_DYNAREC:-1}" == 0 ]] && echo interpreter || echo dynarec)"
      name="${name}.$([[ "${BOX64_DYNAREC:-1}" == 0 ]] && echo interp || echo dynarec)"
    fi
  fi

  export WINEPREFIX="${WORK}/prefix-${name}"
  rm -rf "${WINEPREFIX}"
  cp -Rc "${TEMPLATE}" "${WINEPREFIX}"
  [[ -z "${BOX64EC}" ]] || cp "${BOX64EC}" "${WINEPREFIX}/drive_c/windows/system32/box64ec.dll"
  log="${WORK}/${name}.log"
  status=0
  start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
  if [[ "${subsystem}" == WINDOWS_GUI ]]; then
    # as run-wine.sh run(): the driver is not in the template, and the "app" is the display shim.
    # DYLD_INSERT_LIBRARIES is set by perl itself: macOS strips it from protected binaries' environment.
    drv="${CLONE}/dlls/wineuikit.drv/aarch64-windows/wineuikit.drv"
    if [[ "${machine}" != ARM64 ]] && ! "${READOBJ}" --file-headers "${drv}" | grep -q 'Machine: IMAGE_FILE_MACHINE_ARM64X'; then
      # Wine always loads this builtin from the clone's tree, and run-wine.sh links it for
      # aarch64 only: an x86-64 process then runs its ARM64 entry point as x86 code
      # (EXCEPTION_PRIV_INSTRUCTION in wineuikit.drv, then a stack overflow). It needs an ARM64X
      # link (arm64ec dllmain.o as well, winegcc -b arm64ec-w64-mingw32 -marm64x) in run-wine.sh.
      echo "error: ${name}: windowed x86-64 programs can't run on this host Wine: its wineuikit.drv" \
           "(${drv#${ROOT}/}) is aarch64-only, not ARM64X. Run them on the device." >&2
      rm -rf "${WINEPREFIX}"; rc=1; continue
    fi
    cp "${drv}" "${WINEPREFIX}/drive_c/windows/system32/"
    WINIOS_DISPLAY_TEST_DRIVER_DIR="${CLONE}/dlls/wineuikit.drv" WINIOS_DISPLAY_TEST_OUT="${WORK}" \
    WINIOS_DISPLAY_TEST_ACTIONS="${WINIOS_DISPLAY_TEST_ACTIONS:-}" \
        perl -e 'alarm shift; $ENV{DYLD_INSERT_LIBRARIES} = shift; exec @ARGV' "${TIMEOUT}" "${CLONE}/display-shim.dylib" \
        "${WINE}" "${exe}" ${ARGS[@]+"${ARGS[@]}"} > "${log}" 2>&1 || status=$?
  else
    perl -e 'alarm shift; exec @ARGV' "${TIMEOUT}" "${WINE}" "${exe}" ${ARGS[@]+"${ARGS[@]}"} > "${log}" 2>&1 || status=$?
  fi
  wall=$(perl -MTime::HiRes=time -e 'printf "%.1f", time - $ARGV[0]' "${start}")
  stop_server

  echo "# ${name}: Mac host Wine (${CPU}), ${mode}, $(date '+%Y-%m-%d %H:%M'), wall ${wall} s, exit ${status}." \
       "Sanity check only: NOT comparable with the device."
  if [[ ${LOG_ALL} -eq 1 ]]; then cat "${log}"; else grep -a '^\[perf\]' "${log}" || true; fi
  if [[ ${status} -ne 0 ]] || ! grep -aq '^\[perf\] done' "${log}"; then
    echo "FAILED ${name}: exit status ${status}, see ${log#${ROOT}/}" >&2
    grep -a 'err:' "${log}" | head -5 >&2 || true
    rc=1
  fi
done
exit ${rc}
