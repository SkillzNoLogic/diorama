// Slots: several Windows processes in one Unix process. See wi_slots.h; the Mac harness that
// this follows is tests/mp0/mp0_launch.c, the test of this file is tests/mp-app.
#include "wi_slots.h"
#include "wi_lock.h"

#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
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

typedef enum { SLOT_FREE, SLOT_STARTING, SLOT_RUNNING, SLOT_ENDING, SLOT_BROKEN } slot_state;

struct slot {
    slot_state state;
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

int wi_slots_init(const char *unix_dir, int count, const wi_slots_host *host) {
    if (g_count) return 0;
    if (count < 2 || count > MAX_SLOTS) { snprintf(g_error, sizeof g_error, "%d slots", count); return -1; }
    if (pthread_key_create(&g_key, NULL)) { snprintf(g_error, sizeof g_error, "no thread key"); return -1; }
    for (int i = 0; i < count; i++) slot_dir(g_slots[i].dir, sizeof g_slots[i].dir, unix_dir, i);
    g_host = *host;
    g_count = count;
    return 0;
}

void wi_slots_set_server_port(unsigned int port) { g_server_port = port; }

// ---- signals: one table of handlers per ntdll.so, chosen by the current thread --------------
static void router(int sig, siginfo_t *info, void *uc) {
    struct slot *s = pthread_getspecific(g_key);
    if (s && s->act[sig].sa_sigaction) { s->act[sig].sa_sigaction(sig, info, uc); return; }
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
            ending |= g_slots[i].state == SLOT_ENDING;
        }
        if (s) s->state = SLOT_STARTING;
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
