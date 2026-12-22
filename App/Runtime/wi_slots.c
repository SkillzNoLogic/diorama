// Slots: several Windows processes in one Unix process. See wi_slots.h; the Mac harness that
// this follows is tests/mp0/mp0_launch.c, the test of this file is tests/mp-app.
#include "wi_slots.h"
#include "wi_lock.h"

#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdatomic.h>
#include <sys/ucontext.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef void (*wine_main_inproc_fn)(int argc, char *argv[], int server_fd, unsigned int server_port);
typedef int (*wine_mp_teardown_fn)(char *report, size_t size);

#define EXPORT __attribute__((visibility("default"), used))
#define MAX_SLOTS 32
#define THREADS_GONE_MS 5000

static uint64_t g_quit_grace;       // QUIT_GRACE_MS in mach time
typedef enum { SLOT_FREE, SLOT_STARTING, SLOT_RUNNING, SLOT_ENDING, SLOT_BROKEN } slot_state;

struct slot {
    slot_state state;
    uint64_t quit_at;           // mach time of the last thread that the server ended; 0: none
    char dir[1100];                 // folder of its libraries
    void *ntdll;
    const void *base;               // image base of its ntdll.so
    const void *id;                 // what its ntdll.so calls itself (an address inside it)
    wine_main_inproc_fn main;
    int argc;
    char **argv;
    int server_fd;
    pthread_t thread;               // the process's first thread
    struct sigaction act[NSIG];     // the handlers its ntdll.so asked for
    mach_port_t *threads;           // every thread that ran in it (a send right each)
    int thread_count, thread_room;
    wi_slot_result result;
};

static struct slot g_slots[MAX_SLOTS];
static int g_count;
static wi_slots_host g_host;
static unsigned int g_server_port;
static char g_error[400];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_key;                       // struct slot * of a Windows process's thread
static struct sigaction g_prev[NSIG];             // what the app had before the router
static bool g_routed[NSIG];

static void slog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void slog(const char *fmt, ...) {
    char line[900];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (g_host.log) g_host.log(line);
}

const char *wi_slots_error(void) { return g_error; }

// Wine ends the threads of a process with a signal, wherever they are. A thread that ended while
// it held one of these locks would stop every other process, so signals stay blocked meanwhile.
static void lock_slots(sigset_t *old) {
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, old);
    pthread_mutex_lock(&g_lock);
}

static void unlock_slots(const sigset_t *old) {
    pthread_mutex_unlock(&g_lock);
    pthread_sigmask(SIG_SETMASK, old, NULL);
}

static int index_of(const struct slot *s) { return (int)(s - g_slots); }

int wi_slots_current(void) {
    const struct slot *s = g_count ? pthread_getspecific(g_key) : NULL;
    return s ? index_of(s) : -1;
}

/// A new thread starts with its creator's signal mask, and creators here have signals blocked.
static void allow_signals(void) {
    sigset_t none;
    sigemptyset(&none);
    pthread_sigmask(SIG_SETMASK, &none, NULL);
}

