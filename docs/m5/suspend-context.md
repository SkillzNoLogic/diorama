# M5: SuspendThread / GetThreadContext / ResumeThread on x64 threads, 2026-12-22

Agent: Suspend-Crash. **Mac only; the phone build is compiled only.** Follows
`docs/m5/exception-loop.md` section 4a (`0033`). Patches: `patches/box64/0040`, `0041`. No Wine change.

## Verdict

| Problem | Cause | Fix |
|---|---|---|
| A. `suspend_context` crashes in the interpreter (null read) | Box64 suspended the thread at an ARM64EC address, and `NtContinue` then resumed there natively without the entry thunk, with a misaligned SP | `0040`: leave the emulator first, suspend in `ExitFunctionEC` |
| A2. Found on the way: rarely (1 of 190,000 samples) an Rsp on the emulator stack, interpreter | `InSimulation` was cleared before SP left the emulator stack on the normal way out of `enter_jit` | `0040`: `ExitFunctionEC` clears it, after the switch |
| B. With a debugger attached the run stops at `brk #0xcafe` | Both suspend points were trap instructions, and a debugger gets the Mach exception before the process gets the signal | `0041`: no trap, direct `NtContinue` |

## A. The null read

Wine suspends a thread that runs x64 code cooperatively: it sets the doorbell, the emulator notices it
and calls `NtContinue` with the guest registers, and `NtContinue` waits until the thread is resumed.

The interpreter polls the doorbell after a taken branch, **before** `CheckExec` looks at the new page.
Right after a `CALL` into a Wine DLL, RIP is an ARM64EC function. `NtContinue` to an EC address does not go
back to the emulator: it runs the native function straight away. The entry thunk is skipped, so SP is
still 8 mod 16 with the x64 return address on the stack. The first SP-relative store takes an SP
alignment fault. Wine reports that fault as "read of address 0".

