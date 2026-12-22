# M5: misaligned atomics (x86-64 locks at any address on ARM64), 2026-12-22

Everything here was run **on the Mac only** (Apple M2 Pro, macOS, the project's host Wine
`build/wine-host` and box64ec built for the host). The iOS Wine with the fix was **compiled only**
(`build/ma-wine-ios`); the phone was not available.

**Read section 10 first**: phone results, the real cause there, and the fix that replaces most of
sections 5 and 9.

## Verdict

- **Steam's web helper crash 1 is fixed**: Wine patch `patches/wine/apps/0028` makes ntdll's
  critical sections, SRW locks, condition variables, run-once blocks and barriers work at any
  address in an x86-64 process, as on Windows x64. With it, `steamwebhelper.exe` raises no
  `EXCEPTION_DATATYPE_MISALIGNMENT` any more and gets to crash 2 of `docs/m5/steam.md` section 5
  (`EXCEPTION_STACK_OVERFLOW` at `ntdll+0xb622c`), which is a separate bug.
- Box64 had a second, older problem: x86 `lock` instructions on misaligned data **lost updates under
  contention** (2 to 23 % of increments, dynarec and interpreter) and some **faulted** when the value
  crossed 16 bytes. Box64 patches `0031` and `0032` make every misaligned case **inside a 16-byte
  granule** exact (dynarec and interpreter). Values that **cross 16 bytes** are still not handled
  properly by Box64 (faults for `lock or` and 16-bit `lock xadd` in the dynarec, lost updates in
  the interpreter): see "Not fixed".
- Cost of the fix on aligned objects: one test and a not-taken branch; uncontended
  EnterCriticalSection + LeaveCriticalSection pairs measured the same before and after
  (`tests/perf` `critsec`, native ARM64EC and x64, three alternating runs each, within run-to-run noise).

## 1. What the hardware does (measured)

x86 `lock` instructions work at any address. On ARM64:

| Access (Apple M2, macOS) | Inside a 16-byte granule | Crossing 16 bytes |
|---|---|---|
| 32/64-bit exclusive (`LDAXR`/`STLXR`), misaligned | works, atomic (contention tests exact) | **alignment fault** |
| LSE atomics (`LDADDAL`, `SWPAL`, ...), misaligned (FEAT_LSE2) | works, atomic | **alignment fault** |
| 16-bit exclusive (`LDAXRH`/`STLXRH`) at an odd address | works, atomic (corrected 2026-12-22 with `probe-aarch64.exe`; the lost updates seen first came from Box64's interpreter, not from the CPU) | alignment fault |
| 16-byte exclusive pair (`LDAXP`/`STLXP`), 16-byte aligned | single-copy atomic | - |

Architecturally, exclusives must be naturally aligned and LSE2 only relaxes the LSE atomics and
LDAPR/STLR family; the Apple cores tolerate more, and Box64's dynarec already relies on that when
`cpuext.uscat` (LSE2) is set. No instruction is atomic across 16 bytes.

Wine's own ARM64EC code (ntdll) uses `LDAXR`/`STLXR` loops for its `Interlocked*` functions. An
x86-64 program's critical section at `...a96` (Steam: `LockCount` at `...a9e`, 4 bytes crossing
`...aa0`) therefore faulted in `RtlEnterCriticalSection`.

## 2. Test program: `tests/pe-atomics`

`tests/pe-atomics/atomics.c`, built by `tests/pe-atomics/build.sh` (vendor/llvm-mingw, `-O2 -Wall`):

- `build/atomics-x86_64.exe`: the real test (x64 code: its `lock` instructions run through
  box64ec, its Win32 calls reach Wine's native ARM64EC ntdll, as Steam's do).
