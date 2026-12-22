#!/usr/bin/env bash
# Run the HTTPS / schannel test under a macOS host Wine whose secur32/bcrypt load GnuTLS
# (docs/m5/tls.md). The Mac's own roots are hidden (noroots.dylib, as in tests/pe-tls), the
# roots come from the app's bundle mechanism (patch 0031, WINIOS_CA_BUNDLE) = the Mozilla bundle
# + a test CA made here, and a local `openssl s_server -www` with a certificate from that CA
# serves the SSPI handshake test.
#
#   tests/pe-https/host-run.sh <tag> [--wine <build dir>] [--exe <exe>] [--tls13|--tls12] [-- args]
#
#   --wine  default build/tls-wine-host        --exe default tests/pe-https/build/https-aarch64.exe
#   args    passed to https.exe before "--sspi localhost <port>" (e.g. --no-net); with their
#           own --sspi HOST PORT the local server is not used
# Log: build/tls-test/<tag>.log
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
WORK="${ROOT}/build/tls-test"
TAG="$1"; shift
WB="${ROOT}/build/tls-wine-host"; EXE="${HERE}/build/https-aarch64.exe"; TLSV=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --wine) WB="$2"; shift ;;
    --exe) EXE="$2"; shift ;;
    --tls13) TLSV=(-tls1_3) ;;
    --tls12) TLSV=(-tls1_2) ;;
    --) shift; break ;;
    *) break ;;
  esac
  shift
done
OPENSSL="$(command -v /opt/homebrew/bin/openssl || command -v openssl)"
mkdir -p "${WORK}/certs" "${WORK}/home"
C="${WORK}/certs"
if [[ ! -f "${C}/server.pem" ]]; then
  "${OPENSSL}" req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
    -subj "/CN=WiniOS TLS Test CA" -addext "basicConstraints=critical,CA:TRUE" \
    -addext "keyUsage=critical,keyCertSign,cRLSign" -keyout "${C}/ca.key" -out "${C}/ca.pem" 2>/dev/null
  "${OPENSSL}" req -newkey rsa:2048 -nodes -subj "/CN=localhost" -keyout "${C}/server.key" -out "${C}/server.csr" 2>/dev/null
  printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n' > "${C}/ext.cnf"
  "${OPENSSL}" x509 -req -in "${C}/server.csr" -CA "${C}/ca.pem" -CAkey "${C}/ca.key" -CAcreateserial \
    -days 3650 -extfile "${C}/ext.cnf" -out "${C}/server.pem" 2>/dev/null
fi
BUNDLE="${WORK}/bundle.pem"
cat "$(ls "${ROOT}"/scripts/root-certs/cacert-*.pem | sort | tail -1)" > "${BUNDLE}"
[[ "${NO_TEST_CA:-0}" == 1 ]] || cat "${C}/ca.pem" >> "${BUNDLE}"   # NO_TEST_CA=1: negative test

PORT=$((20000 + RANDOM % 20000))
"${OPENSSL}" s_server -quiet -www -accept "127.0.0.1:${PORT}" -cert "${C}/server.pem" -key "${C}/server.key" \
  -cert_chain "${C}/ca.pem" ${TLSV[@]+"${TLSV[@]}"} > "${WORK}/${TAG}.s_server.log" 2>&1 &
SPID=$!
trap 'kill ${SPID} 2>/dev/null || true' EXIT
sleep 0.5

PFX="${WORK}/prefix-${TAG}"
rm -rf "${PFX}"; mkdir -p "${PFX}"; cp -Rc "${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}/." "${PFX}/"
mkdir -p "${PFX}/drive_c/tls"; cp "${EXE}" "${PFX}/drive_c/tls/"
[[ -n "${BOX64EC:-}" ]] && cp "${BOX64EC}" "${PFX}/drive_c/windows/system32/box64ec.dll"
export WINEPREFIX="${PFX}" HOME="${WORK}/home" USER=winios LOGNAME=winios WINIOS_CA_BUNDLE="${BUNDLE}"
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
unset DISPLAY
ARGS=(${1+"$@"} --sspi localhost "${PORT}")
case " $* " in *" --sspi "*) ARGS=("$@") ;; esac   # caller chose its own SSPI server
INSERT=()   # env is a SIP binary: DYLD_* must be on its command line
[[ "${NOROOTS:-1}" == 1 ]] && INSERT=("DYLD_INSERT_LIBRARIES=${ROOT}/build/steamcmd-scout/probe/noroots.dylib")
set +e
perl -e 'alarm shift; exec @ARGV' 180 /usr/bin/env ${INSERT[@]+"${INSERT[@]}"} "${WB}/wine" "C:\\tls\\$(basename "${EXE}")" "${ARGS[@]}" > "${WORK}/${TAG}.log" 2>&1
rc=$?
set -e
"${WB}/server/wineserver" -k 2>/dev/null || true
grep -E '^(PASS|FAIL|INFO|RESULT)' "${WORK}/${TAG}.log" || tail -20 "${WORK}/${TAG}.log"
echo "exit ${rc}; log build/tls-test/${TAG}.log"
