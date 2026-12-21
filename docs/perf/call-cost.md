# The cost of calling between x64 code and Wine (Box64EC dynarec), 2026-12-22

**Mac only** (Apple M2 Pro, host Wine, host-built box64ec, dynarec). Nothing here has run on the
phone yet; the device build is compiled only. Mac numbers are not comparable with the device
(docs/perf/benchmarks.md section 3), but before/after on the same Mac is what this compares.

## Result

`tests/perf` full suite, `-O3` host builds of the same source, 3 runs of each build interleaved
(base, new, base, new, ...), mean and (min-max) as % of native `perf-aarch64.exe` on the same Mac.
"Overhead" is the time per call above native. The Mac was shared with other jobs (load average
40-60), which is why the CPU-bound tests move by a few points between runs; the call tests are
stable to about 0.3 points.

| test | unit | native | before (0001-0010) | after (0001-0014) | speed-up | overhead per call |
|---|---|---:|---:|---:|---:|---:|
| `gettickcount` | calls/s | 1105 M | 5.5 % (5.4-5.6) | 7.8 % (7.7-8.0) | 1.43x | 15.6 -> 10.6 ns |
| `getcurrentthreadid` | calls/s | 1103 M | 5.5 % (5.4-5.6) | 7.9 % (7.6-8.1) | 1.44x | 15.7 -> 10.6 ns |
| `critsec` (2 calls) | pairs/s | 110 M | 25.9 % (25.7-26.1) | 31.0 % (30.3-31.8) | 1.20x | 25.9 -> 20.2 ns |
| `qpc` | calls/s | 48.6 M | 45.3 % (43.2-46.5) | 61.2 % (59.5-62.3) | 1.35x | 24.9 -> 13.1 ns |
| `ntqpc` (x64 syscall stub) | calls/s | 48.7 M | 8.6 % (8.3-9.0) | 69.6 % (67.3-71.2) | 8.1x | 218 -> 9.0 ns |
| `libm` | calls/s | 138 M | 27.1 % (26.5-27.6) | 37.5 % (36.7-37.9) | 1.38x | 19.6 -> 12.1 ns |
| `memset_small` | calls/s | 430 M | 12.0 % (11.9-12.2) | 15.5 % (15.2-15.8) | 1.29x | 17.0 -> 12.7 ns |
| `memcpy_small` | calls/s | 150 M | 32.3 % (31.6-32.9) | 39.8 % (38.9-40.7) | 1.23x | 14.0 -> 10.1 ns |
| `strlen_small` | calls/s | 65.8 M | 48.5 % (47.5-49.8) | 57.0 % (56.1-58.4) | 1.18x | 16.2 -> 11.5 ns |
| `malloc_free` | pairs/s | 37.1 M | 40.6 % (39.5-41.8) | 48.4 % (47.7-49.0) | 1.19x | 39.5 -> 28.8 ns |
| `heapalloc_free` | pairs/s | 42.6 M | 40.9 % (40.0-42.1) | 50.5 % (50.3-50.6) | 1.24x | 34.0 -> 23.0 ns |
| `sort_qsort` (callbacks) | sorts/s | 9261 | 10.2 % (10.1-10.4) | 17.1 % (16.6-17.4) | 1.67x | about 40 -> 22 ns per callback |
| geometric mean, all 39 tests | | 100 % | 43.1 % (42.6-44.2) | 49.5 % (48.7-50.0) | 1.15x | |

(Per callback: the extra time per sort divided by about 23,900 comparisons for 2048 elements.)

