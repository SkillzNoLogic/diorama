/* MP-0 harness launcher (Mac only, docs/m5/multiprocess.md §7 MP-0/MP-1).
 *
 * One unix process, one in-process wineserver thread, one copy of the unix libraries per
 * Windows process ("slot"). This stands in for the iOS app (App/Runtime/wi_wine.c):
 *   - CreateProcess in a Windows process comes back here (winios_mp_spawn, patched ntdll)
 *     and starts the child in a free slot, on a new thread, with __wine_main_inproc()
 *     (server socket and Mach port as arguments, nothing in the environment);
 *   - signals are routed per ntdll copy (winios_mp_sigaction / winios_mp_thread_init), and
 *     chained to the previous handler on threads that belong to no Windows process;
 *   - when a Windows process ends (winios_mp_process_exit) only its thread ends; a reaper
 *     waits until every thread of the process is gone, calls the copy's __wine_mp_teardown()
 *     (unmap its memory, close its unix libraries and fds), dlcloses the slot's ntdll.so and
 *     checks that no image of the slot is left; the slot is then free for the next process;
 *   - when the current top-level program has ended, the next one in the queue starts in the
 *     same run ("a program can end without ending the app; the next one starts").
 * After each teardown it prints one "[mp] mem ..." line (footprint, virtual size, VM regions,
 * open fds, threads, loaded images) that the harness uses for the leak test.
 *
 *   mp0_launch [options] <prefix> <nls dir> <slot dir>...
 *   -p "C:\x.exe[ arg]"  program to run (repeatable: run one after the other)
 *   -c N                 run the whole program list N times
 *   -L                   no host-wide lock around unix cwd changes (shows the race)
 *   -R                   no per-copy signal routing (last sigaction wins: shows the bug)
 *   -T                   no teardown (only dlclose, like the prototype)
 *   -U                   never reuse a slot
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach-o/dyld.h>
#include <malloc/malloc.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/param.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "wineserver_inproc.h"
#include "wi_jit.h"
#include "winios_host.h"

/* ---- executable memory: the app's own code (App/Runtime/wi_jit.c) with a fake debugger, as in
 * tests/jit-pool. On the Mac pages become executable without one; everything else (RW aliases,
 * r-x pages, code cache) is what the phone does. ---- */
uint64_t wi_jit_test_trap( uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2 )
{
    if (cmd == WI_JIT_CMD_PING) return WI_JIT_PING_REPLY;
    if (cmd == WI_JIT_CMD_PRIME_MODE) return WI_JIT_PRIME_MODE_REPLY + a0;
    return a0;
}
bool wi_jit_test_traced(void) { return true; }
bool wi_process_is_debugged(void) { return true; }

static void *h_make_exec( void *a, size_t n ) { return wi_jit_make_executable_at( a, n ); }
static int h_release( void *a ) { return wi_jit_release_alias( a ); }
static void h_flush( void *a, size_t n ) { wi_jit_flush( a, n ); }
static int h_available(void) { return 1; }
static size_t h_page(void) { return WI_JIT_PAGE; }
static int h_alloc( size_t n, size_t al, void **rx, void **rw )
{
    wi_jit_block b = wi_jit_alloc( n, al );
    if (!b.rx) return WINIOS_JIT_NO_MEMORY;
    *rx = b.rx;
    *rw = b.rw;
    return WINIOS_JIT_OK;
}
static void h_free( void *rx, void *rw, size_t n ) { wi_jit_free( (wi_jit_block){ rx, rw, n } ); }
static void h_log( int level, const char *msg ) { if (level <= 1 || getenv( "MP_LOG" )) fprintf( stderr, "ntdll[%d]: %s\n", level, msg ); }
static const struct winios_host_hooks hooks =
{
    .size = sizeof(hooks), .version = WINIOS_HOST_HOOKS_VERSION, .jit_make_executable_at = h_make_exec,
    .jit_release_alias = h_release, .jit_flush = h_flush, .jit_available = h_available, .jit_alloc = h_alloc,
    .jit_free = h_free, .host_page_size = h_page, .log = h_log, .jit_error = wi_jit_error,
};

