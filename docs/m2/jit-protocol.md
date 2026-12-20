# M2: JIT protocol and the `wi_jit` memory runtime

Date: 2026-12-20. Device: iPhone 18 Pro (iPhone19,2), iOS 27.0.1, free Personal Team signing.
Code: `App/Runtime/wi_jit.{h,c}` (API), `App/Runtime/wi_jit_test.c` (device tests),
`scripts/lldb_wait_attach.py` (Mac-side debugger server).

## 1. How StikDebug does JIT on TXM devices (iOS 26/27)

**Sources** (read from the repos with `gh api` on 2026-12-20):
- StikDebug, now at `github.com/StikDebug/StikDebug` (the old `StephenDev0/StikDebug` URL
  redirects there; last push 2026-12-16):
  - `StikDebug/Scripts/universal.js`: the script StikDebug runs for most JIT apps
    (header: "last updated 2026-29-03"; latest commit f9c1f46f, 2026-05-20).
  - `StikDebug/JSSupport/JSDebugSupport.swift`: native `prepare_memory_region`.
  - `StikDebug/Services/JITExecution.swift`: scripts run only when `hasTXM`.
  - `StikDebug/Support/ProcessInfo+TXM.swift`: on iOS 27 every device except iPad8,11/12 counts as TXM.
  - `StikDebug/Support/AutoScriptAssignments.swift`, `SUPPORTED_APPS.md`: which apps use which script.
  - `StikDebug/Scripts/legacy.js`, `Geode.js`, `maciOS.js`: older `brk #0x69` protocols.
- StikJIT, `github.com/StikDebug/StikJIT` (`INTEGRATION.md`, MPL-2.0): the official app-side
  integration guide (protocol, call order, URL scheme, built-in JIT).
- Apps using the universal protocol (GitHub code search for `JIT26PrepareRegion`):
  Husk, Henge, Utsuro (Leviidev), RPCS3/ARMSX2 helpers, Andarium, and others. MeloNX, Amethyst,
  XeniOS, RPCS3, Manic EMU and more are auto-assigned `universal.js` by StikDebug.
  UTM, DolphiniOS, Flycast and ARMSX2 still use `legacy.js`.

**Confidence:** high for the protocol. It comes straight from the current script source and
the maintainers' integration guide. **Not yet run end-to-end with StikDebug on our device**;
see §6. Our lldb server copies StikDebug's semantics exactly (same commands, same 1 byte
per page write), and the app side passed every test against it.

### 1.1 The universal protocol

The app runs `brk #0xf00d`. The command number goes in **x16**, arguments in x0/x1, and the
result comes back in x0. The script advances pc past the brk before handling it.

| x16 | Name (StikJIT docs) | Args | Debugger does |
|---|---|---|---|
| 0 | `JIT26Detach` | none | sends `D`: debugger detaches, script ends |
| 1 | `JIT26PrepareRegion(addr, len)` | x0 = addr or 0, x1 = len | if addr = 0, allocates r-x with `_M<len>,rx`; then `prepare_memory_region(addr, len)`; sets x0 = addr |
| 2 | `BreakSendJITScript(text, len)` | x0 = char*, x1 = len | reads the text and `eval`s it inside the script, so the app can add handlers (`commands[3] = fn`) |
| other | none | none | logs "Unknown command" and continues (x0 unchanged, pc already advanced) |

- **"Prepare" = write one byte per 16 KB page.** `prepare_memory_region` sends a pipelined
  burst of GDB `$M<addr>,1:69#cs` packets (128 per batch), one for each page start. That
  writes 0x69 over byte 0 of every page. This is the same "priming" we found in M1: any
  debugger write makes the whole page runnable.
- **The debugger only prepares; the app builds its own W^X.** In the guide's words: "If the
  JIT engine creates the mapping itself, pass its address and size… The engine is still
  responsible for creating any writable alias it needs." The universal protocol has no
  memory-copy command.
- **Call order (guide):** wait for `CS_DEBUGGED`, prepare every initial region, create the
  aliases, then call `JIT26Detach`. "A region introduced later cannot be prepared by a script
  that has already detached." "A `brk` without the script attached will crash the process."
