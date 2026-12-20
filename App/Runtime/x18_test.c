#include "spikes.h"

#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>

uint64_t wi_x18_spin(uint64_t magic, uint64_t iters);
uint64_t wi_x18_after_svc(uint64_t magic);
uint64_t wi_x18_around_call(uint64_t magic, void (*fn)(void));
uint64_t wi_x18_read(void);

#define MAGIC 0x5445420000001234ull   // "TEB" + tag
#define LOG(...) do { char b_[256]; snprintf(b_, sizeof b_, __VA_ARGS__); wi_spike_log_line(b_); } while (0)

static void do_usleep(void) { usleep(20000); }
static void do_yield(void) { for (int i = 0; i < 1000; i++) sched_yield(); }
static void do_getpid_libc(void) { (void)getpid(); }

typedef struct { uint64_t iters, clobbers; } spin_arg;
static void *spin_thread(void *p) {
    spin_arg *a = p;
    a->clobbers = wi_x18_spin(MAGIC, a->iters);
    return NULL;
}

static volatile uint64_t g_sig_count, g_sig_ctx_x18, g_sig_live_x18;
static void on_sig(int sig, siginfo_t *info, void *uctx) {
    (void)sig; (void)info;
    ucontext_t *uc = uctx;
    g_sig_ctx_x18 = uc->uc_mcontext->__ss.__x[18];   // what the kernel saved
    g_sig_live_x18 = wi_x18_read();                 // what the handler sees
    g_sig_count++;
}

void wi_spike_run_x18(void) {
    LOG("x18: initial value in this thread = 0x%llx", (unsigned long long)wi_x18_read());

    uint64_t v = wi_x18_after_svc(MAGIC);
    LOG("x18: after raw svc getpid -> 0x%llx (%s)", (unsigned long long)v, v == MAGIC ? "PRESERVED" : "CLOBBERED");
    v = wi_x18_around_call(MAGIC, do_getpid_libc);
    LOG("x18: after libc getpid() -> %s", v == MAGIC ? "PRESERVED" : "CLOBBERED");
    v = wi_x18_around_call(MAGIC, do_usleep);
    LOG("x18: after usleep(20ms) (blocked, switched out) -> %s (0x%llx)", v == MAGIC ? "PRESERVED" : "CLOBBERED", (unsigned long long)v);
    v = wi_x18_around_call(MAGIC, do_yield);
    LOG("x18: after 1000x sched_yield -> %s", v == MAGIC ? "PRESERVED" : "CLOBBERED");

    // Preemption: more spinning threads than cores, so threads get descheduled.
    enum { N = 16 };
    pthread_t th[N];
    spin_arg args[N];
    for (int i = 0; i < N; i++) { args[i].iters = 1500000000ull; args[i].clobbers = 0; pthread_create(&th[i], NULL, spin_thread, &args[i]); }
    uint64_t total = 0;
    for (int i = 0; i < N; i++) { pthread_join(th[i], NULL); total += args[i].clobbers; }
    LOG("x18: %d threads x 1.5e9 iters under contention -> %llu clobbers (%s)", N,
        (unsigned long long)total, total == 0 ? "PRESERVED across preemption" : "CLOBBERED by preemption");

    // Signals delivered while spinning.
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sig;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGUSR1, &sa, NULL);
    spin_arg sarg = { 3000000000ull, 0 };
    pthread_t st;
    pthread_create(&st, NULL, spin_thread, &sarg);
    usleep(50000);
    for (int i = 0; i < 500; i++) { pthread_kill(st, SIGUSR1); usleep(1000); }
    pthread_join(st, NULL);
    LOG("x18: %llu signals while spinning -> %llu clobbers after return (%s)",
        (unsigned long long)g_sig_count, (unsigned long long)sarg.clobbers,
        sarg.clobbers == 0 ? "PRESERVED across signals" : "CLOBBERED by signal return");
    LOG("x18: in handler: saved context x18=0x%llx, live x18=0x%llx",
        (unsigned long long)g_sig_ctx_x18, (unsigned long long)g_sig_live_x18);
    signal(SIGUSR1, SIG_DFL);
}

// ---- alternatives for NtCurrentTeb() ----
uint64_t wi_tpidr_spin(uint64_t magic, uint64_t iters);
uint64_t wi_tpidr_read(void);
void wi_tpidr_write(uint64_t v);
uint64_t wi_tsd_slot_read(uint64_t slot);

static void *tpidr_thread(void *p) {
    spin_arg *a = p;
    a->clobbers = wi_tpidr_spin(MAGIC, a->iters);
    return NULL;
}

static pthread_key_t g_key;
typedef struct { uint64_t mismatches, checks; uint64_t slot; } tsd_arg;
static void *tsd_thread(void *p) {
    tsd_arg *a = p;
    uint64_t mine = MAGIC ^ (uint64_t)(uintptr_t)pthread_self();
    pthread_setspecific(g_key, (void *)(uintptr_t)mine);
    for (uint64_t i = 0; i < 200000000ull; i++) {
        if (wi_tsd_slot_read(a->slot) != mine) a->mismatches++;
        a->checks++;
        if ((i & 0xffffff) == 0) usleep(100);
    }
    return NULL;
}

void wi_spike_run_tls(void) {
    // TPIDR_EL0
    uint64_t orig = wi_tpidr_read();
    LOG("tpidr: TPIDR_EL0 initial = 0x%llx", (unsigned long long)orig);
    spin_arg one = { 1000, 0 };
    tpidr_thread(&one);
    if (one.clobbers == UINT64_MAX) {
        LOG("tpidr: write to TPIDR_EL0 did not stick -> not usable");
    } else {
        wi_tpidr_write(MAGIC);
        usleep(20000);
        uint64_t v = wi_tpidr_read();
        LOG("tpidr: after usleep -> %s", v == MAGIC ? "PRESERVED" : "CLOBBERED");
        wi_tpidr_write(orig);
        enum { N = 16 };
        pthread_t th[N];
        spin_arg args[N];
        for (int i = 0; i < N; i++) { args[i].iters = 1000000000ull; args[i].clobbers = 0; pthread_create(&th[i], NULL, tpidr_thread, &args[i]); }
        uint64_t total = 0;
        for (int i = 0; i < N; i++) { pthread_join(th[i], NULL); total += args[i].clobbers; }
        LOG("tpidr: %d threads under contention -> %llu clobbers (%s)", N, (unsigned long long)total,
            total == 0 ? "PRESERVED" : "CLOBBERED");
    }

    // TPIDRRO_EL0 + pthread TSD slot
    pthread_key_create(&g_key, NULL);
    LOG("tsd: pthread key = %lu", (unsigned long)g_key);
    enum { M = 12 };
    pthread_t th[M];
    tsd_arg a[M];
    for (int i = 0; i < M; i++) { memset(&a[i], 0, sizeof a[i]); a[i].slot = g_key; pthread_create(&th[i], NULL, tsd_thread, &a[i]); }
    uint64_t mism = 0, checks = 0;
    for (int i = 0; i < M; i++) { pthread_join(th[i], NULL); mism += a[i].mismatches; checks += a[i].checks; }
    LOG("tsd: %d threads, %llu reads via tpidrro_el0+slot -> %llu wrong (%s)", M, (unsigned long long)checks,
        (unsigned long long)mism, mism == 0 ? "RELIABLE per-thread pointer" : "UNRELIABLE");
}
