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

## Dispatch (2026-12-22)

Second round on the interpreter, after 0021-0023: the per-instruction checks and the opcode
dispatch, the two things the profile above left. Two patches, `patches/box64/0024` and `0025`,
on top of 0001-0010 + 0021-0023. **Mac host only again** (same M2 Pro, host Wine, host-built
box64ec, same flags `-O3 -g -DNDEBUG -mcpu=apple-a12` + ThinLTO); nothing has run on the phone.
Method as above: Crispy Doom `-timedemo demo1`, CPU cycles of the game process from
`/usr/bin/time -l`, 3 runs of every build started together (a batch), builds compared only
within a batch. The Mac was at a load of 35 to 110 the whole time (base cycles moved between
735 and 764 G from batch to batch, the spread inside a batch was 0.01 to 2 %).

### Result

Batch I, the final patches (`build/box64-host-dispatch/doompar.sh I b0 v1x fin2`):

| | base (0001-0010 + 0021-0023) | + 0024 | + 0024 + 0025 |
|---|---:|---:|---:|
| CPU cycles of the game process (mean of 3) | 752.1 G (spread 0.8 %) | 661.6 G (0.4 %) | 581.8 G (2.2 %) |
| relative to base | 100 % | 88.0 % | **77.4 %** (1.29x faster) |
| instructions retired | 3652 G | 3315 G | 3607 G |
| user CPU time | 242.2 s | 214.5 s | 189.9 s |
| timedemo fps (wall clock, 9 games at once, load 25-85) | 10.05 | 11.23 | 12.56 (+25 %) |
| gametics at the end of the demo | 2664 | 2664 | 2664 (every run) |

The earlier batches agree: 0024 alone -11.2 to -12.5 % (A, F, G, I), the final 0025 on top of
it -11.7 % (H) and -12.1 % (I). Together with 0021-0023 the interpreter now needs about half the
cycles of the build the phone runs (1171 G -> about 590 G on Doom, from the two rounds'
batches, which were not measured side by side).

`tests/perf/perf-x86_64.exe`, interpreter, full suite, 3 rounds, builds side by side
(`perfcmp.sh 3 b0 v1x fin2`, at a load of 70-85), means of the 3 rounds; 0 checksum mismatches
in every run:

| test | base | + 0024 | + 0024 + 0025 | 0025 alone (final / + 0024) |
|---|---:|---:|---:|---:|
| crc32 MB/s | 31.7 | 114 % | 125 % | 110 % |
| sha256 MB/s | 3.1 | 119 % | 119 % | 100 % |
| int_divmod it/s | 7.11 M | 111 % | 149 % | 135 % |
| sort_qsort sorts/s | 370 | 104 % | 101 % | 97 % |
| sort_inline sorts/s | 934 | 113 % | 113 % | 100 % |
| fib_recursive calls/s | 17.4 M | 111 % | 136 % | 123 % |
| vm_switch ops/s | 8.63 M | 112 % | 114 % | 102 % |
| vm_indirect ops/s | 10 M | 112 % | 117 % | 105 % |
| vcall calls/s | 16 M | 114 % | 116 % | 102 % |
| nbody steps/s | 170.7 k | 106 % | 99 % | 93 % |
| mandelbrot frames/s | 384 | 103 % | 93 % | 91 % |
| libm calls/s | 5.88 M | 103 % | 101 % | 98 % |
| simd_int MB/s | 56.1 | 110 % | 98 % | 89 % |
| simd_ps MB/s | 191 | 106 % | 100 % | 94 % |
| simd_pd MB/s | 188 | 105 % | 104 % | 99 % |
| memcpy_1M MB/s | 46.75 k | 87 % | 90 % | 103 % |
| memset_1M MB/s | 45.67 k | 99 % | 94 % | 96 % |
| strlen_1M MB/s | 3.2e+03 | 101 % | 99 % | 98 % |
| xorcopy_1M MB/s | 498 | 109 % | 100 % | 92 % |
| memcpy_small calls/s | 5.67 M | 103 % | 107 % | 103 % |
| memset_small calls/s | 5.89 M | 109 % | 107 % | 99 % |
| strlen_small calls/s | 6.54 M | 106 % | 109 % | 102 % |
| malloc_free pairs/s | 2.8 M | 107 % | 106 % | 99 % |
| heapalloc_free pairs/s | 2.88 M | 107 % | 106 % | 99 % |
| virtualalloc_free pairs/s | 168.4 k | 115 % | 115 % | 100 % |
| gettickcount calls/s | 9.5 M | 104 % | 110 % | 106 % |
| getcurrentthreadid calls/s | 9.5 M | 103 % | 110 % | 107 % |
| critsec pairs/s | 4.6 M | 105 % | 105 % | 101 % |
| qpc calls/s | 7.18 M | 100 % | 108 % | 108 % |
| ntqpc calls/s | 2.89 M | 103 % | 106 % | 103 % |
| setevent_wait pairs/s | 29.41 k | 100 % | 100 % | 99 % |
| createevent_close pairs/s | 29.63 k | 98 % | 98 % | 100 % |
| writefile_nul calls/s | 585.3 k | 100 % | 100 % | 100 % |
| readfile_tmp calls/s | 837.9 k | 100 % | 101 % | 101 % |
| snprintf_int calls/s | 1.79 M | 110 % | 110 % | 100 % |
| snprintf_float calls/s | 1.33 M | 106 % | 105 % | 100 % |
| mbtowc_utf8 calls/s | 2.62 M | 103 % | 103 % | 100 % |
| coldcode_first fn/s | 7.97 M | 121 % | 118 % | 97 % |
| coldcode_warm fn/s | 8.15 M | 122 % | 120 % | 99 % |
| geometric mean (39 tests) | | **106 %** | **107 %** | 101 % |

