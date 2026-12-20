# The growing JIT code cache

Date: 2026-12-20. Code: `App/Runtime/wi_jit.{h,c}` (pool), `App/Runtime/wi_jit_test.c` (device
self-tests), `App/Runtime/wi_wine.c` `setup_jit` (launch arguments), `scripts/lldb_wait_attach.py`
(Mac debugger server), `tests/jit-pool/` (Mac tests). Background: `docs/m2/jit-protocol.md`.

**Status: built and tested on the Mac only. Nothing in this document has run on the phone yet**,
except where a line says "measured" and cites an earlier device result. Section 7 has the device
commands that verify it.

## 1. Why

The launcher primed the whole Box64 code cache before Wine started: 8 MB for console runs, 32 MB for
GUI runs, 1.04 ms per 16 KB page over USB lldb (measured), so 2.1 to 2.4 s at every GUI launch. And
the cache was a hard ceiling: when the dynarec filled it, `jit_alloc` failed.

Now the launcher primes a small pool before Wine starts, reserves the address range for a large one,
and primes more while the program runs.

## 2. Design

| | |
|---|---|
| Address range | One PROT_NONE reservation for the r-x view, as large as the cache may ever get (default 256 MB), below 64 GB. If that much is not free there, half is tried, then a quarter, down to the initial size (logged). One reservation of the same size for the RW alias, asked for at `0x78_0000_0000` so that it does not use up the scarce range below 64 GB (the kernel places it if the hint, or aliasing there, does not work: tried with an ordinary page before anything is primed). `rw - rx` is one constant, as ntdll and box64ec require. |
| Prepared part | Always a prefix `[0, primed)` of the range. A grow makes the next pages r-x (never touched before), has the debugger prepare them with **one** request, and aliases them RW. |
| Allocator | One address-ordered first-fit free list over the whole range, kept outside the code memory, coalescing. Chunks are units of priming, not arenas: a block may span chunks, and a freed block is used again before the pool grows, because it lies below the unprepared tail. |
| Grow ahead | When the prepared room behind the last allocation drops below the low-water mark (and the freed blocks further down hold less than that too), the **primer thread** prepares the next chunk. |
| Grow on demand | An allocation that fits nowhere in prepared memory prepares what it needs itself (plus the low-water room, in whole chunks), or waits if a chunk is already being prepared, and then searches again. |
| Ceiling | When the range is used up, allocation fails with "code cache full" (logged once). Box64 then cancels the block and interprets that code. |
| Detach | `wi_jit_detach` waits for a chunk in flight, then tells the debugger to leave. Afterwards the pool serves what is prepared and refuses to grow, without trapping. `wi_jit_detach(true)` first prepares all of the range, so the launcher keeps a **fixed** pool for `-wine-jit=detach`. |
| Idle memory | Optional (`reclaim_idle`, `-wine-jit-reclaim`, off by default): whole pages of freed blocks get `MADV_FREE_REUSABLE` through the RW alias and `MADV_FREE_REUSE` before they are handed out again. Measured earlier: a primed pool stays executable after that (`M2-signed-code-results.md`). Not measured: a page the kernel really reclaimed. Box64 practically never frees chunks, so this matters little today. |

Defaults of the launcher: initial = `-wine-jit-mb` (still 32 MB by default, see section 8), maximum
256 MB, chunk 4 MB, low-water 3 MB. (For a while the launcher used 8 MB and 6 MB; measured worse on
2026-12-21 and set back, see `results.md`, "smaller grow steps".) Box64 asks for 128 KB first and then 2 MB at a time, so with
these values every second Box64 chunk makes the primer prepare 4 MB.

### Threads and the debugger

