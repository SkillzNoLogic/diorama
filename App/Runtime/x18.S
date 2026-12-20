// x18 survival tests. Windows ARM64 code keeps the TEB pointer in x18; Apple
// reserves x18. These probe whether iOS preserves a user value in x18.
.text
.p2align 2

// uint64_t wi_x18_spin(uint64_t magic, uint64_t iters)
// Holds x18 = magic for `iters` loop iterations; returns how many times it was
// found changed (and re-set). 0 = preserved across every preemption.
.globl _wi_x18_spin
_wi_x18_spin:
    stp     x19, x20, [sp, #-16]!
    mov     x19, x18
    mov     x18, x0
    mov     x20, #0
1:  cmp     x18, x0
    b.eq    2f
    add     x20, x20, #1
    mov     x18, x0
2:  subs    x1, x1, #1
    b.ne    1b
    mov     x18, x19
    mov     x0, x20
    ldp     x19, x20, [sp], #16
    ret

// uint64_t wi_x18_after_svc(uint64_t magic): x18 after a raw getpid syscall.
.globl _wi_x18_after_svc
_wi_x18_after_svc:
    stp     x19, x20, [sp, #-16]!
    mov     x19, x18
    mov     x18, x0
    mov     x16, #20
    svc     #0x80
    mov     x0, x18
    mov     x18, x19
    ldp     x19, x20, [sp], #16
    ret

// uint64_t wi_x18_around_call(uint64_t magic, void (*fn)(void)): x18 after fn().
.globl _wi_x18_around_call
_wi_x18_around_call:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    stp     x19, x20, [sp, #16]
    mov     x19, x18
    mov     x18, x0
    blr     x1
    mov     x0, x18
    mov     x18, x19
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret

// uint64_t wi_x18_read(void)
.globl _wi_x18_read
_wi_x18_read:
    mov     x0, x18
    ret

// ---- alternative per-thread pointers ----

// uint64_t wi_tpidr_spin(uint64_t magic, uint64_t iters): like wi_x18_spin, for TPIDR_EL0.
// Returns UINT64_MAX if writing TPIDR_EL0 didn't stick at all.
.globl _wi_tpidr_spin
_wi_tpidr_spin:
    stp     x19, x20, [sp, #-16]!
    mrs     x19, tpidr_el0
    msr     tpidr_el0, x0
    mrs     x9, tpidr_el0
    cmp     x9, x0
    b.ne    3f
    mov     x20, #0
1:  mrs     x9, tpidr_el0
    cmp     x9, x0
    b.eq    2f
    add     x20, x20, #1
    msr     tpidr_el0, x0
2:  subs    x1, x1, #1
    b.ne    1b
    msr     tpidr_el0, x19
    mov     x0, x20
    ldp     x19, x20, [sp], #16
    ret
3:  msr     tpidr_el0, x19
    mov     x0, #-1
    ldp     x19, x20, [sp], #16
    ret

// uint64_t wi_tpidr_read(void) / void wi_tpidr_write(uint64_t)
.globl _wi_tpidr_read
_wi_tpidr_read:
    mrs     x0, tpidr_el0
    ret
.globl _wi_tpidr_write
_wi_tpidr_write:
    msr     tpidr_el0, x0
    ret

// uint64_t wi_tsd_slot_read(uint64_t slot): the 3-instruction NtCurrentTeb candidate.
// TPIDRRO_EL0 = this pthread's TSD base (low 3 bits may hold the CPU number).
.globl _wi_tsd_slot_read
_wi_tsd_slot_read:
    mrs     x9, tpidrro_el0
    and     x9, x9, #~7
    ldr     x0, [x9, x0, lsl #3]
    ret
