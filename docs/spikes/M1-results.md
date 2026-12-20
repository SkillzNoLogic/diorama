# M1 — Feasibility spike results (2026-12-20)

Device: iPhone 18 Pro, iOS 27.0.1, free Personal Team signing, debugger = lldb over USB.
Code: `App/Runtime/spikes.c`, run with `scripts/device-jit-test.sh <udid> <bundle> -spike=<name>` or `--no-debugger -env`.

## 1. Fast JIT: **solved** ✅

| Spike | What | Result |
|---|---|---|
| `mirror` | debugger allocs r-x → app `vm_remap` RW alias → app writes → call | ❌ `EXC_BAD_ACCESS code=50` (code-signing fault), reproduced twice |
| `mirror-prime` | same, but the debugger first writes once into the page | ✅ app-written code ran |
| `mirror-partial` | debugger primes page 0 of 4 only | page 0 ✅, page 1 ❌ → **priming is per page** |
| `mirror-scale` | 8 MB r-x, **one bulk debugger write** primes all, then app writes/runs every page | ✅ 512/512 pages; one-time prime 1.8 s over USB |
| ″ | 100,000 × (app rewrites code → icache flush → call) | ✅ 0.016 s total, **0.16 µs each**, never stale |
| `entry`, `entry-prime` | `mach_make_memory_entry_64` RW on r-x region | ❌ `KERN_PROTECTION_FAILURE` |
| `protect` | app `vm_protect` debugger region RW → write → back to r-x | ❌ can't return to r-x (`kr=2`), faults |

**Recipe:** at startup the debugger allocates one big r-x code region and writes once over
all of it (priming every page). The app then maps an RW alias with `vm_remap` and from
then on writes its own code at full native speed; execution happens at the r-x address
(W^X dual mapping, the standard JIT layout). The debugger is only needed at startup (and
to grow the region).

Cost: priming speed is debugger write speed: ~5 MB/s via lldb-over-USB here. A 64–128 MB
code cache would take 13–26 s over USB; an on-device debugger (StikDebug) should be much faster.
To measure. Could also prime lazily in chunks as the cache grows.

## 2. Environment

| Check | Result | Consequence |
|---|---|---|
| Page size | 16 KB; `mprotect` on a 4 KB sub-range → `EINVAL` | Windows' 4 KB page protections must be emulated (track in software, apply at 16 KB). Box64-style; rules out FEX's 4 KB assumption without work. |
| Address-space reservations | 1/4/16/**64 GB ok**, 256 GB fails (free team, no extended-VA entitlement) | Plenty for 64-bit Windows apps + code cache. |
| Below 4 GB | Every fixed mapping below 4 GB fails (`ENOMEM`); `__PAGEZERO` owns it | **32-bit x86 Windows apps can't run natively-mapped.** Out for v1; later only via a translator that offsets guest addresses. |
| wineserver plumbing | thread + `socketpair` + `SCM_RIGHTS` fd passing ✅ | In-process wineserver is viable. |
| Processes | `posix_spawn` → `EPERM` | Confirmed: one process; Windows child processes must be emulated in-process. |
| `dlopen` | ✅ (system lib) | Signed dylibs in the bundle will load. |
| Usable memory | `os_proc_available_memory` 6138 MB at start; touched **6144 MB** before being killed | ~6 GB budget with `increased-memory-limit` (free team). Generous. |

## 3. Code at addresses the app chooses: **works** ✅

| Spike | Order | Result |
|---|---|---|
| `appmap-rx` | app `mmap` RW at 0x140000000 (got it) → app `mprotect` **r-x** → debugger writes → call | ✅ 42 |
| ″ then | app `vm_remap` RW alias of that page → app writes new code → call | ✅ 12 |
| `appmap-rw` | app writes code while RW → debugger rewrites → app `mprotect` r-x → call | ❌ `EXC_BAD_ACCESS code=2` |

**Order matters:** the page must already be r-x when the debugger writes it. So Wine can
load `.exe`/`.dll` images at their preferred bases (no forced relocation): map the
image range, make code sections r-x, have the debugger prime them (one bulk write per
section), then fill or patch them through an RW alias at full speed.

## 4. Still open
- Priming speed with StikDebug on-device vs lldb over USB.
- lldb on the Mac crashes intermittently in batch mode (retry loop in place). Harmless for
  tests; matters only if Mac-tethered JIT were the user-facing path (it isn't).

## Verdict
Nothing found blocks **64-bit Windows apps** on iOS 27 / iPhone 18 Pro. The design
changes: JIT = debugger-primed region + RW alias; 32-bit apps postponed; 4 KB page
emulation required; single process.