// ---- the bundle's slots --------------------------------------------------------------------
static bool is_file(const char *dir, const char *name) {
    char path[1300];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void slot_dir(char *out, size_t size, const char *unix_dir, int k) {
    if (k) snprintf(out, size, "%s/slot%d", unix_dir, k);
    else snprintf(out, size, "%s", unix_dir);
}

int wi_slots_count(const char *unix_dir, int limit) {
    int n = 1;
    char dir[1100];
    if (!is_file(unix_dir, "mpzone.so")) return 1;       // staged without copies
    if (limit <= 0 || limit > MAX_SLOTS) limit = MAX_SLOTS;
    while (n < limit) {
        slot_dir(dir, sizeof dir, unix_dir, n);
        if (!is_file(dir, "ntdll.so")) break;
        n++;
    }
    return n;
}

static bool start_quitter(void);

int wi_slots_init(const char *unix_dir, int count, const wi_slots_host *host) {
    if (g_count) return 0;
    if (count < 2 || count > MAX_SLOTS) { snprintf(g_error, sizeof g_error, "%d slots", count); return -1; }
    if (pthread_key_create(&g_key, NULL)) { snprintf(g_error, sizeof g_error, "no thread key"); return -1; }
    for (int i = 0; i < count; i++) slot_dir(g_slots[i].dir, sizeof g_slots[i].dir, unix_dir, i);
    if (!start_quitter()) { snprintf(g_error, sizeof g_error, "no quitter thread"); return -1; }
    g_host = *host;
    g_count = count;
    return 0;
}

void wi_slots_set_server_port(unsigned int port) { g_server_port = port; }

// ---- signals: one table of handlers per ntdll.so, chosen by the current thread --------------
static bool defer_quit(const ucontext_t *uc);
static atomic_int g_strays;             // SIGQUITs that reached a thread nobody wanted to end

static void router(int sig, siginfo_t *info, void *uc) {
    struct slot *s = pthread_getspecific(g_key);
    if (sig == SIGQUIT && s && defer_quit(uc)) return;
    if (s && s->act[sig].sa_sigaction) { s->act[sig].sa_sigaction(sig, info, uc); return; }
    // A thread that is on its way out has lost its key already, and the quitter may send SIGQUIT twice.
    // The default action would end the app (seen on the phone when Steam's web helper was ended).
    if (sig == SIGQUIT) { atomic_fetch_add(&g_strays, 1); return; }
    // A thread of the app, the server or a reaper: what the app had installed.
    const struct sigaction *p = &g_prev[sig];
    if (p->sa_handler == SIG_IGN) return;
    if (p->sa_handler == SIG_DFL) {
        signal(sig, SIG_DFL);       // a fault happens again on return, now with the default action
        if (!info || info->si_code == SI_USER || info->si_code == 0) raise(sig);
        return;
    }
    if (p->sa_flags & SA_SIGINFO) p->sa_sigaction(sig, info, uc);
    else p->sa_handler(sig);
}

static struct slot *slot_of_address(const void *address) {
    Dl_info info;
    if (!dladdr(address, &info)) return NULL;
    for (int i = 0; i < g_count; i++)
        if (g_slots[i].ntdll && g_slots[i].base == info.dli_fbase) return &g_slots[i];
    return NULL;
}

EXPORT int winios_mp_sigaction(void *id, int sig, const struct sigaction *act) {
    struct slot *s = pthread_getspecific(g_key);
    if (!s) s = slot_of_address(id);
    if (!s || sig <= 0 || sig >= NSIG) return -1;
    sigset_t old;
    int rc = 0;
    lock_slots(&old);
    s->act[sig] = *act;
    if (!g_routed[sig]) {
        struct sigaction m = *act;
        m.sa_sigaction = router;
        m.sa_flags |= SA_SIGINFO;
        rc = sigaction(sig, &m, &g_prev[sig]);
        g_routed[sig] = rc == 0;
    }
    unlock_slots(&old);
    return rc;
}

static bool thread_alive(mach_port_t th) {
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    return thread_info(th, THREAD_BASIC_INFO, (thread_info_t)&info, &count) == KERN_SUCCESS;
}

/// Drops the threads that are gone; returns how many are left. Lock held.
static int prune_threads(struct slot *s) {
    int n = 0;
    for (int i = 0; i < s->thread_count; i++) {
        if (thread_alive(s->threads[i])) s->threads[n++] = s->threads[i];
        else mach_port_deallocate(mach_task_self(), s->threads[i]);
    }
    return s->thread_count = n;
}

/// First thing on every thread of a Windows process.
EXPORT void winios_mp_thread_init(void *id) {
    struct slot *s = pthread_getspecific(g_key);
    if (!s && !(s = slot_of_address(id))) return;
    sigset_t old;
    lock_slots(&old);
    pthread_setspecific(g_key, s);
    s->id = id;
    mach_port_t self = mach_thread_self();
    bool known = false;
    for (int i = 0; i < s->thread_count && !known; i++) known = s->threads[i] == self;
    if (!known && s->thread_count == s->thread_room) {
        // a program can start and end any number of threads: forget the dead ones first
        if (prune_threads(s) > s->thread_room / 2 || !s->thread_room) {
            int room = s->thread_room ? s->thread_room * 2 : 64;
            mach_port_t *bigger = realloc(s->threads, (size_t)room * sizeof *bigger);
            if (bigger) { s->threads = bigger; s->thread_room = room; }
        }
    }
    if (!known && s->thread_count < s->thread_room) s->threads[s->thread_count++] = self;
    else mach_port_deallocate(mach_task_self(), self);
    unlock_slots(&old);
}

// ---- the current directory is one for all processes ------------------------------------------
static pthread_mutex_t g_cwd_lock = PTHREAD_MUTEX_INITIALIZER;
static sigset_t g_cwd_mask;     // of the thread that holds g_cwd_lock

EXPORT void winios_mp_cwd_lock(int lock) {
    if (lock) {
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_BLOCK, &all, &old);
        pthread_mutex_lock(&g_cwd_lock);
        g_cwd_mask = old;
    } else {
        sigset_t old = g_cwd_mask;
        pthread_mutex_unlock(&g_cwd_lock);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    }
}