- Other brk immediates: universal.js maps `brk #0x68` to "new script" and answers
  `brk #0x69` with 0xE0000069 (an error). For any **other** immediate it continues
  without advancing pc, so the app loops forever on the brk. **Apps must only use `brk #0xf00d`.**
- Non-brk stops (signals) are forwarded with `vCont;S<sig>`. While the script is attached,
  every signal the app takes makes a round trip through debugserver and JavaScript.
- Address encoding limit: `prepare_memory_region` writes addresses with 9 hex digits
  (`fillAddress`), and the JS helpers parse 5 bytes. **Prepared ranges must be below
  0x10_0000_0000 (64 GB).** On our device mmap returns ~0x1_0000_0000 to 0x2_0000_0000, so this is fine.
- Older protocol (`legacy.js`): `brk #0x69`, x0 = app-allocated address, x1 = len. Prepares
  N regions and then detaches. Geode adds 0x70 (patch) and 0x71 (detach). Deprecated.

### 1.2 How an app asks StikDebug for JIT

- User flow: open StikDebug and pick the app. StikDebug runs the script assigned to the
  bundle ID, or a built-in one picked by app name.
- URL (StikJIT guide): `stikdebug://enable-jit?bundle-id=<id>&pid=<getpid()>&script-name=universal.js`.
  A custom script can go in `script-data=<base64>` instead. StikDebug asks the user to confirm.
  Add `stikdebug` to `LSApplicationQueriesSchemes` to use `canOpenURL`.
  Implemented as `JITMonitor.stikDebugURL` / `requestJITFromStikDebug()` in `App/Runtime/Runtime.swift`:
  the JIT screen's "Enable JIT via StikDebug" button and the `-stikdebug` launch argument
  (`scripts/device-jit-test.sh ... --stikdebug`). The app opens the link itself, so the pid is
  right, and holds a background task so that it keeps running while StikDebug is in front
  (a frozen app was not attached to in the first try from the Mac). `open` needs no
  `LSApplicationQueriesSchemes` entry. Device runs: `docs/m3/device-test-plan.md`.
- **Built-in JIT (StikJIT.xcframework):** the app does the work itself. A helper app extension
  attaches to the host process over the device's RSD tunnel (needs a pairing file and
  LocalDevVPN; on iOS 27 pairing can happen in-app) and runs the same universal script.
  This is a later option that would remove the separate StikDebug app.

**WiniOS needs no custom script.** It uses only commands 0 and 1, so stock `universal.js`
serves it. Our Mac server adds a few extra commands (§2). Stock StikDebug ignores them
safely, which is also how the app tells the two servers apart.

## 2. What WiniOS implements

App side (`wi_jit.h`): `brk #0xf00d` with x16 = command, exactly as universal.js expects.

| x16 | Served by | Use |
|---|---|---|
| 0 detach | StikDebug + our lldb | `wi_jit_detach()` |
| 1 prepare | StikDebug + our lldb | all priming (`wi_jit_init`, lazy chunks, `wi_jit_make_executable_at`) |
| 0x57490000 ping | our lldb only | returns 0x57494E494F53 ("WINIOS"); stock StikDebug returns 0 |
| 0x57490001 alloc / 0x57490002 copy | our lldb only | used only by the M0/M1 spikes (`wi_dbg_alloc/copy`) |
| 0x57490003 prime mode | our lldb only | x0 = index into byte, zero, pair, byte-raw, pair-raw; returns 0x57490100 + index (`wi_jit_set_prime_mode`, `docs/perf/jit-pool.md` section 4). Stock StikDebug leaves x0 alone, which the app reports as "not known" |

The old `brk #0xf00d` (x0 = size, x1 = perms) collided with universal.js, so it was replaced.
`brk #0xf00e` is no longer emitted; the lldb server still accepts it.

`scripts/lldb_wait_attach.py` `jit_serve` serves all of the above. Its prepare writes 0x69 at
every page start, like StikDebug; `jit_serve --prime=zero` (or `PRIME=zero` for
`device-jit-test.sh`) uses one bulk zero write instead. On detach it calls `proc.Detach()`,
and `device-jit-test.sh` then waits for the app to log `done`.

Added 2026-12-20 (Mac-tested only, see `docs/perf/jit-pool.md`): `--prime=pair|byte-raw|pair-raw`
(fewer packets per page; default still `byte`); when several threads are reported in one stop,
`jit_serve` serves the one that is on the `brk` instead of the first one with a stop reason; and
it writes x0 before it moves the pc.