typedef void (*wine_main_inproc_fn)( int argc, char *argv[], int server_fd, unsigned int server_port );
typedef int (*wine_mp_teardown_fn)( char *report, size_t size );

enum slot_state { SLOT_FREE, SLOT_RUNNING, SLOT_ENDING, SLOT_BROKEN };
struct slot
{
    enum slot_state state;
    const char     *dir;
    void           *handle;   /* dlopen handle of the slot's ntdll.so */
    const void     *base;     /* its image base */
    wine_main_inproc_fn main;
    int             argc;
    char          **argv;
    pthread_t       thread;   /* runs __wine_main_inproc, i.e. the process's first thread */
    int             uses;
    int             toplevel; /* started from the program queue (not by CreateProcess) */
    int             status;   /* unix exit code */
};

#define MAX_SLOTS   32
#define MAX_THREADS 256
static struct slot slots[MAX_SLOTS];
static int nb_slots, live, reuse = 1, teardown = 1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct timespec t0;

static long ms(void)
{
    struct timespec t;
    clock_gettime( CLOCK_MONOTONIC, &t );
    return (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
}
static unsigned int server_port;

static char *programs[64];
static int nb_programs, cycles = 1, next_program, runs_done, first_fd = -1, last_status;

/* ---- signal routing: one handler table per ntdll copy, chosen by the current thread ---- */

struct copy
{
    const void      *id;      /* an address inside the copy (its signal_init_process) */
    struct slot     *slot;
    struct sigaction act[NSIG];
    mach_port_t      threads[MAX_THREADS];  /* every thread that ran in this copy */
    int              nb_threads;
};
static struct copy copies[MAX_SLOTS];
static pthread_key_t copy_key;
static pthread_key_t first_key;  /* slot of a first thread: it can end before it has a copy */
static int routing = 1;
static struct sigaction prev_act[NSIG];  /* what was installed before the router */
static int router_installed[NSIG];

static struct copy *find_copy( const void *id )
{
    if (!id) return NULL;
    for (int i = 0; i < MAX_SLOTS; i++) if (copies[i].id == id) return &copies[i];
    return NULL;
}

static struct slot *slot_of( const void *addr )
{
    Dl_info info;
    if (!dladdr( addr, &info )) return NULL;
    for (int i = 0; i < nb_slots; i++) if (slots[i].base == info.dli_fbase) return &slots[i];
    return NULL;
}

/* lock held */
static struct copy *get_copy( const void *id )
{
    struct copy *c = find_copy( id );
    if (c) return c;
    for (int i = 0; i < MAX_SLOTS; i++)
        if (!copies[i].id)
        {
            c = &copies[i];
            memset( c, 0, sizeof(*c) );
            c->id = id;
            c->slot = slot_of( id );
            return c;
        }
    return NULL;
}

static void master_handler( int sig, siginfo_t *info, void *uc )
{
    struct copy *c = find_copy( pthread_getspecific( copy_key ));

    if (c && c->act[sig].sa_sigaction) { c->act[sig].sa_sigaction( sig, info, uc ); return; }
    /* not a thread of a Windows process (host, server, reaper): chain to what was there */
    if (prev_act[sig].sa_flags & SA_SIGINFO && prev_act[sig].sa_sigaction)
        prev_act[sig].sa_sigaction( sig, info, uc );
    else if (prev_act[sig].sa_handler == SIG_IGN) return;
    else if (prev_act[sig].sa_handler != SIG_DFL && prev_act[sig].sa_handler) prev_act[sig].sa_handler( sig );
    else
    {
        fprintf( stderr, "[mp %5ld] signal %d on a thread of no Windows process: default action\n", ms(), sig );
        signal( sig, SIG_DFL );
        raise( sig );
    }
}

/* called by each ntdll copy's signal_init_process (instead of sigaction) */
int winios_mp_sigaction( void *id, int sig, const struct sigaction *act )
{
    struct copy *c;
    struct sigaction m = *act;
    int ret = 0;

    pthread_mutex_lock( &lock );
    if ((c = get_copy( id ))) c->act[sig] = *act;
    if (!routing)  /* the copies still get tracked, only the handlers are not routed */
    {
        pthread_mutex_unlock( &lock );
        return sigaction( sig, act, NULL );
    }
    m.sa_sigaction = master_handler;
    m.sa_flags |= SA_SIGINFO;
    if (!router_installed[sig])
    {
        ret = sigaction( sig, &m, &prev_act[sig] );
        router_installed[sig] = 1;
    }
    pthread_mutex_unlock( &lock );
    return ret;
}

/* called by each ntdll copy on every new thread (and on its first thread) */
void winios_mp_thread_init( void *id )
{
    struct copy *c;
    mach_port_t self = mach_thread_self();

    pthread_setspecific( copy_key, id );
    pthread_mutex_lock( &lock );
    if ((c = get_copy( id )))
    {
        for (int i = 0; i < c->nb_threads; i++)
            if (c->threads[i] == self) { mach_port_deallocate( mach_task_self(), self ); goto done; }
        if (c->nb_threads < MAX_THREADS) c->threads[c->nb_threads++] = self;
        else mach_port_deallocate( mach_task_self(), self );
    }
    else mach_port_deallocate( mach_task_self(), self );
done:
    pthread_mutex_unlock( &lock );
}

/* ---- the unix current directory is one for all processes: one lock for all copies ---- */

static pthread_mutex_t cwd_lock = PTHREAD_MUTEX_INITIALIZER;
static int cwd_locking = 1;

void winios_mp_cwd_lock( int lock )
{
    if (!cwd_locking) return;
    if (lock) pthread_mutex_lock( &cwd_lock );
    else pthread_mutex_unlock( &cwd_lock );
}

/* ---- measurements ---- */

static void report_mem( const char *what )
{
    task_vm_info_data_t vm;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    thread_act_array_t threads;
    mach_msg_type_number_t nthreads = 0;
    mach_vm_address_t addr = 0;
    mach_vm_size_t size;
    vm_region_basic_info_data_64_t info;
    mach_port_t obj;
    int regions = 0, fds = 0;

    task_info( mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count );
    if (!task_threads( mach_task_self(), &threads, &nthreads ))
    {
        for (unsigned int i = 0; i < nthreads; i++) mach_port_deallocate( mach_task_self(), threads[i] );
        vm_deallocate( mach_task_self(), (vm_address_t)threads, nthreads * sizeof(*threads) );
    }
    for (;;)
    {
        mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
        if (mach_vm_region( mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                            (vm_region_info_t)&info, &n, &obj )) break;
        regions++;
        addr += size;
    }
    for (int fd = 0; fd < 4096; fd++)
    {
        char path[MAXPATHLEN];
        if (fcntl( fd, F_GETFD ) == -1) continue;
        fds++;
        if (getenv( "MP_FD_DEBUG" ))
        {
            struct stat stt;
            struct pollfd pfd = { fd, POLLIN, 0 };
            fstat( fd, &stt );
            poll( &pfd, 1, 0 );
            fprintf( stderr, "[mp %5ld]   fd %d: %s%s %s ino %llu%s\n", ms(), fd, (fcntl( fd, F_GETFL ) & O_ACCMODE) == O_WRONLY ? "w-" : "r-",
                     S_ISSOCK(stt.st_mode) ? "socket" : S_ISFIFO(stt.st_mode) ? "pipe" : "file",
                     fcntl( fd, F_GETPATH, path ) != -1 ? path : "", (unsigned long long)stt.st_ino,
                     pfd.revents & POLLHUP ? " (peer closed)" : "" );
        }
    }
    malloc_statistics_t st = { 0 };
    malloc_zone_statistics( NULL, &st );
    pthread_key_t key = 0;  /* next free pthread key: grows if keys leak (PTHREAD_KEYS_MAX 512) */
    if (!pthread_key_create( &key, NULL )) pthread_key_delete( key );
    fprintf( stderr, "[mp %5ld] mem %s: footprint %llu KB, virtual %llu MB, regions %d, fds %d, threads %u, images %u, malloc %zu KB, key %lu\n", ms(),
             what, (unsigned long long)vm.phys_footprint >> 10, (unsigned long long)vm.virtual_size >> 20,
             regions, fds, nthreads, _dyld_image_count(), st.size_in_use >> 10, (unsigned long)key );
}

static int slot_images( const struct slot *s, int print )
{
    int n = 0;
    size_t len = strlen( s->dir );
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
    {
        const char *name = _dyld_get_image_name( i );
        if (name && !strncmp( name, s->dir, len ) && name[len] == '/')
        {
            n++;
            if (print) fprintf( stderr, "[mp %5ld]   still loaded: %s\n", ms(), name + len + 1 );
        }
    }
    return n;
}

/* ---- processes ---- */

static int start_process( int fd, char **argv, int toplevel );

struct start_args { struct slot *s; int fd; };

static void *proc_thread_fd( void *arg )
{
    struct start_args a = *(struct start_args *)arg;
    free( arg );
    pthread_setspecific( first_key, a.s );
    a.s->main( a.s->argc, a.s->argv, a.fd, server_port );
    fprintf( stderr, "[mp %5ld] __wine_main_inproc returned (slot %d)\n", ms(), (int)(a.s - slots) );
    return NULL;
}

static int thread_alive( mach_port_t th )
{
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    return thread_info( th, THREAD_BASIC_INFO, (thread_info_t)&info, &count ) == KERN_SUCCESS;
}

static void start_next_program(void);

/* signal chaining check: a host handler installed before Wine must still run for signals on
 * threads that belong to no Windows process */
static volatile int host_sig_seen;
static void host_sigusr2( int sig ) { host_sig_seen++; }

/* runs after a process ended: wait until all of its threads are gone, tear the copy down,
 * unload the slot, then start the next program if this was the top-level one */
static void *reaper( void *arg )
{
    struct slot *s = arg;
    struct copy *c = NULL;
    char report[256] = "teardown off";
    int k = (int)(s - slots), n = 0, waited = 0, alive = 0, left, toplevel = s->toplevel;

    pthread_join( s->thread, NULL );
    fprintf( stderr, "[mp %5ld] slot %d: first thread joined\n", ms(), k );
    pthread_mutex_lock( &lock );
    for (int i = 0; i < MAX_SLOTS; i++) if (copies[i].id && copies[i].slot == s) c = &copies[i];
    pthread_mutex_unlock( &lock );
    /* every thread that ran in the copy must be gone before its memory is unmapped */
    for (waited = 0; c && waited < 5000; waited += 2)
    {
        alive = 0;
        for (int i = 0; i < c->nb_threads; i++) alive += thread_alive( c->threads[i] );
        if (!alive) break;
        usleep( 2000 );
    }
    if (alive)
    {
        fprintf( stderr, "[mp %5ld] slot %d: FAIL %d thread(s) of the ended process still alive after 5 s\n", ms(), k, alive );
        s->state = SLOT_BROKEN;
        return NULL;
    }
    pthread_mutex_lock( &lock );
    if (c)
    {
        for (int i = 0; i < c->nb_threads; i++) mach_port_deallocate( mach_task_self(), c->threads[i] );
        memset( c, 0, sizeof(*c) );  /* its signal handlers are gone from the router */
    }
    pthread_mutex_unlock( &lock );
    if (teardown)
    {
        wine_mp_teardown_fn fn = (wine_mp_teardown_fn)dlsym( s->handle, "__wine_mp_teardown" );
        if (!fn) snprintf( report, sizeof(report), "no __wine_mp_teardown in this ntdll.so" );
        else if (fn( report, sizeof(report) )) snprintf( report, sizeof(report), "__wine_mp_teardown refused" );
    }
    fprintf( stderr, "[mp %5ld] slot %d: teardown: %s\n", ms(), k, report );
    {
        /* with the per-slot malloc zone (mp_slot_zone.c): what the process left on the unix heap */
        char zpath[1024];
        void *zh;
        size_t (*in_use)(void);
        snprintf( zpath, sizeof(zpath), "%s/mpzone.dylib", s->dir );
        if ((zh = dlopen( zpath, RTLD_NOLOAD | RTLD_LAZY )))
        {
            if ((in_use = (size_t (*)(void))dlsym( zh, "mp_slot_zone_in_use" )))
                fprintf( stderr, "[mp %5ld] slot %d: unix heap left by the process: %zu KB (freed with the slot's zone)\n",
                         ms(), k, in_use() >> 10 );
            dlclose( zh );
        }
    }
    /* the next copy can be loaded at this very address: slot_of() must not find this slot for it */
    pthread_mutex_lock( &lock );
    s->base = NULL;
    pthread_mutex_unlock( &lock );
    dlclose( s->handle );
    while ((left = slot_images( s, 0 )) && n++ < 16) dlclose( s->handle );
    left = slot_images( s, 0 );
    fprintf( stderr, "[mp %5ld] slot %d: process gone (threads gone after %d ms), %s\n", ms(), k, waited,
             left ? "slot images STILL LOADED:" : "all slot images unloaded" );
    if (left) slot_images( s, 1 );
    report_mem( "after teardown" );
    pthread_mutex_lock( &lock );
    s->state = left ? SLOT_BROKEN : SLOT_FREE;
    s->handle = NULL;
    pthread_mutex_unlock( &lock );
    if (toplevel)
    {
        last_status = s->status;
        start_next_program();
    }
    return NULL;
}

static int start_process( int fd, char **argv, int toplevel )
{
    char path[1024];
    struct slot *s = NULL;
    struct start_args *a;
    pthread_attr_t attr;
    sigset_t empty, old_mask;
    Dl_info info;
    int i, ret = -1;

    pthread_mutex_lock( &lock );
    for (i = 0; i < nb_slots && !s; i++)
        if (slots[i].state == SLOT_FREE && (reuse || !slots[i].uses)) s = &slots[i];
    if (!s) { fprintf( stderr, "[mp %5ld] no free slot\n", ms() ); goto done; }
    snprintf( path, sizeof(path), "%s/dlls/ntdll/ntdll.so", s->dir );
    s->handle = dlopen( path, RTLD_NOW | RTLD_LOCAL );
    if (!s->handle || !(s->main = (wine_main_inproc_fn)dlsym( s->handle, "__wine_main_inproc" )))
    { fprintf( stderr, "[mp %5ld] dlopen %s: %s\n", ms(), path, dlerror() ); goto done; }
    {
        winios_set_host_hooks_fn set = (winios_set_host_hooks_fn)dlsym( s->handle, "__wine_winios_set_host_hooks" );
        int rc = set ? set( &hooks ) : 0;
        if (rc) { fprintf( stderr, "[mp %5ld] __wine_winios_set_host_hooks: %d\n", ms(), rc ); goto done; }
    }
    dladdr( (void *)s->main, &info );
    s->base = info.dli_fbase;
    for (s->argc = 0; argv[s->argc]; s->argc++);
    s->argv = argv;
    s->uses++;
    s->toplevel = toplevel;
    fprintf( stderr, "[mp %5ld] slot %d (use %d): ntdll.so at %p (%s), server fd %d, program %s%s\n", ms(),
             (int)(s - slots), s->uses, s->base, info.dli_fname + strlen( s->dir ) + 1, fd,
             s->argc > 1 ? argv[1] : "?", toplevel ? " (top-level)" : "" );
    s->state = SLOT_RUNNING;
    live++;
    a = malloc( sizeof(*a) );
    a->s = s;
    a->fd = fd;
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 8 << 20 );
    /* a new process starts with no signal blocked, like after exec: the parent's thread
     * (inside NtCreateUserProcess) may have Wine's server signals blocked */
    sigemptyset( &empty );
    pthread_sigmask( SIG_SETMASK, &empty, &old_mask );
    pthread_create( &s->thread, &attr, proc_thread_fd, a );
    pthread_sigmask( SIG_SETMASK, &old_mask, NULL );
    pthread_attr_destroy( &attr );
    ret = 0;
done:
    pthread_mutex_unlock( &lock );
    return ret;
}