// ---- the audio session is one for all processes -------------------------------------------------
// `id`: the audio driver of a process. set_active() is called with 1 whenever one starts to play and
// with 0 when the last one has stopped, never by two threads at once. Returns what it returned.
EXPORT int winios_mp_audio_session(const void *id, int active, int (*set_active)(int)) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static const void *playing[MAX_SLOTS];
    int mine = -1, empty = -1, others = 0, rc = 0;
    WI_SIGNALS_WAIT;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_SLOTS; i++) {
        if (playing[i] == id) mine = i;
        else if (playing[i]) others++;
        else if (empty < 0) empty = i;
    }
    if (active) {
        rc = set_active(1);
        if (!rc && mine < 0 && empty >= 0) playing[empty] = id;
    } else if (mine >= 0) {
        playing[mine] = NULL;
        if (!others) rc = set_active(0);
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

// ---- start -------------------------------------------------------------------------------------
static int slot_images(const struct slot *s, bool print) {
    int n = 0;
    size_t len = strlen(s->dir);
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char *name = _dyld_get_image_name(i), *rest;
        // The path dyld reports may have a longer prefix (/private/var/...).
        if (!name || !(rest = strstr(name, s->dir)) || rest[len] != '/') continue;
        rest += len + 1;
        if (strchr(rest, '/') || !strncmp(rest, "winedllcode", 11)) continue;   // another slot's; shared
        n++;
        if (print) slog("slot %d:   still loaded: %s", index_of(s), rest);
    }
    return n;
}

static void free_argv(struct slot *s) {
    for (int i = 0; i < s->argc; i++) free(s->argv[i]);
    free(s->argv);
    s->argv = NULL;
    s->argc = 0;
}

static void *process_thread(void *arg) {
    struct slot *s = arg;
    pthread_setspecific(g_key, s);      // it can end before ntdll announces it
    pthread_setname_np(s->result.toplevel ? "wine-main" : "wine-child");
    allow_signals();
    s->main(s->argc, s->argv, s->server_fd, g_server_port);
    slog("slot %d: __wine_main_inproc returned (unexpected)", index_of(s));
    return NULL;
}

static int unload(struct slot *s) {
    int left, tries = 0;
    dlclose(s->ntdll);
    while ((left = slot_images(s, false)) && tries++ < 16) dlclose(s->ntdll);
    return left;
}