- **A debugger stop stops every thread.** Both back ends (Mac lldb, StikDebug's debugserver) suspend
  the whole process while they serve a `brk`. So priming ahead does not make priming free: it moves
  the pause to before the memory is needed, and off the thread that is translating. Expect a pause
  of about 0.07 s per MB with lldb in `byte` mode, whichever thread asks.
- **Who traps.** The primer thread ("wi_jit primer") for grows ahead; the allocating thread (a Wine
  thread inside ntdll's virtual memory lock, as for `make_executable_at` today) for grows on demand;
  the launcher thread for the initial pool. No lock of wi_jit is held during a trap except the trap
  lock, so other threads keep allocating from prepared memory until the stop, and after it.
- **One request at a time.** `g_trap_lock` serialises every `brk` (pool chunks and
  `wi_jit_make_executable_at`), and one thread at a time owns the growing of the pool. A second
  allocation that needs the chunk in flight waits for it instead of asking again.
- **The primer is not a Wine thread.** It blocks all asynchronous signals, so a process-directed
  signal never runs Wine's handlers on a thread without a TEB.
- **No trap without a debugger.** Before every request the pool checks CS_DEBUGGED and P_TRACED, and
  never traps after detach. If the debugger is gone, a grow fails with the usual message (logged the
  1st, 2nd, 4th... time), prepared memory keeps working, and the primer waits until a grow on demand
  succeeds again. A debugger that dies between the check and the `brk` still kills the app, as before.
- **Stock StikDebug.** The app issues the same `brk #0xf00d`, x16 = 1 per chunk as for the initial
  pool. `universal.js` takes the thread id from the stop reply and has no rule about which thread
  may ask (read from its source, not run). It pipelines its page writes, so chunks should be much
  cheaper there than over USB. Prime modes (section 4) do not exist there.
- **Signals passing through lldb** (`--pass-signals`). A Wine thread can take a passed signal in the
  same stop in which another thread sits on a JIT `brk`. The old `jit_serve` looked at the first
  stopped thread only, and if that was the signal's thread it printed `stopped: signal ...` and the
  script killed the app. With a primer thread that coincidence becomes more likely, so `jit_serve`
  now serves the thread that is on the `brk` and lets lldb deliver the signal on continue; a stop
  that would have ended the serving on its own (a crash) still does. Reproduced and fixed with the
  real lldb against a stub (section 6).

## 3. Interface

```c
wi_jit_options o = { .reserve = 256 << 20,      // address range = the most the cache can hold
                     .prime_chunk = 4 << 20,    // > 0: growing pool, this much per grow
                     .initial = 4 << 20,        // prepared by wi_jit_init_ex
                     .low_water = 3 << 20,      // > 0: primer thread keeps this much room ready
                     .rw_hint = WI_JIT_RW_HIGH, // RW alias above 64 GB
                     .reclaim_idle = false };
const char *err = wi_jit_init_ex(&o);
```

`wi_jit_init(n)` and `{ .reserve, .prime_chunk }` alone behave as before (fixed pool; chunks primed
by the allocating thread). New: `wi_jit_settle()`, `wi_jit_set_log()`, `wi_jit_status_line()`,
`wi_jit_set_prime_mode()`, and more fields in `wi_jit_status` (initial, chunk, low_water, peak_used,
grows, grows_blocking, grow_failures, grow_seconds, grow_max_seconds, alloc_waits,
alloc_wait_seconds, init_seconds, fixed_bytes, fixed_seconds, reusable, rx_base, rw_base).

Launch arguments (read in `wi_wine.c` from the process arguments, so `WiniOSApp.swift` and
`WineSession.swift` did not change):

| Argument | Meaning | Default |
|---|---|---|
| `-wine-jit-mb=<n>` | primed before Wine starts | 32 |
| `-wine-jit-max-mb=<n>` | the most the cache may grow to; `<= -wine-jit-mb` means fixed | 256 |
| `-wine-jit-chunk-mb=<n>` | primed per grow (fractions allowed) | 4 |
| `-wine-jit-low-mb=<n>` | prime ahead below this much room; 0 = no primer thread, grow only on demand | 3 |
| `-wine-jit-fixed` | the old behaviour: prime `-wine-jit-mb`, never grow, RW alias wherever the kernel puts it | off |
| `-wine-jit-rw-low` | do not ask for the RW alias above 64 GB | off |
| `-wine-jit-reclaim` | `MADV_FREE_REUSABLE` for freed blocks | off |
| `-wine-jit-prime=<mode>` | lldb server priming mode (section 4) | byte |

The same values exist in `wi_wine_options` (`jit_max`, `jit_chunk`, `jit_low_water`, `jit_fixed`)
for a later UI. `-wine-jit=detach` always gets a fixed pool.

Lines in `wine.log` (all start with `jit:`):

```
jit: init: 4096 KB prepared in 0.290 s (debugger 0.270 s), range 256 MB, chunk 4096 KB, prime ahead below 3072 KB, rx 0x1121b4000 rw 0x7800000000, lldb server, prime mode byte
jit: 4 MB code cache primed in 0.27 s (server ext 1); grows on demand to 256 MB (chunk 4.0 MB, primed ahead below 3.0 MB)
mode: jit attached (4 MB code cache for the Box64 dynarec, growing on demand to 256 MB; native code is primed on demand)
jit: grow #1 (ahead): +4096 KB in 0.301 s (debugger 0.281 s) -> 8 of 256 MB prepared, 2176 KB used; so far 0.30 s in grows, 0 blocking, 0 allocations waited
jit: grow #2 (blocking): ...            an allocation had to wait for this one
jit: grow failed (ahead, +4096 KB at 8 MB, failure 1): A debugger enabled JIT but is no longer attached. ...
jit: code cache full (256 MB at most, 262144 KB in use, request 2097152 B)          once
jit: final: code cache 12.0 of 256 MB prepared (initial 4.0, chunk 4.0, ahead below 3.0), used 6.1 MB (peak 6.1), 2 grows (0 blocking, 0 failed) in 0.60 s (longest 0.30 s), init 0.29 s, 0 allocations waited 0.00 s, reusable 0.0 MB; fixed-address code 3.2 MB in 0.21 s; debugger time 0.82 s
```

`jit: final:` is written by the launcher's `atexit` handler, so only when the program ends by itself
(not when the script kills the app after a timeout; the last `grow` line has the running totals).
"fixed-address code" is what `wi_jit_make_executable_at` primed for ntdll (unsigned images, thunks).
The times are wall-clock and include the time the process was stopped.

## 4. Faster priming over lldb

Measured on this Mac with the real lldb talking to a stub debugserver (`tests/jit-pool/lldb_serve_test.sh`):
**one `SBProcess.WriteMemory` is two packet round trips**, `qMemoryRegionInfo:<addr>` (lldb asks
whether the address is flash memory before every write) and then `M<addr>,1:69`. Over USB a round
trip is what costs time, so the measured 1.04 ms per page is about two round trips of 0.5 ms.
A stop itself costs about 12 more round trips (stop reply, thread stop info, 5 register reads,
2 register writes, memory at pc, continue) with the stub; the real debugserver may differ.

`jit_serve --prime=<mode>` (env `PRIME=<mode>` for `device-jit-test.sh`), or chosen by the app with
the new WiniOS-only command x16 = `0x57490003` (`-wine-jit-prime=<mode>`, `-spike=prime-modes`):

| Mode | Writes | Round trips per page (stub, counted) | Expected over USB | Risk |
|---|---|---|---|---|
| `byte` (default, unchanged) | 0x69 into byte 0 of every page, `WriteMemory` | 2 | 1.04 ms/page (measured) | none: StikDebug-identical |
| `byte-raw` | the same write as a raw `M` packet (`process plugin packet send`) | 1 | about 0.5 ms/page | low: same bytes on the wire, lldb's memory layer skipped |
| `pair` | one 2-byte zero write across every second page boundary (last byte of page 2k, first byte of page 2k+1), `WriteMemory` | 1 | about 0.5 ms/page | **unverified that a write spanning two pages primes both** |
| `pair-raw` | both | 0.5 | about 0.26 ms/page | as `pair` |
| `zero` | bulk zero writes | all bytes travel | 2.9 ms/page (measured, M2) | none, but slow |

Not possible from lldb's Python API: pipelining packets without waiting for each reply, as StikDebug
does with its own socket (lldb owns the connection; smuggling several packets into one
`packet send` would leave unread replies in the stream).

`pair` writes zeros, so the pool's and `make_executable_at`'s contents stay as before. If the
assumption is wrong, the first call into a page that was not really primed kills the app with
`EXC_BAD_ACCESS`; `-spike=prime-modes` is built to show exactly that (it logs before it calls page 0,
whose last byte only was written, and page 1, whose first byte only was written, then all pages).

Also fixed in `jit_serve`: the result was written to x0 **after** the pc was moved past the `brk`.
When the `brk` has no symbol (a stripped build), moving the pc invalidates lldb's frame object and
the x0 write is silently dropped (seen with the stub: ping answered 0). x0 is now written first.

## 5. What ntdll and Box64 need

Nothing has to change for growth: `jit_alloc` blocks inside the hook while a chunk is prepared, which
the hook contract allows, and returns `WINIOS_JIT_NO_MEMORY` only at the ceiling. Observations for
their owners:

- **Box64 at the ceiling** (`custommem.c` `AllocDynarecMap`, `dynarec_native.c:537/613`): a failed
  chunk cancels the block and that code is interpreted, and every later block tries to allocate
  again. There is no eviction. If a program reaches 256 MB, Box64 should either remember the failure
  for a while or purge cold blocks; today it would retry on each block (each retry is cheap in the
  pool: one list walk, no trap).
- **`h_alloc` after detach** (`wi_wine.c`): it returns `WINIOS_JIT_UNAVAILABLE` whenever the pool is
  detached, which makes box64ec switch to the interpreter for good, although a detached pool still
  serves everything that was primed. With `-wine-jit=detach` the primed pool is therefore never
  used. Not changed here (not a growth matter); the fix would be to return UNAVAILABLE only when the
  pool is not initialized.
- **Freeing**: `__wine_winios_jit_free` already returns blocks to the pool, and they are reused
  before it grows. Box64 does not call it in practice.

## 6. Tests on the Mac

`tests/jit-pool/run.sh` builds the real `wi_jit.c` with `-DWI_JIT_HOST_TEST`: only the `brk` and the
P_TRACED query are replaced, by a fake debugger in the test. mprotect to r-x, the `vm_remap` alias,
the allocator, the primer thread and the generated code that is written and called are real (macOS
runs code from r-x pages without priming). The fake debugger enforces what the phone punishes: a
prepare request for pages that are not r-x or were touched before (`mincore`), a trap without a
debugger or after detach, two traps at once; and every block handed out is checked to lie in
prepared pages.

| Run | Result |
|---|---|
| 16 tests, plain build | pass |
| same with `-fsanitize=address,undefined` | pass, no report |
| same with `-fsanitize=thread` | pass, no report |
| the 7 threaded tests 12 more times under TSan, 6 tests 12 times under ASan (156 runs) | 0 failures |
| 5 deliberate bugs put into `wi_jit.c` (hand out unprepared memory, no trap lock, detach not waiting for a grow, no coalescing, a page touched before prepare) | each is caught (a sixth, the primer ignoring detach, was not caught until the detach test was made to wait for the primer; it is now) |
| device self-tests themselves (`wi_jit_test.c`: jitapi-grow, jitapi, jitapi-lazy, prime-modes) run on the Mac with ASan+UBSan and a fake debugger (`run.sh selftest`) | all RESULT lines as expected |
| `tests/jit-pool/lldb_serve_test.sh`: the real Xcode lldb runs `jit_serve --pass-signals` against `fake_debugserver.py` (17 scripted stops: ping, every prime mode, mode switching, debugger-allocated prepare, unknown commands, a request arriving together with another thread's SIGUSR1, final SIGSTOP) | pass: every page of every region written, x0/pc right, signal passed on |
| the same stub against the previous `lldb_wait_attach.py` | reproduces the two defects of section 2 and 4 (app killed on the coinciding signal; x0 lost without a symbol) |
| `xcodebuild` Debug, generic iOS, own derived data (`build/DD-jitpool`) | BUILD SUCCEEDED |

The tests: fixed pool; chunks primed by the allocating thread; Box64's allocation pattern with the
primer staying ahead (no allocation waits); requests beyond what is prepared; 6 threads allocating,
running and freeing during growth; reuse of freed blocks and holes before growing; the ceiling;
detach (no growth, no trap); `detach(true)` while a chunk is in flight; debugger lost and back, a
failed prepare; MADV bookkeeping; `make_executable_at` from 2 threads during growth; address range
cut to what is free; 40 init/shutdown cycles; prime mode command; stock StikDebug.

Not testable on the Mac: that the phone accepts the grown pages (the same mprotect + prepare + alias
sequence passed on device as "jitapi-lazy" in M2, from the allocating thread); a real stop-the-world
pause; the RW alias at `0x78_0000_0000` on iOS; `pair` priming.

## 7. Device verification (main session)

```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/device-build.sh $U 46656N78RW
```

**Step 1: the self-test** (about 5 s after the attach; output is `build/selftest.txt`, printed).

```sh
scripts/device-jit-test.sh $U $B -spike=jitapi-grow
```

Expect, in this order (times estimated from 1.04 ms/page):

```
jit: init: 2048 KB prepared in 0.1x s ..., range 24 MB, chunk 2048 KB, prime ahead below 1024 KB, rx 0x1........, rw 0x78........, lldb server, prime mode byte
RESULT grow init: 2 MB of 24 MB prepared in 0.1x s; rx 0x1..., rw 0x78... (above 64 GB, as asked)
jit: grow #1 (ahead): +2048 KB in 0.1x s ...                       (5 of these; some may say "blocking")
RESULT grow: 10 MB in ~0.8 s across 5 grows (...), prepared 12 MB, ...; all 640 pages ran
RESULT grow threads: 0 failures (0 = ok), used 16384 KB, prepared 18 MB, 8 grows (...)
RESULT grow reuse: used 0 KB after freeing (0 = no leak); 10 MB allocated again, prepared 18 -> 18 MB (same = ...), all pages ran
jit: code cache full (24 MB at most, 24576 KB in use, request 1048576 B)
RESULT grow exhaust: 14 more 1 MB blocks (14 = ok), then: code cache full (24 MB at most, ...
RESULT grow exhaust: prepared 24 of 24 MB (equal = the maximum is reached), 11 grows, 0 failed
RESULT grow exhaust: after freeing one block a new one -> ok
jit: grow #1 (blocking): +1024 KB ...                               (second pool, 8 MB range)
lldb: detach requested / process state: detached
RESULT detach: existing code -> 77 (77 = runs after detach)
RESULT detach: rewritten via alias -> 78 (...)
RESULT detach: new block in prepared room after detach -> 79 (79 = ok)
RESULT detach: 2 MB block that needs the pool to grow -> 0x0, error: code cache exhausted (only 2 MB was prepared before detaching)
RESULT detach: 14 more 64 KB blocks fit, prepared 2 -> 2 MB (same = no growth after detach), 0 grow attempts failed (0 = none was tried)
RESULT detach: make_executable_at after detach -> 0x0, error: JIT was finalized ...
```

What to look at: `rw 0x78...` (if it says "below 64 GB: the hint was not usable", use
`-wine-jit-rw-low` semantics knowingly: the alias then takes range below 64 GB); a crash right after a
`grow` line would mean a grown page is not executable (the last line names the test). The full
`-spike=jitapi` runs the old 64 MB fixed-pool tests first and then the same growth tests.

**Step 2: priming modes** (about 8 s).

```sh
scripts/device-jit-test.sh $U $B -spike=prime-modes
```

Expect five lines `RESULT prime-modes <mode>: 8 MB (512 pages) prepared in X s = Y ms/page (...); 512 of 512 pages ran`
with Y about 1.04 (byte), 0.5 (pair, byte-raw), 0.26 (pair-raw), 2.9 (zero), and `lldb: prepare(...,
<mode>): 512 pages in ..., N writes` with N = 512, 256, 512, 256, 2. If `pair` does not prime both
pages, lldb prints `stopped: EXC_BAD_ACCESS` and the last selftest line is `prime-modes pair:
... calling page 0` or `page 1`: then never use `pair*`; `byte-raw` is independent of that.

**Step 3: an x64 GUI run with a small initial pool.**

```sh
scripts/device-jit-test.sh $U $B -wine-hello -wine-fresh -wine-gui -wine-exe=wingui-x86_64.exe \
  -wine-timeout=20 -wine-shot=2 "-wine-tap=173,189@3;83,310@7" -wine-rtap=273,189@4 -wine-key=1e@5 \
  -wine-shot=6 -wine-jit-mb=4
```

Expect in `build/wine.log`: the `jit: init: 4096 KB prepared in 0.2x s` line, `jit: 4 MB code cache
primed in 0.2x s (server ext 1); grows on demand to 256 MB ...`, `mode: jit attached (4 MB code
cache for the Box64 dynarec, growing on demand to 256 MB; ...)`, then `jit: grow #1 (ahead): +4096 KB`
when Box64 takes its first 2 MB chunk, the window as in M3 step 5a, and at exit `jit: final: code
cache ... used ... MB (peak ...)`. Wine should start about 2 s earlier than with 32 MB. The peak in
the final line is the number to size `-wine-jit-mb` with.

**Step 4: stress, several grows inside a Wine run.** Same command with

```
-wine-jit-mb=1 -wine-jit-chunk-mb=1 -wine-jit-low-mb=0.5        # primer thread, small steps
-wine-jit-mb=1 -wine-jit-chunk-mb=1 -wine-jit-low-mb=0          # no primer: every grow on a Wine thread
```

Expect several `jit: grow #n` lines (`blocking` for Box64's 2 MB chunks, which never fit 1 MB of
room; all `blocking` in the second run), no `grow failed`, and the program behaving as in step 3.
Optional ceiling check with the console program: `-wine-hello -wine-fresh -wine-exe=hello-x86_64.exe
-wine-jit-mb=1 -wine-jit-max-mb=2` should log `jit: code cache full (2 MB at most, ...` and still
print hello (Box64 interprets what it cannot translate; untested).

If anything misbehaves, `-wine-jit-fixed` gives the previous pool exactly, and
`-wine-jit-low-mb=0` removes the primer thread.

## 8. Open

1. Everything in section 7 is unrun. The risks, most likely first: `pair*` priming not valid; the
   RW alias above 64 GB (probed with an ordinary page, falls back by itself, but then uses range
   below 64 GB); a trap from the primer thread under stock StikDebug.
2. The default initial size is still 32 MB (`wi_wine_default_options`, `WineSession.jitReserveMB`,
   `-wine-jit-mb`), so existing runs prime exactly what they did and only gain the ability to grow.
   Once step 3 passes, lower it (4 MB primes in about 0.27 s) in `wi_wine.c:wi_wine_default_options`
   and `WineSession.swift` (App-Flow's file).
3. `docs/m3/device-test-plan.md` quotes the old `mode:` line in full; the new one has the same
   beginning (`mode: jit attached (8 MB code cache for the Box64 dynarec`) and then `, growing on
   demand to 256 MB;`.
4. A grow is a pause of the whole app (section 2). Under lldb `byte` that is 0.28 s per 4 MB chunk;
   smaller chunks give shorter, more frequent pauses. The cure is faster priming (section 4, or
   StikDebug on the device), not threading.
5. 256 MB of range below 64 GB comes out of the about 1.5 GB that native code shares. If a program
   needs that room for unsigned native DLLs, lower `-wine-jit-max-mb`.
6. StikDebug: per-chunk cost and behaviour unmeasured, as for everything else with StikDebug.