- `build/atomics-arm64ec.exe`: the same as native ARM64EC code (its Win32 rows are valid; its
  `lock*` rows use the compiler's ARM64 atomics, which fault across 16 bytes on Windows on ARM too).

Each case runs in its own child process (a fault or hang in one case doesn't stop the others) and
prints one `PASS`/`FAIL` line; a vectored exception handler reports faults with module + offset;
30 s timeout per case reports hangs. An object at offset `off` lives at a 64-byte aligned address
+ `off`; offsets 0, 1, 2, 4, 6, 8, 12, 14, 54, 60 (crossing 16 and 64 bytes depending on the
field). 4 threads, 20000 iterations each in the contention parts.

| Test | What |
|---|---|
| `cs`, `cs-spin` | `InitializeCriticalSection[AndSpinCount]`, Enter/Leave (recursive), TryEnter, 4-thread contention with a mutual-exclusion check, Delete. Key field `LockCount` at +8 |
| `srw` | `SRWLOCK` exclusive/shared/try, 4 threads mixing shared and exclusive with an exclusion check |
| `initonce` | `InitOnceExecuteOnce` raced by 4 threads (callback must run once), `InitOnceBeginInitialize`/`Complete` |
| `condvar` | `CONDITION_VARIABLE` with a critical section and with an SRW lock, producer + 3 consumers, timeout |
| `waitonaddr` | `WaitOnAddress`/`WakeByAddressSingle`/`All`, 4 and 8 bytes, timeout |
| `lock32`, `lock64` | x86 `lock xadd`, `inc`, `dec`, `cmpxchg` (match, no match, high bytes only), `xchg`, `or`, `and`, `xor`, `bts`, `btr`, `sub`, `neg`; contention: 4 threads with `lock xadd`, `lock add`, a `cmpxchg` loop, `lock inc` |
| `lock16` | 16-bit `lock xadd`, `cmpxchg`, `xchg`, contention |
| `cmpxchg16b`, `slist` | aligned only: x64 requires 16-byte alignment for `cmpxchg16b` and SLIST headers (it raises #GP otherwise) |

Kernel32 exports: on x64, Windows (and Wine) export no `Interlocked*` functions except the SList
ones (`InterlockedPushEntrySList`, `InterlockedPopEntrySList`, `InterlockedFlushSList`,
`InterlockedPushListSList[Ex]`), which the `slist` test calls; the others are compiler intrinsics
(`lock` instructions, i.e. Box64's job).

Run on the Mac (`tests/pe-atomics/host-run.sh`, a fresh copy of `build/prefix-template` per run):

```sh
tests/pe-atomics/build.sh
tests/pe-atomics/host-run.sh                                   # build/wine-host + box64-host-perf, dynarec
BOX64_DYNAREC=0 tests/pe-atomics/host-run.sh                   # interpreter
tests/pe-atomics/host-run.sh --wine build/ma-wine-host --box64ec build/ma-box64-host/arm64ec/box64ec.dll
ATOMICS_FILTER=srw,cs ATOMICS_OFFSETS=14 ATOMICS_REPEAT=50 tests/pe-atomics/host-run.sh ...   # stress
tests/pe-atomics/host-run.sh ... srw 14                        # one case in-process
```

Options (environment): `ATOMICS_FILTER` (comma-separated substrings of test names),
`ATOMICS_OFFSETS`, `ATOMICS_REPEAT`, `ATOMICS_ITERS`, `ATOMICS_TIMEOUT`, `ATOMICS_LOCKOP` (0-3:
every contention thread uses only `lock xadd`, `lock add`, the `cmpxchg` loop or `lock inc`).
Logs: `build/atomics-host/<tag>.log`, summaries `build/atomics-host/*.txt`.

## 3. Results (Mac only)

Before: `build/wine-host` + `build/box64-host-perf` (patches 0001-0009). After: `build/ma-wine-host`
(Wine patch 0028) + `build/ma-box64-host` (Box64 patches 0001-0014 of the tree + 0031 + 0032).
"Key field" is where the atomically used field lies (crossing 16/64 bytes or not); in Wine's SRW
lock only the low 4 bytes of the 8-byte `SRWLOCK` are used.

| | dynarec | interpreter |
|---|---|---|
| Before | 66 / 91 pass | 65 / 91 pass |
| Wine 0028 only (Box64 unchanged) | 78 / 91 | - |
| After (Wine 0028 + Box64 0031, 0032) | 85 / 91 | 83 / 91 |
| `atomics-arm64ec.exe`, Win32 tests only (63 cases), before / after | 54 / 63, 63 / 63 | - |

Stress, after: `cs`, `cs-spin`, `srw`, `condvar`, `initonce` at offsets 1, 6, 12, 14, 54, 60,
25 times each: 750 / 750 (dynarec); at 6, 14, 54, 10 times each: 150 / 150 (interpreter).

Every case that is not "ok" in at least one run (the other 65 cases, all aligned and many
misaligned ones, pass in all four runs):

| Test | Offset | Key field | Before, dynarec | Before, interpreter | After, dynarec | After, interpreter |
|---|---|---|---|---|---|---|
| cs | 6 | crosses 16 | **fault** in ntdll (EnterCriticalSection) | **fault** in ntdll (EnterCriticalSection) | ok | ok |
| cs | 54 | crosses 64 | **fault** in ntdll (EnterCriticalSection) | **fault** in ntdll (EnterCriticalSection) | ok | ok |
| cs-spin | 6 | crosses 16 | **fault** in ntdll (EnterCriticalSection) | **fault** in ntdll (EnterCriticalSection) | ok | ok |
| cs-spin | 54 | crosses 64 | **fault** in ntdll (EnterCriticalSection) | **fault** in ntdll (EnterCriticalSection) | ok | ok |
| srw | 14 | crosses 16 | **fault** in ntdll (AcquireSRWLockExclusive) | **fault** in ntdll (AcquireSRWLockExclusive) | ok | ok |
| initonce | 12 | crosses 16 | **fault** in ntdll (InitOnceExecuteOnce) | **fault** in ntdll (InitOnceExecuteOnce) | ok | ok |
| initonce | 14 | crosses 16 | **fault** in ntdll (InitOnceExecuteOnce) | **fault** in ntdll (InitOnceExecuteOnce) | ok | ok |
| initonce | 60 | crosses 64 | **fault** in ntdll (InitOnceExecuteOnce) | **fault** in ntdll (InitOnceExecuteOnce) | ok | ok |
| condvar | 14 | crosses 16 | **fault** in ntdll (WakeConditionVariable) | **fault** in ntdll (WakeConditionVariable) | ok | ok |
| lock32 | 1 | misaligned | **lost 4.7 %** of updates | **lost 22.9 %** | ok | ok |
| lock32 | 2 | misaligned | **lost 6.4 %** | **lost 22.7 %** | ok | ok |
| lock32 | 6 | misaligned | **lost 2.2 %** | **lost 23.3 %** | ok | ok |
| lock32 | 14 | crosses 16 | **fault** in x64 code (`lock or`) | **lost 23.1 %** | **fault** in x64 code (`lock or`) | **lost 23.3 %** |
| lock32 | 54 | misaligned | **lost 11.0 %** | **lost 4.7 %** | ok | ok |
| lock64 | 1 | misaligned | **lost 5.1 %** | **lost 19.9 %** | ok | ok |
| lock64 | 2 | misaligned | **lost 3.9 %** | **lost 21.1 %** | ok | ok |
| lock64 | 4 | misaligned | **lost 8.0 %** | **lost 24.1 %** | ok | ok |
| lock64 | 6 | misaligned | **lost 4.4 %** | **lost 2.8 %** | ok | ok |
| lock64 | 12 | crosses 16 | **fault** in x64 code (`lock or`) | **fault** in x64 code (`lock xadd`) | **fault** (`lock or`) | **fault** (`lock xadd`) |
| lock64 | 14 | crosses 16 | **fault** in x64 code (`lock or`) | **fault** in x64 code (`lock xadd`) | **fault** (`lock or`) | **fault** (`lock xadd`) |
| lock64 | 54 | misaligned | **lost 4.2 %** | **lost 23.2 %** | ok | ok |
| lock64 | 60 | crosses 64 | **fault** in x64 code (`lock or`) | **fault** in x64 code (`lock xadd`) | **fault** (`lock or`) | **fault** (`lock xadd`) |
| lock16 | 1 | misaligned | **lost 4 of 32000** | **lost 2.5 %** | ok | **lost 8.0 %** |
| lock16 | 7 | misaligned | ok | **lost 3.1 %** | ok | **lost 7.6 %** |
| lock16 | 15 | crosses 16 | **fault** in x64 code (16-bit `lock xadd`) | **fault** in x64 code (16-bit `lock cmpxchg`) | **fault** (16-bit `lock xadd`) | **fault** (16-bit `lock cmpxchg`) |
| lock16 | 63 | crosses 64 | **fault** in x64 code (16-bit `lock xadd`) | **fault** in x64 code (16-bit `lock cmpxchg`) | **fault** (16-bit `lock xadd`) | **fault** (16-bit `lock cmpxchg`) |

"lost" is the share of increments missing after the 4-thread contention (single-threaded value
checks passed); faults are `EXCEPTION_DATATYPE_MISALIGNMENT`. A fault in a `lock*` test stops that
case at the first faulting instruction, so later instructions of the same case are not covered.

Always fine, before and after: every aligned case; `waitonaddr` at every offset (Wine only
compares and hashes the address); `cmpxchg16b` and `slist` at 16-byte alignment; Win32 objects
whose atomically used field stays inside 16 bytes (the hardware tolerates those, see section 1).
An early `waitonaddr` "returned too early" failure was the test's fault (`GetTickCount`
granularity), now measured with `QueryPerformanceCounter`.

## 4. The Wine fix: `patches/wine/apps/0028-WINIOS-ntdll-Handle-misaligned-synchronization-objec.patch`

`dlls/ntdll/sync.c`, `#ifdef __arm64ec__` only (native ARM64 processes and other architectures
compile to exactly the old calls: Windows on ARM requires natural alignment as well). Every atomic
operation in sync.c on application memory (critical section `LockCount` and the `LockSemaphore`
word, SRW lock word and its 16-bit waiter count, condition variable, run-once pointer, barrier
counters including their `ReadAcquire`/`WriteRelease`) goes through `sync_cmpxchg`,
`sync_cmpxchg_ptr`, `sync_add`, `sync_xchg`, `sync_add16`, `sync_read_acquire`,
`sync_write_release`:

- aligned: the old inline `Interlocked*` after one `tst`/`b.ne`. The address goes through an empty
  `asm` first: clang otherwise assumes a `RTL_CRITICAL_SECTION *` is 8-byte aligned and deletes
  the test (the first build of the fix still faulted for exactly that reason). The slow path is
  `noinline, cold, preserve_most`, so the fast path keeps the old register usage (without
  `preserve_most` `RtlEnterCriticalSection` saved two more register pairs and x64 critsec pairs
  were ~3 % slower).
- misaligned, inside one 16-byte granule: a compare-and-swap of the whole granule with a 16-byte
  exclusive pair (`LDAXP`/`STLXP`, which clang emits for `__atomic_compare_exchange_n` on an
  `unsigned __int128`; the iOS build, compiled with `-mcpu` for an LSE CPU, gets `CASPAL` on the
  16-byte aligned granule instead, equally atomic). Single-copy atomic, so exact against every other atomic on the granule,
  including Box64's (which uses ordinary exclusives/LSE atomics inside 16 bytes), and against plain
  stores to neighbouring fields (they clear the exclusive monitor).
- misaligned, crossing 16 bytes: a spin lock from a table of 64, hashed on the 16-byte boundary
  being crossed (so every value crossing the same boundary uses the same lock, whatever its start
  or size); under it, read the bytes in the second granule, compare-and-swap the first granule with
  the exclusive pair, then store the bytes of the second granule. Exact between Wine callers, and
  against atomics on fields wholly in the first granule (the SRW waiter count).

A first version used Box64's scheme for the crossing case (exclusive on the first byte, plain
store of the whole value). It hung `srw` at offset 14 in 3 of 60 runs: the plain store of the
4-byte lock word over the 16-bit waiter count wiped out a concurrent atomic add to that count.
The granule-pair version: 0 failures in 900 stress runs (section 3).

### Consistency with x86 code doing `lock` operations on the same variable

The user asked that both sides use the same lock or be otherwise consistent:

- Inside a 16-byte granule both sides use single-copy-atomic instructions on the same bytes
  (Wine: `LDAXP`/`STLXP` on the granule; Box64 after 0031/0032: `LDAXR`/`STLXR` or LSE atomics on
  the value). No lock is needed; each side's store makes the other's exclusive fail and retry.
- Across 16 bytes there is no common lock: Box64 can't take a spin lock that lives in ntdll, and
  its own crossing-16 paths are either missing (fault) or the first-byte scheme, which is not
  atomic even against itself. Wine-to-Wine is exact; x86 `lock` code and Wine updating the same
  crossing-16 variable at the same time is not. In practice x86 programs touch their critical
  sections, SRW locks etc. only through the API, so the API objects themselves are fine. The way
  to make it exact is in "Ideas" below (ntdll exports the CAS, box64ec calls it).

## 5. Box64: `patches/box64/0031`, `0032`

- `0031-WINIOS-Box64EC-Take-LSE2-uscat-from-the-processor-fe.patch`: under Wine, box64ec read
  LSE2 (`cpuext.uscat`) only from the registry value `CP 403A` (`ID_AA64MMFR2_EL1`), which Wine
  does not write, so the dynarec treated every misaligned `lock` operation as needing its
  fallback: the first-byte scheme (load the value, `LDAXRB` the first byte, `STLXRB` it, plain
  store of the whole value), which loses updates against any concurrent writer. Now
  `IsProcessorFeaturePresent(PF_ARM_LSE2_AVAILABLE)` sets it (Wine reports the real ARM
  features to ARM64EC code). A12/A13 phones have no LSE2, so nothing changes there.
- `0032-WINIOS-Box64EC-Use-atomics-for-misaligned-LOCK-opera.patch`: the interpreter
  (`BOX64_DYNAREC=0`) made the same choice from the bare alignment; `lock_misaligned()` in
  `x64run_private.h` now applies the dynarec's rule (fallback only when crossing 16 bytes, or
  without LSE2) at every misaligned check in `x64runf0.c` and `x64run66f0.c` (31).

Both apply on top of the current series 0001-0014 (checked with a fresh `git archive` of the base
+ `patch`, as `scripts/build-box64-ios.sh` does). Other agents use 0011-0030.

### Not fixed in Box64 (all values crossing 16 bytes, plus one 16-bit case)

- dynarec: `lock or Ed,Gd` (32/64-bit) and 16-bit `lock xadd` have no misaligned path and fault;
  the opcodes that have one (`add`, `sub`, `xor`, `xadd`, `cmpxchg`, `inc`/`dec`, ...) use the
  first-byte scheme, which loses updates under contention. Not every `lock` form is in the test
  (`and`, `adc`, `sbb`, `btc`, `not` and the `Ib`/`Id` forms are only partly covered).
- interpreter: 64-bit `lock xadd` and 16-bit `lock cmpxchg` fault; the rest use the first-byte
  scheme or the global mutex (not consistent with each other or with the dynarec).
- interpreter: 16-bit `lock` operations at odd addresses inside 16 bytes still lose updates (a
  Box64 bug, not the CPU; the dynarec is exact).

All of these are fixed by patch 0034 (section 10).

## 6. Steam (Mac only)

Same setup as `docs/m5/steam.md` section 8 (`ecwine.sh`), on an APFS clone of its prefix
(`build/ma-steam/prefix-ec`, `home-ec`), `WB=build/ma-wine-host`, box64ec from
`build/ma-box64-host`, `WINEDEBUG=+seh,+process`, `steam.exe -noverifyfiles`, 150 s:

| | `docs/m5/steam.md` (build/wine-host) | with Wine 0028 |
|---|---|---|
| `EXCEPTION_DATATYPE_MISALIGNMENT` | in `RtlEnterCriticalSection`, every web helper start | **none** |
| web helper | dies at crash 1 | run 1 (150 s): started 15 times, 15 `EXCEPTION_STACK_OVERFLOW` at `ntdll+0xb622c` (crash 2); run 2 (final build, 120 s): 12 |

So the web helper gets past crash 1 without the scout's test patch (which also raised the minimum
stack to 8 MB; this build doesn't). The exceptions after that are the same as in the scout's runs
with its test patch (`steam-scout/logs/ec8.log`, `ec9.log`): access violations at
`ntdll+0x682e8` before each stack overflow (27 in run 2; 21 and 23 there), then crash 2, which is
next. Logs: `build/ma-steam/steam1.log`, `steam2.log`.

## 7. Builds (all in this agent's own directories)

| What | Where | How |
|---|---|---|
| Wine worktree | `build/ma-wine-src`, branch `winios/misaligned` (= `winios/apps`), change uncommitted | `git -C vendor/wine worktree add` |
| Host Wine source | `build/ma-host-src`, branch `winios/misaligned-host` (= `winios/prefix-host`, what `build/wine-host` is built from) + the same diff | worktree |
| Host Wine | `build/ma-wine-host` | APFS clone of `build/wine-host` with `srcdir` in `Makefile`/`config.status` pointed at `build/ma-host-src` (source files dated 2020 so only `sync.c` rebuilds), `make dlls/ntdll/all` with llvm-mingw on `PATH` |
| iOS Wine (compiled only) | `build/ma-wine-ios` | APFS clone of `build/wine-ios`, `srcdir` pointed at `build/ma-wine-src` (file dates copied from `vendor/wine`), then `WINE_SRC=build/ma-wine-src WINE_OUT=build/ma-wine-ios scripts/build-wine-ios.sh -j4` |
| Box64 worktree | `build/ma-box64-src`, branch `winios/misaligned-atomics` (= `winios/jit-split`), change uncommitted | worktree |
| box64ec for the host Wine | `build/ma-box64-host/arm64ec/box64ec.dll` | `WINIOS_USD_ADDRESS=0x7fffe0000 BOX64_OUT=build/ma-box64-host BOX64_OPT="-O3 -g -DNDEBUG" scripts/build-box64-ios.sh arm64ec`, then `ninja -C build/ma-box64-host/arm64ec` after editing its `src/` |
| box64ec for the phone | `build/ma-box64-ios/arm64ec/box64ec.dll` | `BOX64_OUT=build/ma-box64-ios scripts/build-box64-ios.sh arm64ec` (patches 0001-0032) |

The patch files were made with `git commit-tree` + `git format-patch` (no branch was moved).

## 8. Staging for the phone (not done)

```sh
WINE_BUILD=build/ma-wine-ios BOX64EC=build/ma-box64-ios/arm64ec/box64ec.dll \
  WINE_RUNTIME=build/ma-wine-runtime scripts/stage-all.sh --x64
cp tests/pe-atomics/build/atomics-x86_64.exe build/ma-wine-runtime/tests/   # x64: runs translated, needs no signed pages
```

then build the app against that runtime as usual and run `atomics-x86_64.exe` (no arguments: all
cases; it needs `CreateProcess` for the child processes, otherwise run `atomics-x86_64.exe <test>`
per test). Expected on the phone: Apple A-series cores newer than A13 have LSE2 like the M2;
whether they tolerate misaligned exclusives inside 16 bytes the same way is not verified.

## 9. Ideas (proposed for docs/IDEAS.md, not added there)

- **One crossing-16 CAS for Wine and Box64.** *(Done, section 10.)* Export `misaligned_cmpxchg` from ntdll (a WiniOS
  export like `__wine_winios_jit_alloc`, normal calling convention); box64ec resolves it at start
  (own copy of the same algorithm if missing) and uses it for every `lock` operation whose value
  crosses 16 bytes: in the interpreter instead of the first-byte loops and the global mutex, in the
  dynarec as a `CALL` to one helper (`op`, address, operand, size; returns the old value, flags
  computed after it as on the aligned path) from the existing `MARK3`-style misaligned branches,
  and a new branch for the opcodes that have none (`lock or Ed,Gd`, 16-bit `xadd`, ...). Then x86
  code and Wine use the same spin lock and every case in `tests/pe-atomics` passes. Needs care:
  flag state across the branch in the dynarec, and every `lock` form has to be covered
  (extend `lock32`/`lock64` with the `Ib`/`Id`, `adc`/`sbb`/`btc`/`not` forms first).
- **Box64 interpreter, 16-bit at odd addresses**: use LSE (`LDADDALH`, `CASALH`) when
  `cpuext.atomics`, as the dynarec does. *(Done differently, section 10.)*
- **More features from IsProcessorFeaturePresent in box64ec**: Wine reports
  `PF_ARM_V83_LRCPC_INSTRUCTIONS_AVAILABLE` too, but `hostext_wine.c` reads LRCPC only from the
  registry (`CP 4031`), which Wine doesn't write; LRCPC2 has no PF_ value, so the dynarec's
  `use_lrcpc` stays off either way unless Wine writes the `CP 40xx` values (it could, from
  `hw.optional.arm.FEAT_*`).
- **Run `atomics-x86_64.exe` on the phone** (staging in section 8): confirms the A-series cores
  behave like the M2 for misaligned exclusives inside 16 bytes, which both the dynarec (uscat
  path) and Wine's aligned path rely on.
- **Upstream**: the ntdll change is a plain Wine ARM64EC bug (any ARM64 host), not WiniOS-specific.

## 10. Phone results 2026-12-22 and fix

Status: fix tested **on the Mac only** (M2 Pro); the iOS builds are **compiled only**.

### What the phone showed

- `probe-aarch64.exe` (native code, no Box64; log `build/q1222/probe.log`): on the A20 Pro every
  primitive (`LDXR/STXR`, `LDAXR/STLXR`, `LDADD`, `CAS`, `SWP`, `LDAXP`/`CASPAL` on the granule) and
  every mixed pair is exact at all offsets inside 16 bytes; everything that crosses 16 bytes faults,
  also `LDAR`/`LDAPR`/`STLR`. The same as the M2. The CPU is not the problem.
- The same run printed `LSE 0 LSE2 0 LRCPC 0`.
- `atomics-x86_64.exe`: `lock16/32/64` lose updates at misaligned offsets inside 16 bytes, and
  `initonce` faults at offset 12.

### Causes

1. **Wine reported no CPU features on iOS.** `virtual_init_user_shared_data()` fills in the CPU part
   of KUSER_SHARED_DATA (`ProcessorFeatures`, XState, processor count, physical pages). Its only
   caller is `run_wineboot()`, which `build_initial_params()` (`dlls/ntdll/unix/env.c`) skips under
   `__WINIOS__`. The fields stayed 0, so `IsProcessorFeaturePresent()` was FALSE for every ARM64
   feature.
2. **Without LSE2, box64ec uses its first-byte fallback** (section 5), which is not atomic. Test on
   the Mac: leaving out only `init_shared_data_cpuinfo()` makes the old box64ec lose updates at the
   phone's offsets, in both modes (table below).
3. **`initonce` offset 12**: patch 0026 turns acquire loads into `LDAPR`, which faults across 16
   bytes. The host Wine did not have 0026, so the Mac did not show it; with 0026 it does.

### The fix

- `patches/wine/apps/0042`: calls `virtual_init_user_shared_data()` for the first process on iOS.
- `patches/wine/apps/0043`: one compare-and-swap for all misaligned objects. Inside a 16-byte
  granule: `LDAXP`/`STLXP` on the aligned granule. Across 16 bytes: a spin lock hashed on the
  boundary, then the granules. No instruction gets a misaligned address, so it does not depend on
  LSE2 (A12, A13). Exported from ntdll as `__wine_winios_misaligned_cmpxchg`. Also replaces
  misaligned acquire loads and release stores (run-once, `OVERLAPPED.Internal` in kernelbase and
  ws2_32, `IO_STATUS_BLOCK.Status`).
- `patches/box64/0034`: every misaligned `lock` operation, in the dynarec and in the interpreter,
  uses that export (own copy of the algorithm if ntdll lacks it), so x86 code and Wine exclude each
  other. Aligned code only gets an alignment test. The interpreter's `RunF0`/`Run66F0` are compiled
  twice; the normal version restarts a misaligned instruction in a cold second version. Also:
  `xchg` 16/32/64 is now atomic in the interpreter at any address, `lfence`/`sfence`/`mfence` are
  real fences there (they did nothing), and `BOX64_LOG=1` prints the CPU features in use.

### Results (Mac)

`atomics.c` has 328 cases now (91 before). New: 127 locked instruction forms compared with the
aligned result (`forms`), contention for `add`, bit operations, `xchg`, `cmpxchg8b` and a spin lock,
Wine and x86 code on one variable (`mixed`), and a read-only second page (`protect`).

| Build | Cases | Dynarec | Interpreter |
|---|---|---|---|
| before, features reported (Mac) | 91 | 85 pass, 6 fail | 83 pass, 8 fail |
| before, features not reported (as on the phone) | 91 | 74 pass, 17 fail | 74 pass, 17 fail |
| before, features reported | 328 | 207 pass, 121 fail | 169 pass, 159 fail |
| **after**, features reported | 328 | **328 pass** | **328 pass** |
| **after**, features not reported | 328 | **328 pass** | **328 pass** |

The "before" rows with 91 cases use the new Wine and the old box64ec; the 328-case row uses the old
version of both.

### Speed (Mac, both box64ec builds with the same flags, best of 5)

- Aligned `lock` operations: unchanged. Geometric mean of the time, after / before: 0.976 dynarec,
  0.986 interpreter (23 tests). Slower one by one: interpreter `lock inc`/`dec` (32-bit +9 % and
  +21 %, 16-bit `inc` +14 %, 1 to 3 ns); faster: interpreter `xchg` (-19 %), dynarec `lock or` (-40 %).
- Misaligned inside 16 bytes: about 19 ns instead of 2 to 4 ns in the dynarec, 20 to 34 ns in the
  interpreter. Accepted: misaligned locks are rare, and the old fast version is only right with LSE2.
- Reporting the features (0042) only changes the dynarec, ns per operation without / with:
  `lock inc` 4.6 / 1.9, `aesenc` 9.9 / 2.1, `aesdec` 15.4 / 2.1, `pclmulqdq` 7.5 / 0.9,
  `crc32` 17.2 / 1.0, `sha1rnds4` 4.9 / 3.8, `sha256rnds2` 5.9 / 4.2. `tests/perf`: no change
  (geometric mean 99 to 100 %), ordinary code does not use these instructions.
- box64ec then uses AES, PMULL, SHA1, SHA2, CRC32, ATOMICS, USCAT. FLAGM, FRINTTS, LRCPC, AFP and
  RNDR come from registry values (`CP 40xx`) that Wine does not write on iOS; they stay off (tried
  before without gain, `docs/IDEAS.md`).

### Test on the phone

Needs patches 0042, 0043 and 0034 in the build that is staged. Copy `atomics-x86_64.exe` and
`probe-aarch64.exe` from `tests/pe-atomics/build/` to the app's Documents first.

```sh
cd /Users/aarav/winios; U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
# 1. features, native view (a few seconds). Expected: LSE 1 ... LSE2 1
scripts/device-jit-test.sh $U $B -run-bottle=tools -import-from-documents=probe-aarch64.exe \
  -run-args=features -wine-timeout=30 -winedebug=err+all
# 2. all cases, dynarec. First line shows the features as x64 code sees them; expected 328 pass, 0 fail
scripts/device-jit-test.sh $U $B -run-bottle=tools -import-from-documents=atomics-x86_64.exe \
  -wine-timeout=900 -winedebug=err+all
# 3. the same in the interpreter, without debugger
scripts/device-jit-test.sh $U $B --no-debugger -run-bottle=tools \
  -import-from-documents=atomics-x86_64.exe -wine-timeout=900 -winedebug=err+all
```

One test at a time, as before: `-run-args=lock32` (or `lock64`, `lock16`, `initonce`, `forms`,
`mixed`). `-wine-env=ATOMICS_SET=old` runs the 91 old cases. `-wine-env=BOX64_LOG=1` makes box64ec
print "Dynarec for ARM64, with extension: ...".

### Still open

- Nothing of this has run on the phone. That the feature sysctls are readable there rests on the
  values recorded in `docs/IDEAS.md`.
- 0042 also changes other fields that were 0 on the phone: `KUSER_SHARED_DATA.SystemCall` becomes 1,
  so x64 syscall stubs use `int 2e` instead of `syscall`. box64ec handles both and the Mac has always
  had 1.
- The fields wineboot writes (`NtMajorVersion`, `NtBuildNumber`, `NtProductType`, `NtSystemRoot`, ...)
  are still 0 on iOS. Programs that read them straight from 0x7ffe0000 see Windows version 0.0.
- Values that cross 16 bytes: a plain x86 store at the same time as a `lock` operation can be lost,
  and a plain load can see half of an update. No ARM64 instruction can prevent that.
- If another thread unmaps the page in the middle of a crossing operation, its spin lock stays held.
- The dynarec's call to the slow path has no unwind information.
- `cmpxchg16b` at a misaligned address is unchanged (it raises #GP on x86).