static int start_process(int server_fd, char *const *argv, bool toplevel) {
    char path[1300];
    struct slot *s = NULL;
    sigset_t old;
    // A process that has just ended gives its slot back in some milliseconds: wait for that. For one
    // that was terminated the parent knows first and its slot still counts as running.
    for (int waited = 0; !s; waited += 5) {
        bool ending = false;
        lock_slots(&old);
        for (int i = 0; i < g_count && !s; i++) {
            if (g_slots[i].state == SLOT_FREE) s = &g_slots[i];
            ending |= g_slots[i].state == SLOT_ENDING
                || (g_slots[i].state == SLOT_RUNNING && g_slots[i].quit_at && mach_absolute_time() - g_slots[i].quit_at < 2 * g_quit_grace);
        }
        if (s) { s->state = SLOT_STARTING; s->quit_at = 0; }
        unlock_slots(&old);
        if (s || waited >= (ending ? THREADS_GONE_MS : 500)) break;
        usleep(5000);
    }
    const char *program = argv[0] && argv[1] ? argv[1] : "?";
    if (!s) {
        snprintf(g_error, sizeof g_error, "all %d slots are in use", g_count);
        slog("can't start %s: %s", program, g_error);
        return -1;
    }

    int use = s->result.use + 1;
    memset(&s->result, 0, sizeof s->result);
    s->result.slot = index_of(s);
    s->result.use = use;
    s->result.toplevel = toplevel;
    strlcpy(s->result.program, program, sizeof s->result.program);
    memset(s->act, 0, sizeof s->act);
    s->id = NULL;

    // dlopen outside the lock: initialisers of the libraries may not call back into this file,
    // but dyld's own lock is held meanwhile and other processes' threads load libraries too.
    snprintf(path, sizeof path, "%s/ntdll.so", s->dir);
    s->ntdll = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    s->main = s->ntdll ? (wine_main_inproc_fn)dlsym(s->ntdll, "__wine_main_inproc") : NULL;
    Dl_info info = {0};
    if (!s->main || !dladdr((void *)s->main, &info)) {
        snprintf(g_error, sizeof g_error, "%s: %s", path, s->ntdll ? "no __wine_main_inproc" : dlerror());
        goto failed;
    }
    s->base = info.dli_fbase;
    if (g_host.prepare && g_host.prepare(s->ntdll, s->dir, index_of(s))) {
        snprintf(g_error, sizeof g_error, "the app could not set up slot %d", index_of(s));
        goto failed;
    }

    // The process gets its own copy: the parent's strings go away with the parent's slot.
    int argc = 0;
    while (argv[argc]) argc++;
    s->argv = calloc((size_t)argc + 1, sizeof *s->argv);
    for (int i = 0; s->argv && i < argc; i++) s->argv[i] = strdup(argv[i]);
    s->argc = s->argv ? argc : 0;
    s->server_fd = server_fd;

    slog("slot %d (use %d): starting %s%s, ntdll.so at %p", index_of(s), use, program,
         toplevel ? "" : " (child process)", s->base);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    lock_slots(&old);
    s->state = SLOT_RUNNING;
    int rc = s->argv ? pthread_create(&s->thread, &attr, process_thread, s) : ENOMEM;
    unlock_slots(&old);
    pthread_attr_destroy(&attr);
    if (!rc) return 0;
    snprintf(g_error, sizeof g_error, "no thread for the process: %s", strerror(rc));
    if (g_host.release) g_host.release(index_of(s));
    free_argv(s);

failed:
    slog("slot %d: %s", index_of(s), g_error);
    if (s->ntdll) unload(s);
    lock_slots(&old);
    s->ntdll = NULL;
    s->state = SLOT_FREE;
    unlock_slots(&old);
    return -1;
}

int wi_slots_start(int server_fd, char *const *argv) { return start_process(server_fd, argv, true); }

/// CreateProcess in a Windows program (ntdll's spawn_process), on the parent's thread.
EXPORT int winios_mp_spawn(int fd, char **argv) {
    // The parent's thread can be ended by a signal at any time (TerminateProcess), but not while it
    // holds dyld's lock or a half-started slot. The wait for a slot is part of that; it is short.
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    int rc = start_process(fd, argv, false);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (rc) return -1;                                 // ntdll closes fd and frees argv
    free(argv);                                        // one block with the strings (build_argv)
    return 0;
}

int wi_slots_busy(void) {
    sigset_t old;
    int n = 0;
    lock_slots(&old);
    for (int i = 0; i < g_count; i++)
        n += g_slots[i].state == SLOT_STARTING || g_slots[i].state == SLOT_RUNNING || g_slots[i].state == SLOT_ENDING;
    unlock_slots(&old);
    return n;
}