/* called by the patched ntdll (process.c spawn_process) on the parent's thread */
int winios_mp_spawn( int fd, char **argv )
{
    /* the argv was allocated by the parent's copy: it must not depend on the parent's
     * slot (its malloc zone goes away with it), so the child gets the launcher's copy */
    int n = 0;
    char **copy;

    while (argv[n]) n++;
    copy = calloc( n + 1, sizeof(*copy) );
    for (int i = 0; i < n; i++) copy[i] = strdup( argv[i] );
    if (start_process( fd, copy, 0 )) return -1;
    free( argv );  /* one block with the strings (build_argv in process.c) */
    return 0;
}

static void start_next_program(void)
{
    int fd;
    char **argv, *prog, *sp;

    if (next_program == nb_programs) { next_program = 0; runs_done++; }
    if (runs_done == cycles || !nb_programs)
    {
        /* let the reapers of other ended processes finish (up to 6 s) */
        for (int t = 0; t < 600; t++)
        {
            int ending = 0;
            for (int i = 0; i < nb_slots; i++) ending += slots[i].state == SLOT_ENDING;
            if (!ending) break;
            usleep( 10000 );
        }
        if (routing)
        {
            pthread_kill( pthread_self(), SIGUSR2 );  /* on a host thread (a reaper) */
            fprintf( stderr, "[mp %5ld] host SIGUSR2 handler on a host thread after Wine's: %s\n", ms(),
                     host_sig_seen ? "called (chained)" : "NOT called" );
        }
        fprintf( stderr, "[mp %5ld] environment: WINESERVERSOCKET %s, WINESERVERMACHPORT %s, WINEINPROCSERVER %s\n", ms(),
                 getenv( "WINESERVERSOCKET" ) ? "SET" : "unset", getenv( "WINESERVERMACHPORT" ) ? "SET" : "unset",
                 getenv( "WINEINPROCSERVER" ) ? "SET" : "unset" );
        fprintf( stderr, "[mp %5ld] program queue done (%d run(s)): exit(%d)\n", ms(), runs_done, last_status );
        if (getenv( "MP_HOLD" )) sleep( atoi( getenv( "MP_HOLD" )));  /* time for leaks(1), vmmap(1) */
        fflush( stdout );
        _exit( last_status );
    }
    prog = strdup( programs[next_program++] );
    argv = calloc( 4, sizeof(char *) );
    argv[0] = "wine";
    argv[1] = prog;
    if ((sp = strstr( prog, ".exe " ))) { sp[4] = 0; argv[2] = sp + 5; }
    if (first_fd != -1) { fd = first_fd; first_fd = -1; }
    else if (wineserver_inproc_new_client( &fd )) { fprintf( stderr, "[mp %5ld] new client failed\n", ms() ); _exit( 1 ); }
    fprintf( stderr, "[mp %5ld] run %d program %d: %s%s%s\n", ms(), runs_done + 1, next_program, argv[1],
             argv[2] ? " " : "", argv[2] ? argv[2] : "" );
    if (start_process( fd, argv, 1 )) _exit( 1 );
}

