# M2: signed-code remapping & primed-pool purging (2026-12-20)

Device: iPhone 18 Pro, iOS 27.0.1. Code: `App/Runtime/signed_blob.S`, `spikes2.c`.
Run: `device-jit-test.sh … --no-debugger -signed`, `device-jit-test.sh … -spike=purge|purge-pool`.

## 1. Signed code pages run anywhere, **no debugger** ✅
A 32 KB, 16 KB-aligned blob in the app's signed `__TEXT` (`__TEXT,__winios_blob`):

| Test (debugger NOT attached) | Result |
|---|---|
| direct call | ✅ 77 |
| `vm_remap` shared, anywhere | ✅ 77 (cur=r-x, max=rwx) |
| `vm_remap` copy, anywhere | ✅ 77 |
| reserve RW range at 0x150000000, `vm_remap FIXED|OVERWRITE` the blob over its start | ✅ 77 |
| code at 0x150004000 reads the adjacent anonymous RW page via `adr`+`ldr` | ✅ 0x1234 |

**Meaning:** code we compile ahead of time can be shipped as signed pages and placed at
any address, PE-style, next to writable data, without any debugger. Wine's
ARM64/ARM64EC PE DLLs (and box64ec.dll's code) can run with **no JIT priming at all**:
- Build each DLL with a fixed base and 16 KB-aligned sections (no relocations to apply
  to code), embed each code section page-aligned in a signed dylib/section of the app,
  and have Wine's image loader `vm_remap` those pages into the image instead of
  mapping/priming them. Data sections are ordinary RW memory.
- Only the translator's dynamic code (Box64 dynarec) still needs JIT. With Box64's
  interpreter, **a no-debugger mode is possible** (docs/IDEAS.md top picks #1–#2).
- Caveat: code pages must never need writing (no relocations or hotpatching in
  `.text`); keep IAT/data writes in data sections. Import thunks must point into data.

## 2. Primed JIT pools can be released from the memory footprint ✅ (partly)
| Step (64 MB pool, debugger-primed) | Footprint |
|---|---|
| before init | 17 MB |
| after priming | 81 MB |
| after `MADV_FREE_REUSABLE` on the RW alias | **17 MB** |
| 5.76 GB memory pressure applied | pool pages still resident (not reclaimed) |
| `MADV_FREE_REUSE`, rewrite + call all 4,096 pages | ✅ 4096/4096 executable |

**Meaning:** primed-but-unused pool memory can be marked reusable so it doesn't count
against the jetsam limit; reusing it keeps it executable. Not proven: whether a page
the kernel *actually* reclaims stays executable (the kernel didn't reclaim under
this pressure). Safe use today: mark idle pool chunks reusable; on reuse, verify by
executing a probe stub (cheap) and re-prime if needed (needs debugger, so only before detach).

Also: `MADV_FREE_REUSABLE` / `MADV_DONTNEED` / `vm_behavior_set(REUSABLE)` on a primed
page never broke executability in the small test.