// ---- killed threads end at a safe point ----------------------------------------------------------
// Wine ends the threads of a process with SIGQUIT, wherever they are. One that is inside MoltenVK,
// Metal, malloc or the app's own code can hold a lock that the app or another process needs (seen on
// the phone: _os_unfair_lock_corruption_abort in the next Metal call). Such a thread goes on until
// it is out of there; the quitter thread sends the signal again until then, QUIT_GRACE_MS at most.
enum code_kind { CODE_WINDOWS, CODE_WAIT, CODE_HOST };
#define QUIT_GRACE_MS 2000
#define MAX_CODE 1024
#define MAX_DEFERRED 512
/// Images outside the dyld shared cache that are not a slot's, and the thin system layer that
/// threads block in. Written by dyld's callbacks (which don't overlap), read by signal handlers.
static struct code_range { _Atomic uintptr_t start, end; enum code_kind kind; } g_code[MAX_CODE];
static atomic_int g_code_count;
static uintptr_t g_cache_start, g_cache_end;    // the dyld shared cache
static struct deferred {
    _Atomic mach_port_t thread;     // 0: free
    uint64_t since;                 // mach time of the first signal
    atomic_int state;               // DEFER_...
} g_deferred[MAX_DEFERRED];
enum { DEFER_NEW, DEFER_PENDING, DEFER_SENT, DEFER_DONE };
static atomic_int g_deferrals;
static atomic_bool g_unlisted;          // a thread got its signal without an entry (no room)
static semaphore_t g_quit_wake;

extern int __pthread_kill(mach_port_t, int);
extern const void *_dyld_get_shared_cache_range(size_t *length);

static void image_added(const struct mach_header *header, intptr_t slide) {
    (void)slide;
    const struct mach_header_64 *mh = (const void *)header;
    Dl_info info;
    if (!dladdr(mh, &info) || !info.dli_fname) return;
    const char *name = info.dli_fname;
    // (platform: os_sync_wait_on_address, which ntdll waits in; the callers decide, as for the others)
    bool wait = strstr(name, "/libsystem_kernel.dylib") || strstr(name, "/libsystem_pthread.dylib")
        || strstr(name, "/libsystem_platform.dylib");
    if (!wait && (uintptr_t)mh >= g_cache_start && (uintptr_t)mh < g_cache_end) return;
    const char *rest = strstr(name, g_slots[0].dir);        // the other slots are below slot 0's folder
    if (rest && rest[strlen(g_slots[0].dir)] == '/') return;
    const struct load_command *lc = (const void *)(mh + 1);
    for (uint32_t c = 0; c < mh->ncmds; c++, lc = (const void *)((const char *)lc + lc->cmdsize)) {
        const struct segment_command_64 *seg = (const void *)lc;
        if (lc->cmd != LC_SEGMENT_64 || strcmp(seg->segname, "__TEXT")) continue;
        int n = atomic_load(&g_code_count), i = 0;
        while (i < n && atomic_load(&g_code[i].end)) i++;       // reuse the place of a removed one
        if (i == MAX_CODE) return;
        g_code[i].kind = wait ? CODE_WAIT : CODE_HOST;
        atomic_store(&g_code[i].start, (uintptr_t)mh);
        atomic_store(&g_code[i].end, (uintptr_t)mh + seg->vmsize);
        if (i == n) atomic_store(&g_code_count, n + 1);
        return;
    }
}

static void image_removed(const struct mach_header *mh, intptr_t slide) {
    (void)slide;
    for (int i = 0; i < atomic_load(&g_code_count); i++)
        if (atomic_load(&g_code[i].start) == (uintptr_t)mh) atomic_store(&g_code[i].end, 0);
}

/// Whose code is at this address: the Windows process's (its slot's libraries, PE and JIT code: in
/// none of the lists), the system layer that threads block in, or anything else.
static enum code_kind code_at(uintptr_t pc) {
    int n = atomic_load(&g_code_count);
    for (int i = 0; i < n; i++)
        if (pc >= atomic_load(&g_code[i].start) && pc < atomic_load(&g_code[i].end)) return g_code[i].kind;
    return pc >= g_cache_start && pc < g_cache_end ? CODE_HOST : CODE_WINDOWS;
}

static uintptr_t strip(uintptr_t p) {       // system libraries sign their return addresses
    register uintptr_t lr __asm__("x30") = p;
    __asm__("hint #7" : "+r"(lr));          // xpaclri
    return lr;
}