/* called by the patched ntdll (server.c process_exit_wrapper) when a process ends; the
 * caller then ends its own thread */
void winios_mp_process_exit( int status )
{
    struct copy *c;
    struct slot *s = NULL;
    pthread_t th;
    sigset_t empty, old_mask;

    pthread_mutex_lock( &lock );
    if (getenv( "MP_FD_DEBUG" )) report_mem( "at process exit" );
    if (getenv( "MP_IMAGES" ))  /* for symbolizing leaks(1) stacks after the slot is unloaded */
        for (uint32_t i = 0; i < _dyld_image_count(); i++)
            if (strstr( _dyld_get_image_name( i ), "/slots/slot" ))
                fprintf( stderr, "[mp %5ld] image %p %s\n", ms(), (void *)_dyld_get_image_header( i ),
                         _dyld_get_image_name( i ));
    if ((c = find_copy( pthread_getspecific( copy_key )))) s = c->slot;
    if (!s && pthread_getspecific( copy_key )) s = slot_of( pthread_getspecific( copy_key ));
    if (!s) s = pthread_getspecific( first_key );
    live--;
    fprintf( stderr, "[mp %5ld] slot %d: Windows process ended, unix exit code %d, %d still running\n", ms(),
             s ? (int)(s - slots) : -1, status, live );
    if (!s)
    {
        fprintf( stderr, "[mp %5ld] FAIL: can't tell which slot ended (routing off?): exit(%d)\n", ms(), status );
        _exit( status );
    }
    s->status = status;
    s->state = SLOT_ENDING;
    /* the reaper is a host thread: don't let it inherit the ending Wine thread's mask */
    sigemptyset( &empty );
    pthread_sigmask( SIG_SETMASK, &empty, &old_mask );
    pthread_create( &th, NULL, reaper, s );
    pthread_sigmask( SIG_SETMASK, &old_mask, NULL );
    pthread_detach( th );
    pthread_mutex_unlock( &lock );
}

