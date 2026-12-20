#!/usr/bin/env bash
# Runs WiniOS diagnostics on a USB-connected device from this Mac and prints the log.
#
#   scripts/device-jit-test.sh <udid> <bundle-id> [--no-debugger] [app args...]
#
# With a debugger (default): launch, attach lldb (turns on JIT, like StikDebug),
# serve the app's debugger-assisted JIT traps (scripts/lldb_wait_attach.py),
# then pull Documents/selftest.txt.
# App args: -jit-assisted | -env | -spike=<name>  (M1 spikes in spikes.c;
#           wi_jit API tests: jitapi, jitapi-lazy, prime-bench)
# Env: PRIME=zero  -> lldb prepares regions with one bulk zero write instead of
#                     StikDebug's 1 byte per page (see lldb_wait_attach.py)
#      WAIT=<s>    -> how long to wait for the app (no debugger / after detach)
#      PASS_SIGNALS=1 -> lldb hands Wine's signals/exceptions to the app instead of stopping
#                     (automatic for -wine* args); see jit_serve --pass-signals
# Wine runs (-wine-hello) also write Documents/wine.log; it is pulled to build/wine.log.
set -euo pipefail
cd "$(dirname "$0")/.."
DEV="$1"; BUNDLE="$2"; shift 2
DEBUGGER=1
if [ "${1:-}" = "--no-debugger" ]; then DEBUGGER=0; shift; fi
mkdir -p build
OUT="build/selftest.txt"
WINELOG="build/wine.log"
rm -f "$OUT" "$WINELOG"
case " $* " in *" -wine"*) PASS_SIGNALS="${PASS_SIGNALS:-1}" ;; esac
LLDB_PRE=(); SERVE_ARGS="${PRIME:+--prime=$PRIME}"
if [ "${PASS_SIGNALS:-0}" = 1 ]; then
  LLDB_PRE=(-o "settings set platform.plugin.darwin.ignored-exceptions EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC")
  SERVE_ARGS="$SERVE_ARGS --pass-signals"
fi

if [ $DEBUGGER = 0 ]; then
  xcrun devicectl device process launch --device "$DEV" --terminate-existing "$BUNDLE" -- -selftest -no-wait "$@" >/dev/null
  WAIT="${WAIT:-20}"
  sleep 3
  for _ in $(seq 1 "$WAIT"); do
    sleep 1
    xcrun devicectl device info processes --device "$DEV" 2>/dev/null | grep -q "WiniOS.app/WiniOS" || break
  done
else
  xcrun devicectl device process launch --device "$DEV" --terminate-existing \
    --json-output build/launch.json "$BUNDLE" -- -selftest -selftest-stop "$@" >/dev/null
  PID=$(python3 -c 'import json; print(json.load(open("build/launch.json"))["result"]["process"]["processIdentifier"])')
  # lldb's `device select` wants the CoreDevice identifier, not the UDID.
  xcrun devicectl list devices --json-output build/devices.json >/dev/null 2>&1
  CDID=$(python3 -c '
import json,sys
for d in json.load(open("build/devices.json"))["result"]["devices"]:
    if d["hardwareProperties"].get("udid")==sys.argv[1]: print(d["identifier"])' "$DEV")
  # jit_serve returns when the app raises SIGSTOP after the test, or crashes.
  perl -e 'alarm 300; exec @ARGV' xcrun lldb --batch \
    ${LLDB_PRE[@]+"${LLDB_PRE[@]}"} \
    -o "device select $CDID" \
    -o "command script import scripts/lldb_wait_attach.py" \
    -o "device process attach --pid $PID" \
    -o "wait_attached" \
    -o "jit_serve $SERVE_ARGS" \
    -o "process kill" > build/lldb.log 2>&1 || true
  grep -E "^stopped:|^process state|^prepare|^detach|^passing|^thread #|^  #|^  regs|failed" build/lldb.log | sed 's/^/lldb: /' || true
  # If the app asked the debugger to detach (wi_jit_detach) it is still running: wait for it.
  if grep -q "^process state: detached" build/lldb.log; then
    WAIT="${WAIT:-60}"
    for _ in $(seq 1 "$WAIT"); do
      sleep 1
      xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer \
        --domain-identifier "$BUNDLE" --source Documents/selftest.txt --destination "$OUT" >/dev/null 2>&1 || continue
      grep -qE "\] done$" "$OUT" && break
      # Wine runs end the app with exit(): stop waiting once it is gone.
      xcrun devicectl device info processes --device "$DEV" 2>/dev/null | grep -q "WiniOS.app/WiniOS" || break
    done
  fi
fi

xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer \
  --domain-identifier "$BUNDLE" --source Documents/selftest.txt --destination "$OUT" >/dev/null 2>&1 \
  && cat "$OUT" || echo "no selftest.txt — app may not have started"
if xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer \
     --domain-identifier "$BUNDLE" --source Documents/wine.log --destination "$WINELOG" >/dev/null 2>&1; then
  echo "---- Documents/wine.log ($(wc -l < "$WINELOG") lines, full copy: $WINELOG)"
  if [ "$(wc -l < "$WINELOG")" -gt "${WINELOG_LINES:-150}" ]; then
    head -40 "$WINELOG"; echo "[...]"; tail -"${WINELOG_LINES:-110}" "$WINELOG"
  else cat "$WINELOG"; fi
fi