The full per-test tables are `build/box64-host-dispatch/results/cmp-*.md`
(`tools/cmp.py results/b0 results/fin2`). Dynarec (`perfcmp-dyn.sh 3 b0 fin2`): geometric mean
100 %, every test within run-to-run noise, 0 mismatches.

**Trade-off of 0025.** Threaded dispatch wins on integer code (Doom -12 % cycles on top of 0024,
int_divmod +35 %, fib +23 %, crc32 +10 %) and loses on some SSE/x87 code (mandelbrot -9 %,
simd_int -11 %, nbody -7 %, xorcopy -8 % against 0024 alone; still within -7 %..+4 % of the
base); the suite's geometric mean moves by +1 %. The reason is register pressure (below): every SSE instruction is a call
to `Run0F`/`Run66`/`RunF20F`, and in the threaded `Run` the values every opcode expects in
registers have to be put back after each call. It is switched by a CMake option
(`-DBOX64EC_THREADED_DISPATCH=OFF` builds `Run` with the switch, i.e. 0024 alone); the phone
should decide (see "On the phone").

### The patches

| patch | change | Doom cycles (same batch) |
|---|---|---|
| 0024 | One rarely taken check per instruction. `chk_page` holds the page number the fast path is valid for; the slow path (doorbell, CheckExec on a page change, TF, `old_ip`) runs on a page change, for every instruction while TF is set, after an is32bits/TF change (`RUN_RESYNC`, `RUN_SET_TF`), and after a taken branch when the suspend doorbell rings (STEP/STEP2, the 0F opcodes and the LOCK/0x66 paths poll it, so a suspension is still seen in a one-page loop). `emu->old_ip` is written on the slow path only (first instruction of the page, all STEP3 needs; RIP of the current instruction is R_RIP, written after every instruction as before; the unimplemented-opcode message copies it). REX test with `rexhi` (0xF0, or 0 in 32-bit mode). Fast path per instruction: 25 instructions before the opcode's jump instead of 32, one branch instead of four | -12.5 % (A: 734.7 -> 643.1 G), -11.2 % (F), -11.7 % (G: 751.5 -> 663.3 G) |
| 0025 | Threaded dispatch. Every opcode of `Run`'s switch also has a label (`RL`, `RLB`, `GOCONDF_LABEL` in modrm.h); the next instruction goes through `run_tab[opcode]`, or `run_tab[256]` (`x64run_slow`) when the page check fails. The fast path is one block ending in the indirect jump, which LLVM copies to the end of every opcode (418 indirect branches in `Run` instead of 2). LLVM only duplicates it with `-mllvm -tail-dup-pred-size=1000 -tail-dup-succ-size=1000 -tail-dup-indirect-size=100`; `wine/box64ec/CMakeLists.txt` sets them for `src/emu/x64run.c` alone and compiles that file without LTO so that they apply to its code generation only. Without LTO `Run` no longer inlines `getAlternate()` (every branch target): `getAlternateInline()` in alternate.h skips the call when there are no alternates. The local `is32bits` is folded into `rexhi` (`is32bits` is `rexhi==0`): one value less that every copy of the jump has to keep in a register (-3.3 % cycles, -6 % instructions, tests/perf +1 % with crc32 +8 %, int_divmod +10 %; for the switch build alone it is neutral, +0.8 %, H) | without the fold: -10.6 % (C: 669.6 -> 598.8 G), -10.5 % (E), -10.6 % (F), -9.2 % (G: 663.3 -> 602.1 G); final: -11.7 % (H: 670.1 -> 591.9 G), -12.1 % (I: 661.6 -> 581.8 G) |

The commits are in `build/box64-dispatch-src` (git worktree of `build/box64-interp-src`,
branch `winios/dispatch`, WIP history); `build/box64-host-dispatch/tools/make-patches.sh`
rebuilds 0024-0025 from it and checks that the series reproduces the branch.

