# Box64 interpreter speed (2026-12-22, Mac only)

The interpreter is what users get without a debugger (no StikDebug): Box64 with
`BOX64_DYNAREC=0`. This round made it faster on real game code with three source patches,
`patches/box64/0021`-`0023`. **Everything here was measured on the Mac host** (Apple M2 Pro,
host Wine, host-built box64ec); the phone was not available. Nothing has run on the device yet.

## Result

Crispy Doom x64, `-timedemo demo1` (Freedoom 2), headless, interpreter, 3 runs of each build
side by side (`build/box64-host-interp/doomfinal.sh`):

| | base | patched | patched / base |
|---|---:|---:|---:|
| CPU cycles of the game process (mean of 3) | 1171.2 G (spread 0.03 %) | 735.1 G (spread 1 %) | **63 %** (1.59x faster) |
| instructions retired | 5651 G | 3653 G | 65 % |
| user CPU time | 366.8 s | 233.8 s | 64 % |
| timedemo fps (wall clock, 6 games running at once) | 6.95 | 10.69 | **154 %** |
| gametics at the end of the demo | 2664 | 2664 | same in every run |

Base = patches 0001-0010, the build the phone runs today (`-O3 -g -DNDEBUG -mcpu=apple-a12`,
ThinLTO, i.e. `build/box64-ios-perf-lto-a12` with the host's KUSER address). Patched = the same
plus 0021-0023, same flags.

`tests/perf/perf-x86_64.exe`, interpreter, full suite, 3 rounds of each build alternating
(`build/box64-host-interp/perfcmp.sh 3 base2 final`), values are means of the 3 rounds:

| test | unit | base | patched | patched/base | each round | base spread |
|---|---|---:|---:|---:|---:|---:|
| crc32 | MB/s | 19.47 | 31.5 | 162 % | 161-163 % | 4.1 % |
| sha256 | MB/s | 2.133 | 3.133 | 147 % | 145-148 % | 4.7 % |
| int_divmod | it/s | 5.27 M | 7.13 M | 135 % | 134-138 % | 5.6 % |
| sort_qsort | sorts/s | 343.9 | 375.3 | 109 % | 107-111 % | 3.4 % |
| sort_inline | sorts/s | 605.5 | 946.3 | 156 % | 156-156 % | 3.3 % |
| fib_recursive | calls/s | 13.9 M | 17.5 M | 126 % | 126-127 % | 2.8 % |
| vm_switch | ops/s | 5.98 M | 8.83 M | 148 % | 147-148 % | 3.7 % |
| vm_indirect | ops/s | 7.16 M | 9.96 M | 139 % | 137-140 % | 2.5 % |
| vcall | calls/s | 10.5 M | 16.3 M | 156 % | 156-156 % | 2.3 % |
| nbody | steps/s | 149.8 k | 172.1 k | 115 % | 115-115 % | 5.3 % |
| mandelbrot | frames/s | 336 | 372.9 | 111 % | 110-111 % | 11.5 % |
| libm | calls/s | 5.29 M | 5.87 M | 111 % | 110-112 % | 6.9 % |
| simd_int | MB/s | 55.4 | 56.9 | 103 % | 103-103 % | 2.7 % |
| simd_ps | MB/s | 145.2 | 195.2 | 134 % | 134-134 % | 1.6 % |
| simd_pd | MB/s | 167.9 | 191 | 114 % | 114-114 % | 2.3 % |
| memcpy_1M | MB/s | 62.4 k | 47.0 k | 75 % (see below) | 74-77 % | 2.2 % |
| memset_1M | MB/s | 62.6 k | 59.6 k | 95 % | 92-99 % | 6.9 % |
| strlen_1M | MB/s | 3262 | 3238 | 99 % | 97-101 % | 1.3 % |
| xorcopy_1M | MB/s | 395.6 | 503.5 | 127 % | 127-128 % | 3.4 % |
| memcpy_small | calls/s | 4.12 M | 5.64 M | 137 % | 133-141 % | 9.2 % |
| memset_small | calls/s | 4.42 M | 5.80 M | 131 % | 130-132 % | 7.0 % |
| strlen_small | calls/s | 5.10 M | 6.44 M | 126 % | 125-127 % | 8.7 % |
| malloc_free | pairs/s | 2.27 M | 2.83 M | 125 % | 123-126 % | 1.8 % |
| heapalloc_free | pairs/s | 2.27 M | 2.92 M | 128 % | 128-129 % | 2.4 % |
| virtualalloc_free | pairs/s | 172.3 k | 200.8 k | 117 % | 101-167 % | 47 % |
| gettickcount | calls/s | 8.53 M | 9.68 M | 113 % | 113-114 % | 2.2 % |
| getcurrentthreadid | calls/s | 8.56 M | 9.69 M | 113 % | 113-113 % | 2.1 % |
| critsec | pairs/s | 3.98 M | 4.70 M | 118 % | 117-120 % | 2.4 % |
| qpc | calls/s | 6.11 M | 7.28 M | 119 % | 118-120 % | 1.8 % |
| ntqpc | calls/s | 2.58 M | 2.94 M | 114 % | 114-114 % | 1.4 % |
| setevent_wait | pairs/s | 43.2 k | 43.6 k | 101 % | 100-101 % | 14 % |
| createevent_close | pairs/s | 40.9 k | 40.7 k | 100 % | 99-100 % | 2.8 % |
| writefile_nul | calls/s | 704.8 k | 711.5 k | 101 % | 101-101 % | 9.1 % |
| readfile_tmp | calls/s | 877.8 k | 926.3 k | 106 % | 104-107 % | 7.9 % |
| snprintf_int | calls/s | 1.42 M | 1.82 M | 129 % | 126-130 % | 2.3 % |
| snprintf_float | calls/s | 1.14 M | 1.36 M | 120 % | 118-121 % | 1.2 % |
| mbtowc_utf8 | calls/s | 2.36 M | 2.69 M | 114 % | 113-115 % | 1.0 % |
| coldcode_first | fn/s | 6.01 M | 8.22 M | 137 % | 135-140 % | 3.0 % |
| coldcode_warm | fn/s | 6.05 M | 8.24 M | 136 % | 136-136 % | 2.4 % |
| geometric mean | | | | **120 %** | 120-121 % | |

CPU-bound tests gain 26 to 62 %; tests whose time is spent in Wine's native code (files,
events, the 1 MB CRT routines) do not move. `memcpy_1M` (a native ARM64EC `memcpy` of 1 MB,
about 15 us a call) was 74-77 % in all three full-suite rounds, but run alone
(`PERF_FILTER=_1M`, 3 rounds each, and `PERF_FILTER=memcpy_1M` for every stage) base and
patched are the same (47-51 GB/s against 47-49 GB/s): an effect of what ran before it in the
suite, not of the interpreter, which only executes the call.