0 checksum mismatches in every run (dynarec: 3 full runs of each build plus about 30 filtered
runs during the work; interpreter: one full run of each, 99-102 % of before, i.e. unchanged).
Raw files: `build/perf-callcost/native.txt`, `Gbase{1,2,3}-1.txt`, `Gfinal{1,2,3}-1.txt`,
`interp-{base,final}.txt`. Host DLLs there: `box64ec-base.dll` (0001-0010) and
`box64ec-final3.dll` (0001-0014 as committed; the runs above used `box64ec-final2.dll`, which
differs only in when 0014 reads ntdll's check_icall slot).

`coldcode_first` on the Mac reads 38 k fn/s after against 61 k before in these runs. It does
not look like a translation cost (none of the patches touches translation): the same
after-build gives 58-62 k with any `PERF_FILTER`, or with a `perf-x86_64.exe` that has one more
line of code in `perf_run`, and the FPSR change below, which only changes what happens after a
native call returns, produced the same drop on its own. Most likely it is the host's W^X
emulation (two signals per new block, benchmarks.md section 3) reacting to where code lands in
16 KB host pages; the device has the dual-mapped pool instead. Check it on the phone (below).

## The patches (`patches/box64/0011` to `0014`)

Box64 source with the series: `build/box64-callcost-src` (git clone of `vendor/box64`, branch
`winios/jit-split` + 4 commits). The series applies to the pinned commit with
`patch -p1` exactly as `scripts/build-box64-ios.sh` does (checked: the result equals the clone).
Like 0001-0010 these are WiniOS-local patches: upstream Box64 does not take AI-written pull
requests (its AGENTS.md), so they are not meant to be sent there as they are.

1. **0011 Return from fast native calls without a round trip through emu.** The x64 to native
   path (`arm64_ec_fast_forward`, `RetToEntryThunk`, `arm64_ec_fast_resume` in
   `src/dynarec/arm64/arm64_next_ec.S`) spilled every guest register to `emu` and reloaded it,
   both ways, and stored all 16 XMM registers on the way back. Now the registers move between
   the JIT map and the ARM64EC map with `mov`; only XMM0-3 are stored back (the return value,
   XMM0-3 for a `__vectorcall` HVA), unless an x64 entry happened during the call (a callback
   overwrote `emu`'s XMM copy): the callback entry and `context_to_emu` then set a new DIRTY
   bit in the call's record on the CALLRET stack and the return stores all 16 as before. A
   call with a CALLRET pair returns to the pair's native address with `ret` (the JIT entered
   the call with `blr`, so the return stack predicts it) instead of a 4-level jump table
   lookup and `br`. The MXCSR and cross-process-work cases keep the old code.
2. **0012 Keep the return stack paired across callbacks.** A native to x64 callback cost three
   return mispredictions and left the native caller's return stack one entry off (every later
   return in qsort mispredicted). The callback's CALLRET sentinel now points at the instruction
   after `enter_jit_frame`'s `bl arm64_prolog_callback` (a `bl arm64_epilog`), and
   `ExitFunctionEC` goes back into an exit thunk continuation with `ret` instead of `br`.
3. **0013 Fewer stores on the fast callback entry.** The SIMD registers were stored twice
   (ContextAmd64 and emu) and RAX..R15 copied from ContextAmd64 into emu; now only the slow path
   fills ContextAmd64's SIMD copy and `arm64_prolog_callback` loads the GPRs from ContextAmd64.
4. **0014 Call ntdll's native syscall functions from x64 syscall stubs.** An x64 call to an
   ntdll `Nt*` export ran Wine's x64 syscall stub in the JIT, whose `syscall` raised
   STATUS_EMULATION_SYSCALL (a full exception round trip, 217 ns). `LinkNext` now asks Wine's
   own `__os_arm64x_check_icall` (from ntdll's CHPE metadata) for the native function, checks it
   is ntdll EC code with an entry thunk in ntdll, and calls it like any exported EC function; a
   small jump table routine (`arm64_ec_syscall_forward_direct`) takes later calls straight there.
   Calls that work on the caller's own context keep the exception path (NtContinue,
   NtContinueEx, NtRaiseException, NtGet/SetContextThread, NtCallbackReturn,
   NtSetInformationThread). Entries are dropped with the others when the stub's memory changes
   protection (a program hooking ntdll).

Per-step numbers (filtered runs, same Mac): 0011 took `gettickcount` 5.5 to 7.7 %, `libm` 26 to
37 %, `critsec` 25 to 31 %; 0012 `sort_qsort` 10 to 14 %; 0013 14 to 17 %; 0014 `ntqpc` 9 to 69 %.

## Correctness checks (Mac)

* Full suite, dynarec and interpreter: 0 checksum mismatches (above).
* New `tests/perf/calltest.c` (x64, not built by `build.sh`; build line in its header):
  XMM6-15 and RBX/RSI/RDI/R12-R15 across a native call, across `qsort` with 4874 x64
  callbacks that clobber XMM0/1/4/5, across `SleepEx` with an x64 APC; 12 different ntdll
  syscalls called directly from x64 (NtCreateFile with 11 arguments, NtWrite/ReadFile,
  events, NtAllocate/FreeVirtualMemory, an APC delivered during an alertable
  NtDelayExecution); MXCSR rounding set by a native `_controlfp` seen by x64 `stmxcsr`.
  All pass before and after, dynarec and interpreter. With `BOX64_LOG=2` box64ec prints one
  line per syscall stub it calls directly.
* `pe-crash` x64 (null, seh, thread, stub, abort), `pe-hello` x64, `pe-runtimes` x64: same
  output and exit codes as before. (`WINIOS_CRASH=thread` sometimes hangs in winedbg's
  backtrace on the host, before and after alike.)

## Device build (compiled only) and how to stage it