/// Is the interrupted code host code, directly or through the system call it waits in?
static bool in_host_code(const ucontext_t *uc) {
    uintptr_t pc = (uintptr_t)__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    enum code_kind kind = code_at(pc);
    if (kind != CODE_WAIT) return kind == CODE_HOST;
    // Who waits? The caller of a system call stub is in lr, the callers of that in the frames.
    kind = code_at(strip((uintptr_t)__darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss)));
    uintptr_t fp = (uintptr_t)__darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss);
    for (int i = 0; kind == CODE_WAIT && i < 16; i++) {
        uintptr_t frame[2];
        vm_size_t got = 0;
        if (!fp || (fp & 7) || vm_read_overwrite(mach_task_self(), fp, sizeof frame, (vm_address_t)frame, &got)) return true;
        kind = code_at(strip(frame[1]));
        if (frame[0] <= fp) break;
        fp = frame[0];
    }
    return kind != CODE_WINDOWS;
}

/// The thread's entry, a new one if it has none; takes over a reference to the port. NULL: no room.
static struct deferred *quit_entry(mach_port_t thread, bool create) {
    for (int i = 0; i < MAX_DEFERRED; i++)
        if (atomic_load(&g_deferred[i].thread) == thread) {
            mach_port_deallocate(mach_task_self(), thread);     // the entry has a reference already
            return &g_deferred[i];
        }
    for (int i = 0; create && i < MAX_DEFERRED; i++) {
        mach_port_t none = MACH_PORT_NULL;
        if (!atomic_compare_exchange_strong(&g_deferred[i].thread, &none, thread)) continue;
        g_deferred[i].since = mach_absolute_time();
        return &g_deferred[i];
    }
    mach_port_deallocate(mach_task_self(), thread);
    return NULL;
}

/// The server ends a thread (server/mach.c, on the server's thread): the quitter sends the signals.
EXPORT int winios_mp_quit_thread(mach_port_t thread) {
    if (mach_port_mod_refs(mach_task_self(), thread, MACH_PORT_RIGHT_SEND, 1)) { errno = ESRCH; return -1; }
    sigset_t old;
    lock_slots(&old);
    for (int i = 0; i < g_count; i++)
        for (int k = 0; k < g_slots[i].thread_count; k++)
            if (g_slots[i].threads[k] == thread) g_slots[i].quit_at = mach_absolute_time();
    unlock_slots(&old);
    struct deferred *d = quit_entry(thread, true);
    if (!d) { atomic_store(&g_unlisted, true); return __pthread_kill(thread, SIGQUIT); }
    atomic_store(&d->state, DEFER_PENDING);
    semaphore_signal(g_quit_wake);
    return 0;
}

/// SIGQUIT handler, thread of a Windows process: true = not now, it will be sent again.
/// Every thread that has to end has an entry. With a debugger attached a signal can arrive at another
/// thread than the one it was sent to (docs/m5/suspend-hang.md): that one must not end, it can belong to
/// another Windows process. The right one gets the signal again from the quitter.
static bool defer_quit(const ucontext_t *uc) {
    bool host = in_host_code(uc), any = atomic_load(&g_unlisted);
    struct deferred *d = quit_entry(mach_thread_self(), host && any);
    if (!d) {
        if (any) return false;
        atomic_fetch_add(&g_strays, 1);
        return true;
    }
    if (!host || mach_absolute_time() - d->since > g_quit_grace) { atomic_store(&d->state, DEFER_DONE); return false; }
    atomic_store(&d->state, DEFER_PENDING);
    atomic_fetch_add(&g_deferrals, 1);
    semaphore_signal(g_quit_wake);
    return true;
}

/// Sends SIGQUIT to the threads that have to end, until each has taken it.
static void *quitter(void *arg) {
    (void)arg;
    pthread_setname_np("wine-quitter");
    for (;;) {
        semaphore_wait(g_quit_wake);
        // A frame is over in 10 to 30 ms. With a debugger attached every signal is a round trip to it.
        for (int left = 1, waited = 0, step; left; waited += step) {
            step = !waited ? 0 : waited < 50 ? 5 : 25;
            usleep((useconds_t)step * 1000);
            if (!waited) waited = 5;
            left = 0;
            for (int i = 0; i < MAX_DEFERRED; i++) {
                struct deferred *d = &g_deferred[i];
                mach_port_t th = atomic_load(&d->thread);
                int pending = DEFER_PENDING;
                if (!th || atomic_load(&d->state) == DEFER_NEW) continue;
                if (atomic_load(&d->state) == DEFER_DONE || !thread_alive(th)) {
                    atomic_store(&d->thread, MACH_PORT_NULL);
                    mach_port_deallocate(mach_task_self(), th);
                    continue;
                }
                left++;
                // SENT for 100 ms: lost on its way through a debugger
                if (atomic_compare_exchange_strong(&d->state, &pending, DEFER_SENT) || (waited >= 50 && waited % 100 == 0)) __pthread_kill(th, SIGQUIT);
            }
        }
        int strays = atomic_exchange(&g_strays, 0);
        if (strays) slog("%d SIGQUIT(s) reached a thread that was not to end: ignored", strays);
    }
    return NULL;
}

