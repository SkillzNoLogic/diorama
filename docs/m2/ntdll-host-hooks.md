# M2: ntdll host hooks (contract between the app and ntdll.so)

Status: 2026-12-20, **version 2** (adds `exec_address_limit`; version 1 tables are still
accepted, and then mean "64 GB"). Header: `vendor/wine/include/wine/winios_host.h` (branch `winios/m2-integrate`).
The header is plain C with no Wine includes; copy it or add `vendor/wine/include/wine` to the app's
header path. Background: `ntdll-integration.md` (what ntdll does with the hooks).

## Why

ntdll's Unix side (`ntdll.so`) owns the Windows address space, but on iOS only an attached debugger
can make memory executable (`jit-protocol.md`). ntdll can't speak the debugger protocol, so the app
gives it a table of functions before Wine starts. The app implements them with `wi_jit`.

## Call sequence (app side)

```c
#include "winios_host.h"
#include "wi_jit.h"

wi_jit_init(reserve);                    // 1. debugger attached; code cache primed (box64ec's dynarec pool)
void *ntdll = dlopen(".../ntdll.so", RTLD_NOW | RTLD_LOCAL);
winios_set_host_hooks_fn set = dlsym(ntdll, "__wine_winios_set_host_hooks");
static const struct winios_host_hooks hooks = { sizeof(hooks), WINIOS_HOST_HOOKS_VERSION, ... };
if (set(&hooks)) fail();                 // 2. before __wine_main
... start the in-process server, then __wine_main() on its thread ...
// 3. Keep the debugger attached at least until the program's DLLs are loaded (see "Detaching").
```

- Call `wi_jit_init` **before** `__wine_main`. ntdll reserves most free address space below 8 GB
  when it starts (`reserve_area`) and grows that by 4 GB at a time; a pool created first is
  simply skipped. A pool created later still works, as long as it lands below 64 GB.
- `__wine_winios_set_host_hooks` returns 0 (ok), -1 (bad table: version not 1 or 2, `size` smaller than
  that version's struct (`WINIOS_HOST_HOOKS_V1_SIZE` / `sizeof`), or a required hook is NULL), -2 (Wine
  already started; ignored). ntdll copies the table, so it may live on the stack.

## The hooks

| Hook | Req. | wi_jit implementation | Called when |
|---|---|---|---|
| `jit_make_executable_at(addr, len)` → RW alias or NULL | yes | `wi_jit_make_executable_at` | loading a native (ARM64 / ARM64EC / ARM64X) PE image; `NtProtectVirtualMemory` / `NtAllocateVirtualMemory` adding execute on native memory |
| `jit_release_alias(addr)` → nonzero ok | yes | `wi_jit_release_alias` | when ntdll unmaps or replaces primed pages (it keeps the alias until then) |
| `jit_flush(rx, len)` | yes | `wi_jit_flush` | after writing code through an alias, after zero-filling a JIT block |
| `jit_available()` → nonzero = yes | no (NULL = yes) | `wi_jit_debugger_attached() && !wi_jit_get_status().detached` | before an execute request that needs priming, to fail early with `STATUS_DYNAMIC_CODE_BLOCKED` |
| `jit_alloc(size, align, &rx, &rw)` → `WINIOS_JIT_*` | no | `wi_jit_alloc(size, align)`; `!wi_jit_is_initialized()` → `WINIOS_JIT_UNAVAILABLE`; `rx == NULL` → `WINIOS_JIT_NO_MEMORY` | `__wine_winios_jit_alloc` (box64ec dynarec chunks) |
| `jit_free(rx, rw, size)` | if `jit_alloc` | `wi_jit_free((wi_jit_block){rx, rw, size})` | `__wine_winios_jit_free` |
| `host_page_size()` | no (NULL = `sysconf`) | `return WI_JIT_PAGE;` | once at startup (checked against `sysconf(_SC_PAGESIZE)`) |
| `log(level, msg)` | no (NULL = stderr) | `wi_wine_log("ntdll[%d]: %s", level, msg)` | WiniOS-specific events only (levels `WINIOS_LOG_ERROR..TRACE`) |
| `jit_error()` | no | `wi_jit_error` | after a failed `jit_*` call, to add the reason to ntdll's log line |
| `exec_address_limit` (v2, a value) | no (0 = 64 GB) | 64 GB with StikDebug; `(size_t)-1` with the WiniOS lldb server (no limit) | placement: native code below it, other memory above it when possible |

### Exact semantics

**Threading and context.** ntdll calls every hook while holding its virtual-memory lock with async
signals blocked, from any thread that runs Wine code (not only the `__wine_main` thread). Hooks
must be thread safe, must not call into ntdll or any Wine export, and must not take locks that a
Wine thread could hold while calling into the app. They may block for seconds (priming over USB is
~1 ms per 16 KB page). Only the debugger protocol's `brk #0xf00d` may trap.

**Alignment.** Every `addr`/`len`/`size` ntdll passes to `jit_make_executable_at`, `jit_release_alias`,
`jit_alloc` and `jit_free` is a multiple of the host page size (16 KB). `jit_flush` takes any range.

**`jit_make_executable_at(addr, len)`**
- The range is already mapped by ntdll (ntdll makes it `r--` just before the call), below
  `exec_address_limit` if ntdll can help it (native images and native executable allocations are
  placed below it).
- Must **preserve the current contents** (move-and-copy for touched pages, as `wi_jit_make_executable_at`
  already does; untouched pages are just primed). On return the range is r-x at `addr`.