### Tried and dropped

| change | result (Doom cycles, same batch) |
|---|---|
| table of label addresses without the duplication (one shared indirect jump, as the switch) | +6.5 % against 0024 (B: 713.7 vs 670.2 G) |
| the tail-duplication options given to the linker (`-Wl,-mllvm,...`, `Run` stays in LTO) plus `-enable-tail-merge=false` | 596.4 G, the same as the per-file build (598.8 G, C), but the options then apply to every function: box64ec.dll +4.3 MB. The per-file build without LTO is kept |
| options at the linker without `-enable-tail-merge=false`, `-tail-dup-indirect-size=40` | no duplication (5 indirect branches) |
| `rex` written as a fresh value each instruction (so its padding bits need not be kept) | +1.5 % (D: 607.3 vs 598.3 G) |
| REX test from `is32bits` instead of `rexhi` in the threaded build | tests/perf geometric mean 99 % against 106 % (more SSE loss); dropped without a Doom run |
| (bug in the first versions, the builds of batches A-E) every `tf = ACCESS_FLAG(F_TF)` forced the slow path, including the one after every 0x66 opcode | SSE tests -15 % with 0025, -3 % with 0024, Doom about the same; fixed for batches F and G and the patches: only a TF change does it (`RUN_SET_TF`) |

### Why 0025 executes more instructions

The threaded build retires 9 % more instructions than 0024 alone (3593 G vs 3306 G, H; 16 %
before `is32bits` was folded into `rexhi`) in 12 % fewer cycles. The indirect branch is better predicted per opcode, but each copy of the
dispatch block also has to put every value an opcode may expect in a register into that
register: with 257 successors that is the union of what every opcode needs (emu, addr,
the rex fields, opcode, is32bits, chk_page, rexhi ...), on an ABI with seven usable
callee-saved registers. In the disassembly `emu` itself ends up on the stack
(`ldr x8, [sp, #0xa0]` before the R_RIP store), and each dispatch copy has 4-8 `mov`/`ldr`
fix-ups before the `br`. After a call (all the SSE/x87 opcodes) there are more. Shrinking that
set is the next step (ideas below), and it is what decides whether 0025 also wins on float
code.

### Correctness checks

* tests/perf interpreter: 0 checksum mismatches, every build above (more than 30 full runs).
* tests/perf dynarec: 0 mismatches, base and final 3 rounds each, and the final build with the
  other agents' patches (0001-0014, 0021-0025, 0031-0032; `build/box64-host-dispatch/all`).
* Crispy Doom demo1 ends at gametic 2664 in all 81 runs (9 batches, every build).
* `tests/pe-crash` x86-64, interpreter: `seh` (vectored handler sees the access violation at the
  same instruction offset, process survives) and `null` (exit 84) as with the base build.
* `tests/box64-usd` not rerun: 0024-0025 do not touch the operand decoders it tests.
* Device build, compiled only: `build/box64-ios-dispatch/arm64ec/box64ec.dll` = base +
  0001-0010 + 0021-0025 applied with `patch` as `scripts/build-box64-ios.sh` does, device
  KUSER address 0x707ffe0000, `-O3 -g -DNDEBUG -mcpu=apple-a12` + ThinLTO: ARM64EC, section
  alignment 0x4000, imports ntdll.dll only, no x18 operands, 418 indirect branches in `Run`.
  The same with `-DBOX64EC_THREADED_DISPATCH=OFF` (the opcode switch, i.e. 0024 plus the parts
  of 0025 that do not matter there):
  `build/box64-ios-dispatch/nothreaded/box64ec.dll`. **Not run.**
* All patches 0001-0014, 0021-0025, 0031-0032 apply in order and build (`patch` reports a
  fuzzy hunk of 0032 in `x64run_private.h`, as before this work).

### On the phone

`scripts/build-box64-ios.sh` applies everything in `patches/box64/`, so the next staged build
has 0024 and 0025 (threaded dispatch on). Please measure without a debugger:

1. Crispy Doom timedemo with `build/box64-ios-dispatch/arm64ec/box64ec.dll` (threaded) and
   `build/box64-ios-dispatch/nothreaded/box64ec.dll` (0024 alone), against today's 16.9 fps and
   the 0021-0023 build. Expect about -23 % and -12 % cycles against the 0021-0023 build if the
   A-series cores behave like the M2.
2. `perf-x86_64.exe` with both DLLs: 0 mismatches; look at nbody, mandelbrot, simd_* and
   xorcopy (where threaded dispatch loses on the Mac) against crc32, int_divmod, fib.
   If the phone shows the same trade-off, choose by the apps that matter: for SSE-heavy
   programs build with `-DBOX64EC_THREADED_DISPATCH=OFF` (or drop 0025).
