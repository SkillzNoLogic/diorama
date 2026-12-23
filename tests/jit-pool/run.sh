#!/usr/bin/env bash
# Host tests (macOS arm64, 16 KB pages) of the growing JIT code cache, App/Runtime/wi_jit.c.
# The debugger is replaced by a function of the test (-DWI_JIT_HOST_TEST); see pool_test.c.
#   tests/jit-pool/run.sh            plain, then AddressSanitizer+UBSan, then ThreadSanitizer,
#                                    then the device self-tests and the lldb server test
#   tests/jit-pool/run.sh plain|asan|tsan [test name]
#   tests/jit-pool/run.sh selftest [jitapi-grow|jitapi|jitapi-lazy|prime-modes]
#   tests/jit-pool/run.sh plan       which programs may run after the detach (wi_jit_plan.c)
#   tests/jit-pool/run.sh lldb       scripts/lldb_wait_attach.py with the real lldb against a
#                                    stub debugserver (lldb_serve_test.sh; no phone, no process)
# POOL_TEST_VERBOSE=1 prints the pool's log lines.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${ROOT}/build/jit-pool-test"
mkdir -p "${OUT}"
build() {  # name, extra flags...
  local name="$1"; shift
  cc -O1 -g -Wall -Wextra -Werror -DWI_JIT_HOST_TEST "$@" -I"${ROOT}/App/Runtime" \
     "${ROOT}/App/Runtime/wi_jit.c" "${ROOT}/tests/jit-pool/pool_test.c" -o "${OUT}/pool_test_${name}"
}
run() {
  case "$1" in
    plain) build plain ;;
    asan)  build asan -fsanitize=address,undefined -fno-sanitize-recover=undefined ;;
    tsan)  build tsan -fsanitize=thread ;;
    *) echo "unknown variant $1" >&2; exit 2 ;;
  esac
  echo "== jit-pool ($1)"
  "${OUT}/pool_test_$1" ${2:+"$2"}
}
# The device self-tests (App/Runtime/wi_jit_test.c) themselves, with the same fake debugger idea.
selftest() {
  cc -O1 -g -Wall -Wextra -Wno-unused-function -DWI_JIT_HOST_TEST -fsanitize=address,undefined -I"${ROOT}/App/Runtime" \
     "${ROOT}/App/Runtime/wi_jit.c" "${ROOT}/App/Runtime/wi_jit_test.c" "${ROOT}/tests/jit-pool/selftest_host.c" \
     -o "${OUT}/selftest_host"
  for t in ${1:-jitapi-grow jitapi jitapi-lazy prime-modes}; do
    echo "== device self-test on the Mac: -spike=$t"
    "${OUT}/selftest_host" "$t" > "${OUT}/selftest-$t.txt" || { cat "${OUT}/selftest-$t.txt"; echo "FAILED: $t"; exit 1; }
    grep -c RESULT "${OUT}/selftest-$t.txt" | sed "s|^|   RESULT lines: |; s|\$| (full output: ${OUT}/selftest-$t.txt)|"
  done
}
# Which programs may run without the debugger: real program files, if a Wine runtime is staged.
plan() {
  local T="${ROOT}/build/wine-runtime/tests" P="${OUT}/plan-prefix"
  [ -f "${T}/hello-arm64ec.exe" ] || { echo "== jit plan: skipped, no build/wine-runtime (scripts/stage-all.sh)"; return 0; }
  cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"${ROOT}/App/Runtime" "${ROOT}/App/Runtime/wi_jit_plan.c" \
     "${ROOT}/tests/jit-pool/plan_test.c" -o "${OUT}/plan_test"
  rm -rf "${P}"; mkdir -p "${P}/dosdevices" "${P}/drive_c/windows/system32" "${P}/drive_c/Steam/steamapps/common/Game" "${P}/drive_c/my app"
  ln -s ../drive_c "${P}/dosdevices/c:"
  cp "${T}/hello-aarch64.exe" "${T}/hello-arm64ec.exe" "${T}/hello-x86_64.exe" "${P}/drive_c/my app/"
  cp "${T}/hello-x86_64.exe" "${P}/drive_c/Steam/Steam.exe"
  cp "${T}/hello-x86_64.exe" "${P}/drive_c/Steam/steamapps/common/Game/Game.exe"
  : > "${P}/drive_c/my app/empty.exe"; head -c 70 "${T}/hello-x86_64.exe" > "${P}/drive_c/my app/cut.exe"
  echo "== jit plan"
  "${OUT}/plan_test" "${P}" "${ROOT}/build/wine-runtime/wine/lib/wine/aarch64-windows" \
    "x64 program" 'C:\my app\hello-x86_64.exe' "x64 program" 'c:/my app/hello-x86_64.exe' \
    "imported ARM64 program" 'C:\my app\hello-aarch64.exe' "imported ARM64 program" 'C:\my app\hello-arm64ec.exe' \
    Steam 'C:\Steam\Steam.exe' Steam 'C:\Steam\steamapps\common\Game\Game.exe' "program of Wine's own" 'C:\windows\system32\winemine.exe' \
    "unreadable program file" 'C:\my app\empty.exe' "unreadable program file" 'C:\my app\cut.exe' \
    "unreadable program file" 'C:\no.exe' "unreadable program file" 'hello.exe'
}
if [ "${1:-}" = plan ]; then plan
elif [ "${1:-}" = selftest ]; then selftest "${2:-}"
elif [ "${1:-}" = lldb ]; then "${ROOT}/tests/jit-pool/lldb_serve_test.sh"
elif [ $# -gt 0 ]; then run "$@"
else for v in plain asan tsan; do run "$v"; done; selftest; plan; "${ROOT}/tests/jit-pool/lldb_serve_test.sh"; fi
