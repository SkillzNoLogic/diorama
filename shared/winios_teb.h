/* SPDX-License-Identifier: MIT (shared/LICENSE.md)
 * WiniOS: how Windows-side ARM64/ARM64EC code finds its TEB on iOS.
 *
 * iOS zeroes x18 on every kernel entry (docs/spikes/M2-x18-results.md), so the
 * Windows convention "x18 = TEB" can't be used. Instead every thread that runs
 * Windows code stores its TEB pointer in a pthread TSD slot, and Windows code
 * reads it through TPIDRRO_EL0 (this thread's TSD base; low 3 bits may hold the
 * CPU number). Verified on device: 2.4e9 reads, 12 threads, 0 wrong.
 *
 * Shared by the Wine port (vendor/wine, branch winios/ios-build) and the box64ec
 * build (vendor/box64, branch winios/jit-split). WINIOS_TEB_TSD_SLOT must be a
 * compile-time constant; it is chosen by the Wine port (docs/m2/wine-ios-build.md)
 * and the same value is hard-coded in Wine's include/winnt.h under __WINIOS__.
 *
 * Slot choice: 6.
 *  - xnu libsyscall/os/tsd.h reserves slots 0-9 for libsyscall and says
 *    "slot 6 is reserved for Windows/WINE compatibility reasons"; nothing in
 *    libSystem uses it (0-5, 7-9 are THREAD_SELF, ERRNO, MIG_REPLY,
 *    MACH_THREAD_SELF, QOS_CLASS, RETURN_TO_KERNEL, PTR_MUNGE, ...).
 *  - libpthread never hands it out: static keys (pthread_key_init_np) are
 *    10..255 and dynamic keys (pthread_key_create) start at 256 (280 seen on the
 *    device, 262 on macOS 27.3); pthread_key_init_np(6) and
 *    pthread_setspecific(6) return EINVAL.
 *  - It is NULL in every new thread (also for reused thread structs), so a
 *    stale TEB can't leak into a fresh thread.
 *  - A dynamic key would not work: its number depends on how many keys the app
 *    and frameworks created first, and must be a constant here.
 * The Wine unix side (dlls/ntdll/unix/signal_arm64.c) checks at startup that
 * pthread_key_init_np(6) is still refused and that the slot is empty before
 * storing the TEB, and aborts with a message otherwise. Writes go straight to
 * TSD memory (tsd[6] = teb), since the pthread API refuses reserved slots.
 */
#ifndef WINIOS_TEB_H
#define WINIOS_TEB_H

#ifndef WINIOS_TEB_TSD_SLOT
#define WINIOS_TEB_TSD_SLOT 6
#endif

#if defined(__aarch64__) || defined(__arm64ec__) || defined(_M_ARM64) || defined(_M_ARM64EC)
static inline void *winios_current_teb(void)
{
    void *teb;
    __asm__ __volatile__("mrs %0, tpidrro_el0\n\t"
                         "and %0, %0, #~7\n\t"
                         "ldr %0, [%0, %1]"
                         : "=&r"(teb) : "i"(WINIOS_TEB_TSD_SLOT * 8));
    return teb;
}
#endif

#endif
