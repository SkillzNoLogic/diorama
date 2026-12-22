#ifndef WINIOS_WI_LOCK_H
#define WINIOS_WI_LOCK_H
// Locks of the app that threads of Windows programs take too.
//
// Wine suspends and ends such threads with signals, wherever they are. Several Windows processes
// share these locks with each other and with the UI, so a thread that ended or was suspended while
// it held one would stop everything: signals wait until the lock is free again. Faults don't.
#include <os/lock.h>
#include <pthread.h>
#include <signal.h>

static inline sigset_t wi_block_signals(void) {
    sigset_t set, old;
    sigfillset(&set);
    sigdelset(&set, SIGSEGV);
    sigdelset(&set, SIGBUS);
    sigdelset(&set, SIGILL);
    sigdelset(&set, SIGFPE);
    sigdelset(&set, SIGTRAP);
    pthread_sigmask(SIG_BLOCK, &set, &old);
    return old;
}

static inline void wi_restore_signals(sigset_t old) { pthread_sigmask(SIG_SETMASK, &old, NULL); }

static inline void wi_restore_signals_at(sigset_t *old) { wi_restore_signals(*old); }
/// Signals wait until the end of the enclosing block. For calls into system frameworks that take
/// locks of their own (Core Animation): the UI needs those too.
#define WI_SIGNALS_WAIT \
    __attribute__((cleanup(wi_restore_signals_at), unused)) sigset_t wi_signals_old = wi_block_signals()

static inline sigset_t wi_lock(os_unfair_lock *lock) {
    sigset_t old = wi_block_signals();
    os_unfair_lock_lock(lock);
    return old;
}

static inline void wi_unlock(os_unfair_lock *lock, sigset_t old) {
    os_unfair_lock_unlock(lock);
    wi_restore_signals(old);
}

#endif
