#!/usr/bin/env bash
# Tests scripts/lldb_wait_attach.py (jit_serve) with the real lldb on this Mac: lldb
# connects to tests/jit-pool/fake_debugserver.py, a gdb-remote stub that plays the app.
# No phone, no local process is debugged. Prints what every request cost in packets.
#   tests/jit-pool/lldb_serve_test.sh [path/to/lldb_wait_attach.py] [jit_serve args]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SCRIPT="${1:-${ROOT}/scripts/lldb_wait_attach.py}"
ARGS="${2:---pass-signals}"
OUT="${ROOT}/build/jit-pool-test"
serve() {   # $1: how the app ends ("": SIGSTOP, "detach": asks lldb to leave)
mkdir -p "${OUT}"
rm -f "${OUT}/port" "${OUT}/lldb-serve.json"
python3 "${ROOT}/tests/jit-pool/fake_debugserver.py" "${OUT}/port" "${OUT}/lldb-serve.json" $1 > "${OUT}/fake-debugserver.out" 2>&1 &
SERVER=$!
for _ in $(seq 1 50); do [ -s "${OUT}/port" ] && break; sleep 0.1; done
PORT="$(cat "${OUT}/port")"
perl -e 'alarm 90; exec @ARGV' xcrun lldb --batch \
  -o "command script import ${SCRIPT}" \
  -o "gdb-remote 127.0.0.1:${PORT}" \
  -o "wait_attached" \
  -o "jit_serve ${ARGS}" \
  -o "process kill" > "${OUT}/lldb-serve.log" 2>&1 || true
RC=0
wait "${SERVER}" || RC=$?
echo "== jit_serve against the fake debugserver (${SCRIPT#"${ROOT}/"}, ${ARGS}${1:+, $1})"
cat "${OUT}/fake-debugserver.out"
grep -E "^prepare|^stopped:|^process state|^passing|^prime mode|^unknown|^detach|failed" "${OUT}/lldb-serve.log" | sed 's/^/  lldb: /' || true
[ -z "$1" ] || grep -q "^process state: detached" "${OUT}/lldb-serve.log" || RC=1
[ "${RC}" = 0 ] && echo "ok" || { echo "FAILED (lldb output: ${OUT}/lldb-serve.log)"; exit 1; }
}
serve ""
serve detach