static bool start_quitter(void) {
    mach_timebase_info_data_t tb;
    pthread_t th;
    size_t size = 0;
    mach_timebase_info(&tb);
    g_quit_grace = (uint64_t)QUIT_GRACE_MS * 1000000 * tb.denom / tb.numer;
    g_cache_start = (uintptr_t)_dyld_get_shared_cache_range(&size);
    g_cache_end = g_cache_start + size;
    if (semaphore_create(mach_task_self(), &g_quit_wake, SYNC_POLICY_FIFO, 0)) return false;
    _dyld_register_func_for_add_image(image_added);         // at once for those that are loaded
    _dyld_register_func_for_remove_image(image_removed);
    if (pthread_create(&th, NULL, quitter, NULL)) return false;
    pthread_detach(th);
    return true;
}

// ---- end all (the user's End Session) -----------------------------------------------------------
/// Where the threads that are left are, for the log.
static void log_threads_left(const char *when) {
    sigset_t old;
    struct { mach_port_t th; int slot; } list[64];
    int n = 0;
    lock_slots(&old);
    for (int i = 0; i < g_count; i++)
        for (int k = 0; g_slots[i].state != SLOT_FREE && k < g_slots[i].thread_count && n < 64; k++)
            if (thread_alive(g_slots[i].threads[k])) { list[n].th = g_slots[i].threads[k]; list[n++].slot = i; }
    unlock_slots(&old);
    for (int i = 0; i < n; i++) {
        arm_thread_state64_t st;
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
        if (thread_get_state(list[i].th, ARM_THREAD_STATE64, (thread_state_t)&st, &count)) continue;
        char name[64] = "", where[600] = "";
        pthread_t pt = pthread_from_mach_thread_np(list[i].th);
        if (pt) pthread_getname_np(pt, name, sizeof name);
        uintptr_t at = (uintptr_t)__darwin_arm_thread_state64_get_pc(st), fp = (uintptr_t)__darwin_arm_thread_state64_get_fp(st);
        uintptr_t lr = strip((uintptr_t)__darwin_arm_thread_state64_get_lr(st));
        for (int f = 0; f < 10; f++) {
            Dl_info info;
            const char *image = dladdr((void *)at, &info) && info.dli_fname ? strrchr(info.dli_fname, '/') : NULL;
            size_t len = strlen(where);
            if (image) snprintf(where + len, sizeof where - len, " %s:%s+0x%lx", image + 1, info.dli_sname ? info.dli_sname : "?",
                                (unsigned long)(at - (uintptr_t)(info.dli_sname ? info.dli_saddr : info.dli_fbase)));
            else snprintf(where + len, sizeof where - len, " 0x%lx", (unsigned long)at);
            if (!f) { at = lr; continue; }
            uintptr_t frame[2];
            vm_size_t got = 0;
            if (!fp || (fp & 7) || vm_read_overwrite(mach_task_self(), fp, sizeof frame, (vm_address_t)frame, &got)) break;
            at = strip(frame[1]);
            fp = frame[0];
        }
        slog("ending all: %s: slot %d thread 0x%x \"%s\":%s", when, list[i].slot, list[i].th, name, where);
    }
}

int wi_slots_end_all(int (*kill_all)(void)) {
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    if (pthread_mutex_trylock(&once)) return wi_slots_busy();       // already at it
    int waited = 0, busy = wi_slots_busy(), before = atomic_load(&g_deferrals);
    slog("ending all: %d process(es)", busy);
    if (kill_all()) slog("ending all: the server did not answer");
    for (; (busy = wi_slots_busy()) && waited < QUIT_GRACE_MS + 1000; waited += 5) {
        usleep(5000);
    }
    if (busy) log_threads_left("still there");
    slog("ending all: %d process(es) left after %d ms, %d time(s) waited for a thread in system code", busy, waited,
         atomic_load(&g_deferrals) - before);
    pthread_mutex_unlock(&once);
    return busy;
}

