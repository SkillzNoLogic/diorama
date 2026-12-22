#!/usr/bin/env bash
# Run the root-store test under a macOS host Wine with the host's own root store hidden
# (build/steamcmd-scout/probe/noroots.dylib: SecTrustSettingsCopyCertificates reports nothing,
# and macOS's /etc/ssl/certs is empty), i.e. as on iOS. docs/m5/root-certificates.md
#
#   tests/pe-tls/host-run.sh <tag> [--wine <build dir>] [--prefix <dir>] [--fresh] [--box64ec <dll>] [--] <exe> [args]
#
#   --wine     Wine build tree (default build/rc-wine-host: build/wine-host + the crypt32.so of
#              patches/wine/apps/0031; build/wine-host is the unpatched control)
#   --prefix   prefix to use (default build/rc-test/prefix-<tag>)
#   --fresh    replace the prefix by a copy of $PREFIX_TEMPLATE (default build/prefix-template)
#   --box64ec  copy this box64ec.dll into the prefix (x86_64 programs)
# Environment passed through: WINIOS_CA_BUNDLE (unset = the bundle in the build tree,
# empty = no bundle), WINEDEBUG (default err+all,fixme-all), NOROOTS=0 (keep the Mac's roots).
# Log: build/rc-test/<tag>.log
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
WORK="${ROOT}/build/rc-test"
TAG="$1"; shift
WB="${ROOT}/build/rc-wine-host"; PFX=""; FRESH=0; BOX64EC=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --wine) WB="$2"; shift ;;
    --prefix) PFX="$2"; shift ;;
    --fresh) FRESH=1 ;;
    --box64ec) BOX64EC="$2"; shift ;;
    --) shift; break ;;
    *) break ;;
  esac
  shift
done
EXE="$1"; shift
[[ -f "${EXE}" ]] || EXE="${HERE}/build/${EXE}"
PFX="${PFX:-${WORK}/prefix-${TAG}}"
mkdir -p "${WORK}/home"
if [[ ${FRESH} -eq 1 || ! -d "${PFX}" ]]; then
  rm -rf "${PFX}"; mkdir -p "${PFX}"; cp -Rc "${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}/." "${PFX}/"
fi
[[ -n "${BOX64EC}" ]] && cp "${BOX64EC}" "${PFX}/drive_c/windows/system32/box64ec.dll"
mkdir -p "${PFX}/drive_c/tls"; cp "${EXE}" "${PFX}/drive_c/tls/"
export WINEPREFIX="${PFX}" HOME="${WORK}/home" USER=winios LOGNAME=winios
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
unset DISPLAY
INSERT=()   # perl and env are SIP binaries: DYLD_* must be set on env's command line, not exported
[[ "${NOROOTS:-1}" == 1 ]] && INSERT=("DYLD_INSERT_LIBRARIES=${ROOT}/build/steamcmd-scout/probe/noroots.dylib")
set +e
perl -e 'alarm shift; exec @ARGV' 300 /usr/bin/env "${INSERT[@]}" "${WB}/wine" "C:\\tls\\$(basename "${EXE}")" "$@" > "${WORK}/${TAG}.log" 2>&1
rc=$?
set -e
"${WB}/server/wineserver" -k 2>/dev/null || true; "${WB}/server/wineserver" -w 2>/dev/null || true
grep -E '^(PASS|FAIL|INFO|RESULT|  )' "${WORK}/${TAG}.log" || tail -20 "${WORK}/${TAG}.log"
roots=$(grep -c 'SystemCertificates\\\\Root\\\\Certificates\\\\[0-9A-F]' "${PFX}/system.reg" || true)
imported=$(awk '/^\[Software\\\\Wine\\\\HostImportedCertificates\]/{f=1;next} /^\[/{f=0} f&&/^"/' "${PFX}/system.reg" | wc -l | tr -d ' ')
echo "exit ${rc}; prefix ${PFX#${ROOT}/}: ${roots} root keys in system.reg, ${imported} marked host-imported"