Evidence:
- With a temporary log line in `Box64EC_HandleSuspend`, 3 of 3 crashing runs showed one suspend at an EC
  address, followed by the crash at that function: `rip=...7D8 rsp=...FEA8`, fault at `...7DC` with
  `Sp=...FDC8` (= Rsp - 0xe0, the function's own `sub sp`).
- The phone addresses are the same places (offsets from the "signed code" lines, looked up in
  `build/wine-ios`):

| Log | Address | Module + offset | Instruction |
|---|---|---|---|
| `exc-N` | `0x7003F6CFE0` | kernelbase + `0xecfe0` | `SwitchToThread`, first instruction: `str x30, [sp, #-0x10]!` |
| `exc-Jdetach` | `0x7004C4F2DC` | ucrtbase + `0x10f2dc` | `__stdio_common_vsprintf` + 4: `stp x19, x20, [sp, #0x90]` |

- The dynarec polls in x64 blocks only, so it doesn't hit this. It does run single instructions in the
  interpreter, so the same window exists there (not seen).

`0040`: if RIP is EC code, `HandleSuspend` requests the normal exit to native code and leaves the doorbell
set. `ExitFunctionEC` then suspends the thread before it touches SP.

### `exc-Jdetach` ran the interpreter

It used 0.0 MB of code cache, peak 0.0. Box64's first allocation is 128 KB, which would show as 0.1. The
reason is in the app: `h_alloc` in `App/Runtime/wi_wine.c` returns `WINIOS_JIT_UNAVAILABLE` once the pool is
detached, so Box64 gets `STATUS_DYNAMIC_CODE_BLOCKED` and falls back to the interpreter. **`-wine-jit=detach`
therefore never uses the dynarec**, although it logs "32 MB code cache for the Box64 dynarec".
`wi_jit_alloc` itself can still hand out prepared memory after a detach, so dropping the `detached` test
in `h_alloc` may be enough. Not changed and not tested here.

## B. The trap

- `ExitFunctionEC` had `brk #0xcafe`, JIT code had `UDF #0xec53` (block entry and backward jumps). Both were
  handled in `ResetToConsistentState`, after a signal.
- Reproduced on the Mac with `scripts/lldb_wait_attach.py` `jit_serve --pass-signals`: the old build stops with
  `EXC_BREAKPOINT` as on the phone. If `EXC_BAD_INSTRUCTION` is not in lldb's ignored list, it stops at the
  UDF (`subcode=0xec53`).
- **StikDebug:** `universal.js` is not in this repo. `docs/m2/jit-protocol.md` section 1.1 (written from its
  source) says that for a brk immediate it doesn't know it continues **without moving the pc**, so the
  thread would hit the same brk forever. What it does with the UDF (`EXC_BAD_INSTRUCTION`) is not
  documented there: unknown. Neither was tested with StikDebug.

`0041` removes both traps:
- `ExitFunctionEC` saves the registers in an `ARM64_NT_CONTEXT` below SP and calls `NtContinue` itself, to the
  same resume point as before.
- JIT code has a `BL` in place of the UDF, to a two-instruction stub in the block's constant table (table64),
  which jumps to `arm64_ec_jit_suspend`. That saves the registers and recovers the x64 state from the
  block, as the UDF handler did.

Other options considered:
- **Handling `EXC_BREAKPOINT` on the fault port** (Wine `0010`): works only for threads that have the port, and
  would have to redo the signal path in the server thread. Not needed without a trap.
- **Another faulting instruction:** still a round trip through the debugger.

The suspend signal itself (`SIGUSR1`) still goes through the debugger, once per suspend.

Two mistakes made and fixed while writing `0041`, worth knowing for later changes:
- JIT code can hold guest flags in NZCV at a poll. Without saving NZCV, about 1 round in 30,000 of
  `suspend_state` took a wrong branch (0 in 25 runs since).
- An inline `LDR` + `BLR` (one instruction more) made `vm_indirect` 12 % and `vm_switch` 7 % slower, by moving the
  code by 4 bytes. That's why the stub exists: the poll keeps its size.

## Tests

New in `tests/pe-exceptions`:
- `suspend_state`: integer, SSE and x87 results and native calls stay right while the thread is suspended
  10,000 times;
- `suspend_set`: `SetThreadContext` changes Rip and Rbx of a looping x64 thread, 200 threads (what a GC does to
  redirect a thread);
- `EXC_DELAY=<ms>`: wait at the start, to attach a debugger.

Mac host Wine, M2 Pro. "Before" = 0001-0033, "after" = plus 0040 and 0041:

| Test | Before, interpreter | Before, dynarec | After, interpreter | After, dynarec |
|---|---|---|---|---|
| `suspend_context` | crash, 3 of 3 runs | ok, 3 of 3 | ok, 10 of 10 | ok, 10 of 10 |
| `suspend_state` | crash, 2 of 2 | ok, 12 of 12 | ok, 10 of 10 | ok, 10 of 10 |
| `suspend_set` | ok, 2 of 2 | ok, 2 of 2 | ok, 10 of 10 | ok, 10 of 10 |
| `calltest` | not run | not run | 0 failures, 3 of 3 | 0 failures, 3 of 3 |

The 10-run rows and `calltest` were run with the full series in `patches/box64`, which by then had
Locked-Ops' `0034`. The same tests passed 5 of 5 without it. `tcp_owner` fails before and after (no nsiproxy).

**With lldb attached** (`jit_serve --pass-signals`, the phone's script; `EXC_BAD_INSTRUCTION` and `EXC_ARITHMETIC` *not*
ignored, stricter than on the phone; full series):

| Build | Result |
|---|---|
| before, dynarec | stops: `EXC_BREAKPOINT` in every run (`EXC_BAD_INSTRUCTION` 0xec53 when that isn't ignored) |
| after, dynarec and interpreter | `suspend_context` and `suspend_state` finish without a stop, 2 of 2 runs each; 30 to 42 s per run (1.5 s without lldb) |

Under lldb the target thread makes little progress between suspends (`suspend_state`: 511 and 1993 rounds with
the dynarec, 6 and 9 with the interpreter, against about 31,000 and 1,800 without lldb), so these
runs mostly prove that nothing stops, not that the registers survive.

## Speed

`perf-x86_64.exe`, Mac, 0001-0033 against the same plus 0040/0041, alternating runs, medians. The Mac was busy
(load 11 to 58), so single tests are noisy.

- **Dynarec** (6 runs each, 39 tests): median of the tests -0.2 %. Most are within 1 %.
  - `vm_indirect` -4 %: block placement, not the poll. The old UDF plus one unused 8-byte table entry has the same
    loss, and the new code with 8 more bytes has none.
  - `xorcopy_1M` -13 %, but -3 % in a repeat with 12 runs each, and the ranges overlap. `memcpy_1M` +6 %: noise.
- **Interpreter** (8 runs each, with the first version of `0041`; the later change is dynarec only): median +0.5 %.
- Not measured on the phone.

## Phone test

Builds (compiled only):

| DLL | Patches |
|---|---|
| `build/sc-box64-ios/arm64ec/box64ec.dll` | 0001-0033, 0040, 0041 |
| `build/sc-box64-ios-full/arm64ec/box64ec.dll` | the same plus Locked-Ops' 0034, as it was at 12:54 |

Both use the options of the staged build (`-O3`, ThinLTO, `-mcpu=apple-a12`).

### Phone commands

```sh
cd /Users/aarav/winios
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
BOX64EC=$PWD/build/sc-box64-ios/arm64ec/box64ec.dll scripts/stage-all.sh --x64 --apps --dotnet
scripts/device-build.sh $U 46656N78RW
xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
  --source tests/pe-exceptions/build/exceptions-x86_64.exe --destination Documents/exceptions-x86_64.exe

for t in suspend_context suspend_state suspend_set; do
  # interpreter, no debugger (problem A)
  WAIT=80 scripts/device-jit-test.sh $U $B --no-debugger -run-bottle=tools \
    -import-from-documents=exceptions-x86_64.exe -run-args=$t -wine-timeout=60 -winedebug=err+all
  # dynarec, lldb attached (problem B)
  scripts/device-jit-test.sh $U $B -run-bottle=tools \
    -import-from-documents=exceptions-x86_64.exe -run-args=$t -wine-timeout=240 -winedebug=err+all
done
# the same with StikDebug attached for the whole run (confirm in StikDebug on the phone)
scripts/device-jit-test.sh $U $B --stikdebug -run-bottle=tools \
  -import-from-documents=exceptions-x86_64.exe -run-args=suspend_context -wine-timeout=240 -winedebug=err+all
```

Expected: `10000 samples, 0 with Rsp outside the stack`; `7500 samples, <n> rounds, 0 wrong`;
`200 of 200 threads redirected`; no `stopped: EXC_BREAKPOINT` in `build/lldb.log`. With lldb every suspend is a
signal round trip, so expect a run to take tens of seconds on the Mac and probably longer over USB. If a
run hits the time limit, that alone doesn't mean it hangs.

## Open

- Nothing here has run on the phone, and neither trap was ever tried with StikDebug.
- JIT code still has UDFs for changed code (`handle_dirty_callret`), and x64 `ud2` traps too. They reach the process
  as SIGILL through the debugger. lldb passes them on with our settings; StikDebug: unknown.
- `Box64EC_HandleSuspend` clears `InSimulation` a few instructions before it enters `NtContinue`, on the emulator stack.
  A second suspend arriving exactly there would report a wrong Rsp. It needs suspend, resume and suspend
  again within that window; not seen.
- A thread suspended at a native call reports Rip in box64ec (the resume point), as before. Rsp is right.
- `-wine-jit=detach` runs the interpreter (above).
- A real .NET GC, crash reporter or Chromium run was not tried with these patches.