### 2.1 New finding: only never-touched pages can be made runnable

| Spike (`-spike=dirty-a/b/c`) | Result |
|---|---|
| app writes code while RW → mprotect r-x → prepare → call | ❌ `EXC_BAD_ACCESS code=2` |
| same, then rewrite through an RW alias → call | ❌ |
| app only **reads** the page while RW → r-x → prepare → alias write → call | ❌ |
| page never touched → r-x → prepare → alias write → call (M1 `appmap-rx`, `wi_jit`) | ✅ |

So a page that has been faulted in before it becomes r-x cannot become runnable afterwards.
`wi_jit_make_executable_at` handles this: it moves the existing pages aside (`vm_remap`),
maps fresh pages at the same address, makes them r-x, has the debugger prepare them, and
copies the old contents back through the RW alias. Untouched anonymous pages are skipped
(found with `mincore`). For Wine this means the cheapest order is: reserve the image range,
call `make_executable_at` on the fresh range, then read sections into the returned alias.

Also: **priming makes the memory resident.** One dirty byte per page means a 64 MB code
cache costs 64 MB of real memory as soon as it is primed. Lazy priming avoids that.

## 3. The API (`App/Runtime/wi_jit.h`)

```c
const char  *wi_jit_init(size_t reserve);                 // NULL = ok, else error text
const char  *wi_jit_init_ex(const wi_jit_options *);      // .reserve, .prime_chunk (0 = eager), .base_hint,
                                                          // .initial, .low_water, .rw_hint, .reclaim_idle
wi_jit_block wi_jit_alloc(size_t size, size_t align);    // {rx, rw, size}; rx NULL on failure
void         wi_jit_free(wi_jit_block);
void         wi_jit_flush(void *rx, size_t len);          // icache
void        *wi_jit_rw_to_rx(void *rw), *wi_jit_rx_to_rw(void *rx);   // cache + fixed ranges
void        *wi_jit_make_executable_at(void *addr, size_t len);       // returns RW alias
bool         wi_jit_release_alias(void *addr);
bool         wi_jit_detach(bool prime_rest);              // finish priming, let debugger go
wi_jit_status wi_jit_get_status(void);                    // cs_debugged, traced, server, sizes, prime time
const char  *wi_jit_error(void);                          // per-thread message
bool         wi_jit_debugger_attached(void);              // P_TRACED: attached *now*
// growing code cache (docs/perf/jit-pool.md):
void         wi_jit_settle(void);                         // wait until the primer thread is idle
size_t       wi_jit_status_line(char *buf, size_t len);   // one line for a log
void         wi_jit_set_log(void (*log)(const char *));   // init, every grow, first failures
bool         wi_jit_set_prime_mode(const char *mode);     // lldb server only
```

- **Growing code cache** (`initial`, `prime_chunk`, `low_water`; since 2026-12-20, not yet run on
  the phone): the launcher primes `initial` bytes, and a primer thread prepares the next chunk
  when less than `low_water` of prepared room is left. Design, launch arguments, log lines and
  the device verification steps are in `docs/perf/jit-pool.md`.

- Code cache: a PROT_NONE reservation at most 64 GB up, plus a PROT_NONE alias reservation.
  Each chunk is made r-x, prepared, then `vm_remap`ped over the alias reservation, so
  rw = rx + a constant offset. Allocator: first-fit free list kept outside the code memory,
  with alignment and coalescing (O(free blocks); Box64 sub-allocates big blocks anyway).
- Lazy mode (`prime_chunk > 0`): chunks are prepared when allocations first reach them. This
  needs the debugger to stay attached until `wi_jit_detach`.
- Thread safety: one allocator mutex, and one trap mutex so only one brk is in flight.
- Errors: the app never runs a brk unless `CS_DEBUGGED` **and** `P_TRACED` are set, and never
  after `wi_jit_detach`. Otherwise it returns a message telling the user what to do:
  - no debugger: "No debugger attached… Enable JIT for WiniOS in StikDebug (script: universal.js)…"
  - debugger left (for example StikDebug ran without the script): "…no longer attached…"
  - after detach: "JIT was finalized…"

## 4. Device results (lldb over USB from the Mac)