// ---- end ---------------------------------------------------------------------------------------
void wi_slots_note_terminated(unsigned int ntstatus) {
    struct slot *s = pthread_getspecific(g_key);
    if (!s || s->result.abnormal) return;
    s->result.abnormal = true;
    s->result.ntstatus = ntstatus;
}

static void *reaper(void *arg) {
    struct slot *s = arg;
    wi_slot_result *r = &s->result;
    int k = index_of(s), waited = 0, alive;
    sigset_t old;

    pthread_setname_np("wine-reaper");
    allow_signals();
    pthread_join(s->thread, NULL);
    // Every thread that ran in the slot must be gone before its memory and code go.
    for (;; waited += 2) {
        lock_slots(&old);
        alive = prune_threads(s);
        unlock_slots(&old);
        if (!alive || waited >= THREADS_GONE_MS) break;
        usleep(2000);
    }
    r->threads_left = alive;
    r->threads_ms = waited;
    if (alive) {
        // Unloading now would crash those threads. The slot is lost for this app run.
        snprintf(r->teardown, sizeof r->teardown, "not done, %d thread(s) still running", alive);
        slog("slot %d: %d thread(s) of the ended process still running after %d ms; the slot stays loaded",
             k, alive, waited);
    } else {
        if (g_host.release) g_host.release(k);
        wine_mp_teardown_fn teardown = (wine_mp_teardown_fn)dlsym(s->ntdll, "__wine_mp_teardown");
        bool ok = teardown && teardown(r->teardown, sizeof r->teardown) == 0;
        if (!ok) strlcpy(r->teardown, teardown ? "refused by ntdll.so" : "no __wine_mp_teardown", sizeof r->teardown);
        slog("slot %d: teardown: %s", k, r->teardown);
        // Once unloaded, the next process's ntdll.so can be loaded at this very address: from here on
        // slot_of_address() must not find this slot for it.
        lock_slots(&old);
        s->base = NULL;
        unlock_slots(&old);
        r->images_left = unload(s);
        if (r->images_left) slot_images(s, true);
        r->clean = ok && !r->images_left;
    }

    wi_slot_result result = *r;
    lock_slots(&old);
    if (!alive) {
        free_argv(s);
        s->ntdll = NULL;
        s->base = s->id = NULL;
        free(s->threads);
        s->threads = NULL;
        s->thread_count = s->thread_room = 0;
    }
    s->state = result.clean ? SLOT_FREE : SLOT_BROKEN;
    int running = 0;
    for (int i = 0; i < g_count; i++)
        running += g_slots[i].state == SLOT_STARTING || g_slots[i].state == SLOT_RUNNING || g_slots[i].state == SLOT_ENDING;
    unlock_slots(&old);

    char how[64];
    if (result.abnormal) snprintf(how, sizeof how, "terminated, status 0x%08x", result.ntstatus);
    else snprintf(how, sizeof how, "exit code %d", result.exit_code);
    slog("slot %d (use %d): %s ended: %s; threads gone after %d ms, %s; %d still running", k, result.use,
         result.program, how, result.threads_ms,
         result.clean ? "all slot libraries unloaded" : "NOT CLEAN, the slot can't be used again", running);
    if (g_host.ended) g_host.ended(&result, running);
    return NULL;
}

/// A Windows process has ended; the calling thread ends when this returns.
EXPORT void winios_mp_process_exit(int status) {
    struct slot *s = pthread_getspecific(g_key);
    if (!s) return;             // ntdll then ends its thread; can't happen on a thread of ours
    pthread_t th;
    pthread_attr_t attr;
    sigset_t old;
    if (g_host.ending) g_host.ending(index_of(s));
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    lock_slots(&old);
    s->result.exit_code = status;
    s->state = SLOT_ENDING;
    int rc = pthread_create(&th, &attr, reaper, s);
    unlock_slots(&old);
    pthread_attr_destroy(&attr);
    if (rc) slog("slot %d: no reaper thread: %s", index_of(s), strerror(rc));
}
