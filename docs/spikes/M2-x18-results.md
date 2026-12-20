# M2 — x18 / per-thread TEB pointer (2026-12-20)

Device: iPhone 18 Pro, iOS 27.0.1. Code: `App/Runtime/x18.S`, `x18_test.c`; run with
`scripts/device-jit-test.sh <udid> <bundle> --no-debugger -x18` / `-tls`.

Windows ARM64 (and ARM64EC) code finds its TEB through register x18. Apple reserves x18.

## x18: not usable ❌
| Event | x18 after |
|---|---|
| raw syscall (`svc`) | zeroed |
| libc `getpid()` | kept (no kernel entry; cached) |
| `usleep`, `sched_yield` | zeroed |
| 16 threads spinning, preempted | **20,501** clobbers |
| 500 signals while spinning | 975 clobbers. Saved context in the handler *does* hold the value, but `sigreturn` zeroes it |

iOS zeroes x18 on every kernel entry/exit. Repairing it after a fault can't work
(sigreturn zeroes it too).

## Alternatives
| Mechanism | Result |
|---|---|
| `TPIDR_EL0` | ❌ kernel-owned (initial value 1, CPU number); 7,033 clobbers |
| **`TPIDRRO_EL0` (pthread TSD base) + fixed slot** | ✅ **2.4 billion reads, 12 threads, 0 wrong** |

## Decision
`NtCurrentTeb()` for all Windows-side code we compile becomes:
```asm
mrs  x0, tpidrro_el0
and  x0, x0, #~7
ldr  x0, [x0, #SLOT*8]     ; Wine stores each thread's TEB in this pthread TSD slot
```
- Wine: `include/winnt.h:3217` (`register struct _TEB *__wine_current_teb __asm__("x18")`) is
  the single definition, inlined 1,373× in ntdll and 973× in kernel32. Patch it, plus
  the explicit x18 asm in `dlls/ntdll/signal_arm64*.c` and `unix/signal_arm64.c`.
- box64ec: 53 x18 uses, same source (NtCurrentTeb / TEB+0x1788 CHPE CPU area) via
  llvm-mingw headers. Build it against patched headers.
- The slot index must be a constant baked into the PE code: either reserve a key at
  startup and pin it (key was 280 here) or use an unused Darwin-reserved TSD slot. Decide in M2.
- After patching, rebuild and require `llvm-objdump -d | grep x18` = 0 outside the
  known asm stubs.

## Consequence
- Only Windows code **we compile** can run natively on ARM64. Prebuilt **native ARM64
  Windows apps** (rare) are unsupported; they read x18 directly.
- **x64 apps are unaffected**: their TEB access (`gs:`) goes through the emulator.