`scripts/device-jit-test.sh <udid> <bundle> -spike=jitapi | jitapi-lazy | prime-bench`
(plus `--no-debugger -spike=jitapi` for the error path).

| Test | Result |
|---|---|
| No debugger: `wi_jit_init` | clean error, no crash ✅ |
| Debugger attached but gone (lldb crashed) | clean "no longer attached" error ✅ |
| `wi_jit_init(64 MB)`, eager | ✅ **4.3–4.9 s** (prepare 1.03–1.17 ms/page = 13–15 MB/s) |
| same with bulk zero write (`PRIME=zero`) | 11.4 s (5.6 MB/s): byte priming is 2.6× faster |
| 20,000 allocs (16 B–2 KB, align 16–4096) + write + flush | 0.27 s; all 20,000 called and verified in 0.004 s |
| free half, reallocate, verify all, free all | ✅, 0 KB leaked |
| 4 threads × 5,000 alloc/write/call/free | ✅ 0 failures, 0.053 s |
| rewrite + flush + call, 100,000× | **0.13 µs each** |
| `make_executable_at(0x140000000, 1 MB + 16 KB)`, contents written beforehand | ✅ got the preferred base; 0.12 s; old code ran (42 43 44), new alias code ran (45) |
| `make_executable_at(0x150000000, 16 MB)` | ✅ 1.19 s (13.5 MB/s, including move and copy back) |
| make_executable_at on unmapped memory / alloc(1 GB) | clean errors ✅ |
| `wi_jit_detach(true)`, then run old code, rewrite through the alias, allocate new blocks | ✅ **JIT keeps working after the debugger detaches**; detach took 0.02 s |
| `make_executable_at` after detach | clean error ✅ |
| Lazy: 64 MB reserved, 1 MB chunks | first chunk 0.20 s; 8 MB of 4 KB blocks in 0.98 s with 7 chunk prepares (slowest alloc 0.15 s) |
| Debugger allocates (x0 = 0): 1/4/16/64 MB | 0.07 / 0.22 / 1.02 / 4.56 s |
| Old spikes: mirror-prime, mirror-scale, appmap-rx, mirror-partial, -jit-assisted | behave exactly as in M1 ✅ |

USB lldb costs ~1.1 ms per page, so **64 MB takes ~4.5 s**. StikDebug sends 128 packets
per batch to the local debugserver, so on-device it should be much faster. Not yet measured.

## 5. Recommended startup for WiniOS

1. Get JIT: StikDebug (URL with `script-name=universal.js`), or the Mac script in development.
2. `wi_jit_init(64 MB)` eager. This is the Box64 dynarec cache (and the arena for Wine thunks).
3. Map the main EXE and the DLLs needed at startup with `make_executable_at`.
4. Then choose between:
   - **Detach** (`wi_jit_detach(true)`): normal signal speed. Nothing new can become
     executable afterwards, so DLLs loaded later must land in memory primed in advance,
     for example a pre-primed image arena. That costs resident memory.
   - **Stay attached**: Wine can load DLLs on demand, but every signal goes through the
     debugger. Wine and Box64 use signals for exceptions and thread suspension, so this is
     a performance risk to measure.

## 6. Still open or blocking on-device JIT without the Mac

1. **Not yet tested with StikDebug itself.** That needs StikDebug installed and paired on the
   phone and someone tapping through its UI, which this agent can't do. Everything on the
   app side is protocol-compatible by construction. Next step: install StikDebug, open
   the `stikdebug://enable-jit…` URL, and run `-spike=jitapi` without the Mac.
2. On-device prepare speed with StikDebug: unmeasured (see §4).
3. The 64 GB address limit in StikDebug's encoding. Enforced; fine on this device.
4. Signals while attached: universal.js forwards them, slowly. Our lldb `jit_serve` stops
   serving on any non-brk signal, so Wine/Box64 runs under the Mac debugger will need
   signal pass-through (`process handle`) later.
5. Primed memory is resident (one dirty byte per page). Keep reservations sized to need,
   or use lazy priming.
6. Non-TXM devices (debugger flag alone is enough) take no special path. StikDebug only
   runs scripts on TXM devices, so on a non-TXM device `wi_jit_init` would report "no
   longer attached". That only affects iPad8,11/12 on iOS 27; ignored for now.
