#!/usr/bin/env bash
# Runs WiniOS diagnostics on a USB-connected device from this Mac and prints the log.
#
#   scripts/device-jit-test.sh <udid> <bundle-id> [--no-debugger | --stikdebug] [app args...]
#
# --no-debugger: launch and wait; nothing attaches (Wine then starts in its no-JIT mode).
# --stikdebug:   no lldb from the Mac. The app opens StikDebug's enable-jit link itself
#                (launch argument -stikdebug) and waits up to 120 s for it to attach; confirm
#                in StikDebug on the phone. Then the test runs with StikDebug serving the JIT
#                protocol. WAIT (default 240) is how long to wait for the result.
# With a debugger (default): launch, attach lldb (turns on JIT, like StikDebug),
# serve the app's debugger-assisted JIT traps (scripts/lldb_wait_attach.py),
# then pull Documents/selftest.txt.
# App args: -jit-assisted | -env | -spike=<name>  (M1 spikes in spikes.c;
#           wi_jit API tests: jitapi, jitapi-grow, jitapi-lazy, prime-bench, prime-modes)
# Env: PRIME=<mode> -> how lldb prepares regions instead of StikDebug's 1 byte per page:
#                     pair, byte-raw, pair-raw (fewer packets; docs/perf/jit-pool.md) or
#                     zero (bulk zero write). The app can also switch it itself
#                     (-wine-jit-prime=<mode>, -spike=prime-modes). See lldb_wait_attach.py
#      WAIT=<s>    -> how long to wait for the app (no debugger: 20 / after a detach: 300)
#      PASS_SIGNALS=1 -> lldb hands Wine's signals/exceptions to the app instead of stopping
#                     (automatic for -wine* args); see jit_serve --pass-signals
#      SHOTS="6 12" -> take device screenshots that many seconds after the launch, into
#                     $SHOT_DIR (default build/shots) as $SHOT_NAME-<seconds>s.png
#                     (default name "screen"). For windowed runs (-wine-gui).
# Wine runs (-wine-hello) also write Documents/wine.log; it is pulled to build/wine.log.
# Desktop images the app saved (-wine-shot=, Documents/desktop-<n>.png) are pulled to
# $SHOT_DIR/$SHOT_NAME-desktop-<n>.png.
set -euo pipefail
cd "$(dirname "$0")/.."
DEV="$1"; BUNDLE="$2"; shift 2
DEBUGGER=1
if [ "${1:-}" = "--no-debugger" ]; then DEBUGGER=0; shift; fi
if [ "${1:-}" = "--stikdebug" ]; then DEBUGGER=2; shift; fi
mkdir -p build
OUT="build/selftest.txt"
WINELOG="build/wine.log"
rm -f "$OUT" "$WINELOG"
case " $* " in *" -wine"*) PASS_SIGNALS="${PASS_SIGNALS:-1}" ;; esac
SHOT_DIR="${SHOT_DIR:-build/shots}"; SHOT_NAME="${SHOT_NAME:-screen}"
SHOT_PID=""
take_shots() {  # runs in the background while lldb serves the app
  local start=$SECONDS t
  mkdir -p "$SHOT_DIR"
  for t in ${SHOTS:-}; do
    while [ $((SECONDS - start)) -lt "$t" ]; do sleep 0.5; done
    xcrun devicectl device capture screenshot --device "$DEV" \
      --destination "$SHOT_DIR/$SHOT_NAME-${t}s.png" >/dev/null 2>&1 \
      && echo "screenshot: $SHOT_DIR/$SHOT_NAME-${t}s.png" || echo "screenshot at ${t}s failed"
  done
}
LLDB_PRE=(); SERVE_ARGS="${PRIME:+--prime=$PRIME}"
if [ "${PASS_SIGNALS:-0}" = 1 ]; then
  LLDB_PRE=(-o "settings set platform.plugin.darwin.ignored-exceptions EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC")
  SERVE_ARGS="$SERVE_ARGS --pass-signals"
fi

if [ $DEBUGGER = 2 ]; then
  xcrun devicectl device process launch --device "$DEV" --terminate-existing "$BUNDLE" -- -selftest -stikdebug "$@" >/dev/null
  echo "launched; confirm \"Enable JIT\" in StikDebug on the phone (the app opened it)"
  if [ -n "${SHOTS:-}" ]; then take_shots & SHOT_PID=$!; fi
  WAIT="${WAIT:-240}"
  sleep 3; gone=0
  for _ in $(seq 1 "$WAIT"); do
    sleep 1
    if xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer \
         --domain-identifier "$BUNDLE" --source Documents/selftest.txt --destination "$OUT" >/dev/null 2>&1; then
      grep -qE "\] done$" "$OUT" && break
    fi
    # Wine runs end the app with exit(): stop waiting once it is gone.
    # Three real process lists in a row without it, as in the no-debugger branch below: one bad
    # list ended the wait before StikDebug had attached and an old wine.log was pulled (2026-12-22).
    procs=$(xcrun devicectl device info processes --device "$DEV" 2>/dev/null || true)
    case "$procs" in
      *WiniOS.app/WiniOS*) gone=0 ;;
      *launchd*) gone=$((gone + 1)); [ $gone -ge 3 ] && break ;;
      *) ;;
    esac
  done
  if [ -n "$SHOT_PID" ]; then kill "$SHOT_PID" 2>/dev/null || true; wait "$SHOT_PID" 2>/dev/null || true; fi