int main( int argc, char **argv )
{
    struct wineserver_inproc_options opt = { sizeof(opt) };
    int fd, o;

    setvbuf( stdout, NULL, _IONBF, 0 );
    clock_gettime( CLOCK_MONOTONIC, &t0 );
    while ((o = getopt( argc, argv, "p:c:LRTU" )) != -1)
    {
        switch (o)
        {
        case 'p': if (nb_programs < 64) programs[nb_programs++] = optarg; break;
        case 'c': cycles = atoi( optarg ); break;
        case 'L': cwd_locking = 0; break;
        case 'R': routing = 0; break;
        case 'T': teardown = 0; break;
        case 'U': reuse = 0; break;
        default: return 2;
        }
    }
    if (argc - optind < 3 || !nb_programs)
    {
        fprintf( stderr, "usage: mp0_launch [-p prog]... [-c N] [-L] [-R] [-T] [-U] prefix nls slot0 [slot1...]\n" );
        return 2;
    }
    pthread_key_create( &copy_key, NULL );
    pthread_key_create( &first_key, NULL );
    {
        const char *err = wi_jit_init( 32u << 20 );
        if (err) { fprintf( stderr, "wi_jit_init: %s\n", err ); return 1; }
    }
    signal( SIGUSR2, host_sigusr2 );  /* stands in for a handler of the app's own */
    for (int i = optind + 2; i < argc && nb_slots < MAX_SLOTS; i++) slots[nb_slots++].dir = argv[i];
    fprintf( stderr, "[mp %5ld] signal routing per ntdll copy: %s, teardown: %s, slot reuse: %s, %d slots\n", ms(),
             routing ? "on" : "off", teardown ? "on" : "off", reuse ? "on" : "off", nb_slots );
    setenv( "WINEPREFIX", argv[optind], 1 );  /* read-only for every process */
    opt.nls_dir = argv[optind + 1];
    if (wineserver_thread_start( &fd, argv[optind], &opt )) { fprintf( stderr, "[mp %5ld] server start failed\n", ms() ); return 1; }
    server_port = wineserver_inproc_mach_port();
    first_fd = fd;  /* the first program's connection; later ones get a new one each */
    fprintf( stderr, "[mp %5ld] in-process wineserver up, unix pid %d, server port %u\n", ms(), getpid(), server_port );
    report_mem( "baseline" );
    start_next_program();
    for (;;) pause();
}