0 checksum mismatches in every run: interpreter 3 + 3 full rounds, every intermediate build,
the dynarec (3 rounds each, geometric mean 99-101 % of base with run-to-run noise of the same
size), and the patched build combined with the other agents' patches 0011-0014 and 0031-0032.

## Measuring on a loaded Mac

Other agents kept the Mac at a load of 20 to 115 tonight, so wall-clock numbers moved by 10 to
30 % between runs. The game numbers therefore come from `/usr/bin/time -l` around the game
process (`cycles elapsed`, `instructions retired`, user time; my copy of the bench script,
`build/box64-host-interp/doom-bench.sh`, prints them): a timedemo is a fixed amount of work,
and the cycle count of the base build was 1153.8, 1150.2, 1171.0, 1171.2, 1171.4 G over five
runs in three batches (0.03 % within a batch, up to 2 % between batches with different
load). Compare only within a batch; each step below was measured against its predecessor in
the same batch, except where noted. The fps column is affected by load and is shown only next to a
build measured at the same time.

## What the interpreter spent its time on

`sample` on the host Wine game process, symbolised against the DLL's DWARF
(`build/box64-host-interp/tools/symb.py`):

* Before: `Run` 79 %, `GetECommonEA` 13 % (out of line), `Run0F` 3 %, `GetEd` 2 %, `cmp64` 1.4 %.
  Inside `Run`, the prefix loop (a chain of 11 compares before every opcode, then the prefix
  switch's jump table for each REX byte) and the per-instruction checks were the top lines.
  The disassembly showed why the decoders cost so much: `addr` lived on the stack (its address
  is passed to `GetEd`, `GetEb`, ...), so every byte fetched was a reload and a store. ARM64EC
  makes register pressure worse: x13, x14, x23, x24 and x28 are not available, which leaves 7
  callee-saved registers.
* After: `Run` 92 %, `Run0F` 7 %. A quarter of all samples now sit on the opcode switch's
  indirect branch, the rest is spread over the handlers and the remaining per-instruction work
  (suspend doorbell, page check, `old_ip` and `RIP` stores). Flag computation no longer shows.

## The patches (on top of 0001-0010 alone; they also apply with 0011-0014 and 0031-0032)

| patch | change | measured (Doom cycles, same batch) |
|---|---|---|
| 0021 | always_inline operand decoders (`GetEd_inl` ... in `x64run_private.h`, used by the `GETED`/`GETGD`/... macros); 16/32-bit addressing goes out of line through a temporary, so `addr` never escapes and stays in a register; INT3 passes a copy | -8.6 % (1153.8 -> 1054.4 G); tests/perf +3 % |
| 0022 | CMP/TEST opcodes of `Run` record deferred flags like SUB/AND (`cmpNd`, `testNd`); Jcc, SETcc, CMOVcc evaluate the condition with `x64_cond()` straight from the deferred operands (8/32/64-bit SUB and AND kinds), other kinds and parity materialise EFLAGS as before. REP CMPS/SCAS keep the eager compare | -1.0 % (814.5 -> 806.6 G) |
| 0023 | prefix decoding: a REX byte before the opcode is consumed without a branch; other prefix bytes are cases of the opcode switch that go to the unchanged prefix loop, which also does the segment, LOCK and 0x66 work that used to be tested before every opcode | -22.7 % (table + branch-free REX, 1054.4 -> 814.5 G, two batches: +-2 %), then -9.4 % (rare prefixes off the common path, 803.3 -> 727.6 G), then -2.4 % (prefixes as switch cases, 742.9 -> 724.9 G) |

The patch order is not the order of development (0022's numbers were measured on top of the
first prefix step). The commits are in `build/box64-interp-src` (branch `winios/interp`, WIP
history) and are rebuilt into the three patches by `build/box64-host-interp/tools/make-split.sh`,
which also checks that the series reproduces the tree exactly. Each prefix of the series builds.

## Tried and dropped

| change | result |
|---|---|
| Hot 0F opcodes (Jcc rel32, CMOVcc, SETcc, IMUL, MOVZX/MOVSX, NOP) handled inside `Run` instead of calling `Run0F` | +5.2 % cycles, +3 % instructions on Doom (bigger `Run`, worse register allocation of the main loop). Dropped |
| `x64_cond()` also for deferred ADD, OR, XOR, INC, DEC | 727.6 vs 727.0 G: nothing. Dropped (less code to trust) |
| `-fomit-frame-pointer` | `Run` already has no frame pointer; no difference in the code that matters. Dropped |
| PGO | not attempted: still blocked as described in IDEAS.md (no ARM64EC profile runtime, no CRT in box64ec) |

## Correctness checks

* tests/perf: 0 checksum mismatches, interpreter and dynarec, every build above.
* Crispy Doom demo1 ends at gametic 2664 in every run of every build (the demo desyncs if a
  single flag or branch is computed differently).
* `tests/pe-crash` x86-64 `seh` (vectored handler survives) and `null` (exit 84) behave the same
  as with the base build.
* `tests/box64-usd` (KUSER_SHARED_DATA redirect: helpers, interpreter decoders, dynarec, faults):
  49 checks, 0 failures at both addresses, against the patched tree
  (`build/box64-host-interp/usd-run.sh`, a copy writing to its own directory).
* Device build, compiled only: base + 0001-0010 + 0021-0023 applied with `patch` exactly as
  `scripts/build-box64-ios.sh` does, `-O3 -g -DNDEBUG -mcpu=apple-a12` + ThinLTO, device KUSER
  address 0x707ffe0000: `build/box64-ios-interp/arm64ec/box64ec.dll`, ARM64EC, section
  alignment 0x4000, imports ntdll.dll only, no x18 operands. **Not run.**

## Reproduce

```sh
B=build/box64-host-interp
# host builds of any patch set (my copy of the build script: BOX64_PATCHES, own output dirs)
BOX64_PATCHES=<dir with 0001-0010 + 0021-0023> WINIOS_USD_ADDRESS=0x7fffe0000 \
  BOX64_OUT=$B/pset3 BOX64_OPT="-O3 -g -DNDEBUG -mcpu=apple-a12" BOX64_LTO=1 $B/build-interp.sh arm64ec
$B/perfcmp.sh 3 base2 final        # full suite, interpreter, builds side by side, N rounds
$B/doomfinal.sh                    # Doom, 3 runs of base and final at once (dlls/base.dll, dlls/final.dll)
```

## On the phone

Build (device KUSER address, flags of the staged A12 build) and stage:

```sh
BOX64_OUT=build/box64-ios-perf-lto-a12-interp BOX64_OPT="-O3 -g -DNDEBUG -mcpu=apple-a12" BOX64_LTO=1 \
  scripts/build-box64-ios.sh arm64ec
BOX64EC=$PWD/build/box64-ios-perf-lto-a12-interp/arm64ec/box64ec.dll scripts/stage-all.sh --x64
```

`scripts/build-box64-ios.sh` applies every patch in `patches/box64/`, so this build also
contains the other agents' 0011-0014 and 0031-0032 (they apply and build together, and the
combination passed the interpreter suite on the Mac). For a build with this work alone, use
`build/box64-ios-interp/arm64ec/box64ec.dll` (0001-0010 + 0021-0023, built tonight).

Needs a phone test:

1. Crispy Doom timedemo, no debugger (interpreter): before 16.9 fps. Expect roughly 1.4 to
   1.6x if the phone behaves like the Mac.
2. `perf-x86_64.exe` without a debugger, 0 checksum mismatches, against `results.md`'s interp
   column.
3. `perf-x86_64.exe` with the debugger (dynarec): unchanged, 0 mismatches (the dynarec calls
   the interpreter for instructions it does not translate).
4. Notepad++ x64 without JIT: opens, types, the big-file test still colours correctly.
5. The crash tests (`null`, `seh`) without a debugger.