elif [ $DEBUGGER = 0 ]; then
  xcrun devicectl device process launch --device "$DEV" --terminate-existing "$BUNDLE" -- -selftest -no-wait "$@" >/dev/null
  WAIT="${WAIT:-20}"
  sleep 3
  # The app is gone when three process lists in a row are real lists (they name launchd) and
  # lack it. devicectl sometimes returns nothing or a partial list while the app is busy; that
  # used to end the wait early and pull a half-written log (seen 2026-12-21).
  gone=0
  for _ in $(seq 1 "$WAIT"); do
    sleep 1
    procs=$(xcrun devicectl device info processes --device "$DEV" 2>/dev/null || true)
    case "$procs" in
      *WiniOS.app/WiniOS*) gone=0 ;;
      *launchd*) gone=$((gone + 1)); [ $gone -ge 3 ] && break ;;
      *) ;;
    esac
  done
else
  xcrun devicectl device process launch --device "$DEV" --terminate-existing \
    --json-output build/launch.json "$BUNDLE" -- -selftest -selftest-stop "$@" >/dev/null
  PID=$(python3 -c 'import json; print(json.load(open("build/launch.json"))["result"]["process"]["processIdentifier"])')
  if [ -n "${SHOTS:-}" ]; then take_shots & SHOT_PID=$!; fi
  # lldb's `device select` wants the CoreDevice identifier, not the UDID.
  xcrun devicectl list devices --json-output build/devices.json >/dev/null 2>&1
  CDID=$(python3 -c '
import json,sys
for d in json.load(open("build/devices.json"))["result"]["devices"]:
    if d["hardwareProperties"].get("udid")==sys.argv[1]: print(d["identifier"])' "$DEV")
  # jit_serve returns when the app raises SIGSTOP after the test, or crashes.
  perl -e 'alarm shift; exec @ARGV' "${LLDB_LIMIT:-300}" xcrun lldb --batch \
    ${LLDB_PRE[@]+"${LLDB_PRE[@]}"} \
    -o "device select $CDID" \
    -o "command script import scripts/lldb_wait_attach.py" \
    -o "device process attach --pid $PID" \
    -o "wait_attached" \
    -o "jit_serve $SERVE_ARGS" \
    -o "process kill" > build/lldb.log 2>&1 || true
  grep -E "^stopped:|^process state|^prepare|^prime mode|^detach|^passing|^thread #|^  #|^  regs|failed" build/lldb.log | sed 's/^/lldb: /' || true
  # If the app asked the debugger to detach (wi_jit_detach, -wine-jit=pool) it is still
  # running: wait for it, up to WAIT seconds.
  if grep -q "^process state: detached" build/lldb.log; then
    WAIT="${WAIT:-300}"
    gone=0
    for _ in $(seq 1 "$WAIT"); do
      sleep 1
      xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer \
        --domain-identifier "$BUNDLE" --source Documents/selftest.txt --destination "$OUT" >/dev/null 2>&1 \
        && grep -qE "\] done$" "$OUT" && break
      # Wine runs end the app with exit(): three real process lists in a row without it, as above.
      procs=$(xcrun devicectl device info processes --device "$DEV" 2>/dev/null || true)
      case "$procs" in
        *WiniOS.app/WiniOS*) gone=0 ;;
        *launchd*) gone=$((gone + 1)); [ $gone -ge 3 ] && break ;;
        *) ;;
      esac
    done
  fi
  if [ -n "$SHOT_PID" ]; then kill "$SHOT_PID" 2>/dev/null || true; wait "$SHOT_PID" 2>/dev/null || true; fi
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
  # Without a debugger Wine starts anyway, in its no-JIT mode. Say which mode this run had,
  # and shout when a run that was meant to have JIT did not (lldb missed the attach).
  MODE=$(grep -m1 -o 'mode: .*' "$WINELOG" || true)
  echo "---- ${MODE:-no mode line in wine.log (Wine did not get as far as its JIT setup)}"
  case "$DEBUGGER:$MODE" in
    [12]:"mode: no-jit"*) echo "WARNING: this run was meant to have JIT, but no debugger was attached when Wine started. Run it again." ;;
  esac
fi
for n in 1 2 3 4 5 6 7 8 9; do
  case " $* " in *" -wine-shot="*) ;; *) break ;; esac
  mkdir -p "$SHOT_DIR"
  xcrun devicectl device copy from --device "$DEV" --domain-type appDataContainer \
    --domain-identifier "$BUNDLE" --source "Documents/desktop-$n.png" \
    --destination "$SHOT_DIR/$SHOT_NAME-desktop-$n.png" >/dev/null 2>&1 \
    && echo "desktop image: $SHOT_DIR/$SHOT_NAME-desktop-$n.png" || break
done