3. `perf-x86_64.exe` with the debugger (dynarec): unchanged, 0 mismatches.
4. Suspension under the interpreter: anything that suspends threads (a debugger attach, a
   game with a watchdog thread, Notepad++'s big-file test): the doorbell is now polled on taken
   branches, the 0F opcodes and page changes instead of every instruction.
5. Notepad++ x64 without JIT, and the crash tests (`null`, `seh`) without a debugger.

### Reproduce

```sh
H=build/box64-host-dispatch
$H/build-work.sh <name>          # host build of the worktree build/box64-dispatch-src -> $H/<name>
BOX64_PATCHES=<dir with 0001-0010 + 0021-0025> BOX64_OUT=build/box64-ios-dispatch \
  BOX64_OPT="-O3 -g -DNDEBUG -mcpu=apple-a12" BOX64_LTO=1 $H/build-interp.sh arm64ec   # device build
$H/doompar.sh <batch> b0 v1x fin # Doom, 3 runs of each DLL in $H/dlls at once
python3 $H/tools/doomsum.py <batch>
$H/perfcmp.sh 3 b0 v1x fin       # tests/perf interpreter; perfcmp-dyn.sh: dynarec
python3 $H/tools/cmp.py $H/results/b0 $H/results/fin
```

### Next: a decoded-instruction cache (design, not started)

What is left per guest instruction is decoding (the REX/opcode bytes, ModRM, SIB,
displacement, immediates: `GetEd_inl` and friends), the dispatch, and the R_RIP store. A
threaded interpreter over pre-decoded instructions removes the first and makes the second
cheaper, without executable memory:

* **Unit**: a decoded block per guest address that becomes hot (counted on taken branches
  in STEP/STEP2, e.g. 16 hits), up to the first unconditional branch, a page end or 64
  instructions. Stored in a hash table keyed by guest address (khash, as the dynarec's
  `getDB` but no code).
* **Record** (16-32 bytes): handler (label address in `Run`, from the same `run_tab`
  labels, but entry points that take decoded operands), instruction length, and the
  decoded operands: register numbers, or an EA recipe (base, index, scale, disp32, segment
  offset, RIP-relative already resolved to an absolute address), immediate. Prefix bits
  (`rex`, 66/F2/F3) are decided at decode time, so the prefix path disappears.
* **Execution**: `goto *rec->handler`, handler does its work with `rec->...` operands,
  `rec++`, R_RIP = `rec->ip` only where a fault is possible (memory operands) or at the
  block exit. Page/doorbell/TF checks once per block entry. Unknown or rare opcodes get a
  generic record that runs the existing switch on `rec->ip` for one instruction.
* **Coverage first**: the 40 opcodes that make most of Doom and tests/perf (MOV forms,
  ALU r/m, CMP/TEST + Jcc fused as one record, LEA, PUSH/POP, CALL/RET, MOVZX/MOVSX, IMUL,
  SHL/SHR/SAR, INC/DEC, the scalar SSE moves and arithmetic) — the rest stays on the generic
  record.
* **Invalidation**: guest code can change. Use what the dynarec already has: blocks register
  their pages with `protectDB`/the hot-page logic (on iOS without JIT, `mprotect` of guest
  data pages works), and a write fault to such a page drops its decoded blocks
  (`handle_smc_write` path). Cheaper alternative for a first version: hash of the guest bytes
  checked on block entry, as `always_test` dynarec blocks do.
* **Expected**: removes 15-30 instructions of fetch/decode per guest instruction (the decode
  is now a large part of the 600 G); threaded interpreters over pre-decoded code typically
  run 1.5-2x faster than decode-each-time ones. Also gives a natural place for
  superinstructions (CMP+Jcc, MOV+ALU) and for register caching of `emu`.
* **Cost**: a second set of handlers for the covered opcodes (or the existing handlers
  rewritten to take a decoded operand struct, shared by both paths), block lifetime and
  memory bounds, and the SMC story: 2-4 days of work, not a night.

### Other ideas

* Fewer values live across the dispatch (the cost behind 0025's SSE loss and its extra
  instructions): `rex` as one 64-bit word, `tf`/`oldpage_exec`/`step` read from `emu` instead of
  locals (folding `is32bits` into `rexhi` already gave -3.3 %). Then check that `emu` stays in a register in
  the disassembly (`ldr x?, [sp, #...]` before `str ..., [x?, #0x88]` is the symptom).
* Call `Run0F`/`Run66`/`RunF20F` for the hot SSE opcodes with a cheaper convention, or handle
  the 10 hottest SSE scalar opcodes in `Run` once the register pressure is lower (the earlier
  attempt at inlining 0F opcodes lost because `Run` grew).
* Superinstructions in the switch: CMP/TEST followed by Jcc (the commonest pair) as one case
  that decodes both, saving one dispatch.