```sh
# the device DLL, built tonight from the same source (A12 + ThinLTO, like box64-ios-perf-lto-a12):
build/box64-ios-callcost/arm64ec/box64ec.dll     # ARM64EC, 16 KB sections, imports ntdll.dll only, no x18
# rebuild it with the official script (patches/box64 now holds 0001-0014):
BOX64_OUT=build/box64-ios-callcost BOX64_OPT="-O3 -g -DNDEBUG -mcpu=apple-a12" BOX64_LTO=1 \
  scripts/build-box64-ios.sh arm64ec
# stage it (main session; stage-all wipes build/wine-runtime):
BOX64EC=$PWD/build/box64-ios-callcost/arm64ec/box64ec.dll scripts/stage-all.sh --x64
```

Note: with 0011-0014 in `patches/box64`, the next default `scripts/build-box64-ios.sh` run of
any output directory re-prepares its source and includes them.

What needs the phone:

1. `perf-x86_64.exe` with the debugger attached (`-winedebug=err+all`, docs/perf/benchmarks.md
   section 4): 0 checksum mismatches, and the call rows of results.md (`gettickcount` 5.5 %,
   `sort_qsort` 9.9 %, `ntqpc` 12 %, `critsec` 27 %, `libm` 24 %, `memset_small` 13 %) against
   the new build; also `coldcode_first` (see above).
2. `calltest-x86_64.exe` under JIT and without (interpreter): "ALL PASSED".
3. x64 programs with JIT: Notepad++ x64 (type, Find, Save As), PuTTY, a game (Celeste is
   x64 .NET/FNA: callbacks and syscalls from the JIT'd runtime), and the pe-crash x64 modes.
4. Interpreter (no debugger): unchanged code paths except the callback entry's SIMD capture
   (now at `.Lenter_slow`, which the interpreter always takes); a Notepad++ start is enough.

## Tried and not kept

* **Not reading FPSR on the way back** (`arm64_ec_fast_resume` and the callback entry compare
  FPCR and FPSR with the values the known MXCSR was captured with). The FPSR read waits for
  everything before it: dropping it gave `critsec` +16 %, `libm` +6 %, `gettickcount` +8 % on
  top of 0011. It means that the sticky exception flags raised by native code are no longer
  copied into the emulated MXCSR (the JIT's `stmxcsr` does not report its own instructions'
  flags either unless `BOX64_SSE_FLUSHTO0`). Left out because it changes what x64 code sees;
  the commit is kept as `callcost-with-fpsr` in `build/box64-callcost-src`
  (`git -C build/box64-callcost-src show 77cacd8`) if that trade is wanted.
* Reading FPCR costs nothing measurable (removing both FPCR reads changed nothing). The
  sampling profile puts many samples on `mrs` instructions: skid from what precedes them.
* A dedicated exit to native code for `arm64_ec_fast_forward` (skipping ExitFunctionEC's
  checks that cannot fail there, about 10 instructions): within noise. Note for anyone trying
  again: the x64 return address must be popped through a general register (SP is 8 mod 16:
  SP alignment fault) and entry thunks read stack arguments through x4.
* Store-forwarding of ContextAmd64 (8-byte stores read back as 16-byte pairs): no change.

## Where the time goes now (Mac sampling profile, `gettickcount`)

About 11 ns over native per call (profile of 0011-0013 plus the FPSR change):
`arm64_ec_fast_forward` (checks, record, register moves, XMM loads) 27 %, `arm64_ec_fast_resume` 23 %, `ExitFunctionEC` 20 %, `RetToEntryThunk` 5 %,
kernel32's entry thunk and GetTickCount itself 10 %, JIT code 15 %. No single hot spot is
left; it is about 200 instructions per round trip. A callback (`sort_qsort`) is about 22 ns:
`enter_jit`/`enter_jit_frame` about 60 % of the box64ec samples, then
`arm64_prolog_callback`/`arm64_epilog` and `ExitFunctionEC`.

## Ideas (not done)

* Cache per-thread pointers (CPU area, emu, PEB's cross-process work list) instead of the
  TEB walk (`mrs tpidrro_el0` + 2 loads) that each of the 5 transition pieces does.
* Skip the EC-bitmap check of the return address in `arm64_ec_fast_forward` when the CALLRET
  pair matches (the return address is then the instruction after a JIT'd `call`).
* A fully register-based callback entry: `enter_jit` stores the EC registers into ContextAmd64
  before it knows the path; the fast path could go to the JIT with them in registers and
  write ContextAmd64 only when it leaves (or on the slow path).
* With the FPSR patch above, `gettickcount` would be about 8.3 % and `critsec` 36 % on the Mac.
* Other stub kinds `__os_arm64x_check_icall` resolves (fast-forward sequences, `jmp [rip+x]`
  chains) are still run in the JIT; they cost one extra block each, not an exception.
* win32u syscall stubs (`NtUser*`/`NtGdi*`, numbers with 0x1000 set) are not in Wine's
  `arm64ec_syscalls[]` and still take the exception path: x64 programs normally reach them
  through user32/gdi32 (EC code), so this matters only for programs calling win32u directly.