- Returns an RW alias of `addr` (same physical pages), or NULL on failure. ntdll writes through the
  alias, calls `jit_flush(addr, len)`, and **keeps the alias** while the pages stay primed: stores to
  writable 4 KB Windows pages that share a 16 KB host page with code are emulated through it. Right
  before ntdll unmaps primed pages it calls `jit_release_alias(addr)` (same `addr` as the prime) and
  then `munmap`s the r-x pages itself (iOS refuses `MAP_FIXED` over primed pages). It may later prime
  an overlapping range again. ntdll never makes primed pages writable in place.
- Fast path ntdll uses for PE images: the image range is freshly mapped and untouched, ntdll calls
  this for the executable sections first and fills them through the alias. Slow path (`VirtualProtect`
  on data an app already wrote): the pages are touched, so the hook does the move-and-copy.

**`jit_alloc(size, align, &rx, &rw)`** — box64ec's dynarec memory (`box64ec-port.md` §3):
- `align` is the host page size. `rx` must be host-page aligned and `rx + size <= 0x10_0000_0000`.
- `rw - rx` must be **the same for every allocation** (one cache + one alias, as `wi_jit_init`
  builds). ntdll checks this and refuses blocks with a different delta (returns `STATUS_NO_MEMORY`).
- The memory must already be primed (eager `wi_jit_init`, or lazy mode while the debugger is still
  attached). ntdll zero-fills it through `rw` and flushes `rx`, so stale contents are fine.
- Return `WINIOS_JIT_UNAVAILABLE` when there is no JIT at all (not initialized, no debugger): box64ec
  then switches to its interpreter for good. `WINIOS_JIT_NO_MEMORY` when the cache is full.
- ntdll registers `rx` as a committed `PAGE_EXECUTE_READ` private view, marks it as ARM64EC code in
  the PEB EC bitmap, and never lets Windows code free, re-protect or unmap it.

**`jit_free(rx, rw, size)`** gets exactly what one `jit_alloc` returned (size = the size ntdll asked for).

## Status codes Windows code sees

| Situation | Result |
|---|---|
| hooks not set, or `jit_make_executable_at` fails while loading a native PE image | image load fails with `STATUS_DYNAMIC_CODE_BLOCKED`; the log line names the image and the hook error |
| `NtProtectVirtualMemory`/`NtAllocateVirtualMemory` asks for execute on native memory and `jit_available()` is false or priming fails | `STATUS_DYNAMIC_CODE_BLOCKED` (Windows' "arbitrary code guard" status; apps already handle it) |
| native `PAGE_EXECUTE_READWRITE` / `PAGE_EXECUTE_WRITECOPY` allocation or protection | `STATUS_DYNAMIC_CODE_BLOCKED` (refused on purpose: every store would be a fault) |
| `__wine_winios_jit_alloc` with no `jit_alloc` hook / `WINIOS_JIT_UNAVAILABLE` | `STATUS_DYNAMIC_CODE_BLOCKED` |
| x64 (emulated) code asking for any execute protection | succeeds; the host pages just don't get `PROT_EXEC` (box64ec reads guest code as data) |

## Detaching

After `wi_jit_detach`, nothing new can become executable. With this version of ntdll that means:
- every native DLL the program loads after detaching fails to load (`STATUS_DYNAMIC_CODE_BLOCKED`);
- box64ec's pool keeps working (already primed) as long as `jit_alloc` doesn't need fresh chunks.

So for the first device runs: **stay attached** (`WI_WINE_JIT_ATTACHED` style). A pre-primed image
arena or signed-code remapping (`M2-signed-code-results.md`) will remove this restriction later.

## Minimal implementation (for `App/Runtime/wi_wine.c`)

```c
static void *h_make_exec(void *a, size_t n) { return wi_jit_make_executable_at(a, n); }
static int   h_release(void *a)            { return wi_jit_release_alias(a); }
static void  h_flush(void *rx, size_t n)    { wi_jit_flush(rx, n); }
static int   h_available(void)              { return wi_jit_debugger_attached() && !wi_jit_get_status().detached; }
static int   h_alloc(size_t n, size_t al, void **rx, void **rw) {
    if (!wi_jit_is_initialized()) return WINIOS_JIT_UNAVAILABLE;
    wi_jit_block b = wi_jit_alloc(n, al);
    if (!b.rx) return WINIOS_JIT_NO_MEMORY;
    *rx = b.rx; *rw = b.rw; return WINIOS_JIT_OK;
}
static void  h_free(void *rx, void *rw, size_t n) { wi_jit_free((wi_jit_block){ rx, rw, n }); }
static size_t h_page(void)                  { return WI_JIT_PAGE; }
static void  h_log(int lvl, const char *m)  { wi_wine_log("ntdll[%d]: %s", lvl, m); }

static const struct winios_host_hooks hooks = {
    .size = sizeof(hooks), .version = WINIOS_HOST_HOOKS_VERSION,
    .exec_address_limit = 0,   /* StikDebug: 64 GB. Mac lldb server: (size_t)-1 */
    .jit_make_executable_at = h_make_exec, .jit_release_alias = h_release, .jit_flush = h_flush,
    .jit_available = h_available, .jit_alloc = h_alloc, .jit_free = h_free,
    .host_page_size = h_page, .log = h_log, .jit_error = wi_jit_error,
};
```
Note `h_log` runs with ntdll's lock held: `wi_wine_log` must not call into Wine (it doesn't; it
writes to the log fd).
