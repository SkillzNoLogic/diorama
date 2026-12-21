/* MP prototype launcher (Mac only, docs/m5/multiprocess.md): one unix process, one in-process
 * wineserver thread, and one copy of the unix libraries per Windows process ("slot").
 * Windows processes created with CreateProcess come back here through winios_mp_spawn()
 * (patched NtCreateUserProcess) instead of fork/exec.
 *   mp_launch <prefix> <nls dir> <exe> <slot0 dir> [<slot1 dir> ...]
 * Environment: MP_ARG = one argument for the program, MP_NO_ROUTING=1 = no per-copy signal
 * routing, MP_NO_REUSE=1 = never reuse the slot of an ended process.                         */
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wineserver_inproc.h"

typedef void (*wine_main_fn)( int argc, char *argv[] );

enum slot_state { SLOT_FREE, SLOT_RUNNING, SLOT_ENDING };
struct slot
{
    enum slot_state state;
    const char     *dir;
    void           *handle;   /* dlopen handle of the slot's ntdll.so */
    const void     *base;     /* its image base, identifies the copy */
    wine_main_fn    main;
    int             argc;
    char          **argv;
    pthread_t       thread;   /* runs __wine_main, i.e. the process's first thread */
    int             uses;
};

#define MAX_SLOTS 32
static struct slot slots[MAX_SLOTS];
static int nb_slots, live, reuse = 1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- signal routing: one handler table per ntdll copy, chosen by the current thread ---- */

struct copy { const void *id; struct sigaction act[NSIG]; };
static struct copy copies[MAX_SLOTS];
static pthread_key_t copy_key;
static int routing = 1;

static struct copy *find_copy( const void *id )
{
    if (!id) return NULL;
    for (int i = 0; i < MAX_SLOTS; i++) if (copies[i].id == id) return &copies[i];
    return NULL;
}

static void master_handler( int sig, siginfo_t *info, void *uc )
{
    struct copy *c = find_copy( pthread_getspecific( copy_key ));
    if (!c)  /* not a thread of a Windows process: the prototype takes the first copy */
        for (int i = 0; i < MAX_SLOTS && !c; i++) if (copies[i].id) c = &copies[i];
    if (c) c->act[sig].sa_sigaction( sig, info, uc );
}

/* called by each ntdll copy's signal_init_process (instead of sigaction) */
int winios_mp_sigaction( void *id, int sig, const struct sigaction *act )
{
    struct copy *c;
    struct sigaction m = *act;

    if (!routing) return sigaction( sig, act, NULL );
    pthread_mutex_lock( &lock );
    if (!(c = find_copy( id ))) for (int i = 0; i < MAX_SLOTS; i++) if (!copies[i].id) { c = &copies[i]; c->id = id; break; }
    c->act[sig] = *act;
    pthread_mutex_unlock( &lock );
    m.sa_sigaction = master_handler;
    return sigaction( sig, &m, NULL );
}

/* called by each ntdll copy on every new thread */
void winios_mp_thread_init( void *id )
{
    pthread_setspecific( copy_key, id );
}

/* ---- processes ---- */

static void *proc_thread( void *arg )
{
    struct slot *s = arg;
    s->main( s->argc, s->argv );
    fprintf( stderr, "[mp] __wine_main returned (slot %d)\n", (int)(s - slots) );
    return NULL;
}

static int image_loaded( const void *base )
{
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (_dyld_get_image_header( i ) == base) return 1;
    return 0;
}

/* runs after a process ended: wait for its first thread, forget its signal handlers and
 * unload the slot's ntdll.so, so that the next process gets fresh globals in that slot.
 * (The prototype does NOT unmap the ended process's memory: that is MP-1's teardown.) */
static void *reaper( void *arg )
{
    struct slot *s = arg;
    int n = 0;

    pthread_join( s->thread, NULL );
    pthread_mutex_lock( &lock );
    struct copy *c = NULL;  /* copy id = an address inside that copy's image */
    for (int i = 0; i < MAX_SLOTS; i++)
    {
        Dl_info info;
        if (copies[i].id && dladdr( copies[i].id, &info ) && info.dli_fbase == s->base) c = &copies[i];
    }
    if (c) memset( c, 0, sizeof(*c) );
    while (image_loaded( s->base ) && n++ < 16) dlclose( s->handle );
    fprintf( stderr, "[mp] slot %d: process gone, ntdll.so %s after %d dlclose\n", (int)(s - slots),
             image_loaded( s->base ) ? "STILL LOADED" : "unloaded", n );
    s->state = image_loaded( s->base ) ? SLOT_ENDING : SLOT_FREE;
    pthread_mutex_unlock( &lock );
    return NULL;
}

static int start_process( int fd, char **argv )
{
    char path[1024];
    struct slot *s = NULL;
    pthread_attr_t attr;
    Dl_info info;
    int i, ret = -1;

    pthread_mutex_lock( &lock );
    for (i = 0; i < nb_slots && !s; i++)
        if (slots[i].state == SLOT_FREE && (reuse || !slots[i].uses)) s = &slots[i];
    if (!s) { fprintf( stderr, "[mp] no free slot\n" ); goto done; }
    snprintf( path, sizeof(path), "%s/dlls/ntdll/ntdll.so", s->dir );
    s->handle = dlopen( path, RTLD_NOW | RTLD_LOCAL );
    if (!s->handle || !(s->main = (wine_main_fn)dlsym( s->handle, "__wine_main" )))
    { fprintf( stderr, "[mp] dlopen %s: %s\n", path, dlerror() ); goto done; }
    dladdr( (void *)s->main, &info );
    s->base = info.dli_fbase;
    for (s->argc = 0; argv[s->argc]; s->argc++);
    s->argv = argv;
    s->uses++;
    fprintf( stderr, "[mp] slot %d (use %d): ntdll.so image at %p, server fd %d, program %s\n",
             (int)(s - slots), s->uses, s->base, fd, s->argc > 1 ? argv[1] : "?" );
    /* the new ntdll reads WINESERVERSOCKET and unsets it (prototype: env, see §2.2) */
    wineserver_inproc_setenv( fd );
    s->state = SLOT_RUNNING;
    live++;
    pthread_attr_init( &attr );
    pthread_attr_setstacksize( &attr, 8 << 20 );
    pthread_create( &s->thread, &attr, proc_thread, s );
    for (i = 0; i < 10000 && getenv( "WINESERVERSOCKET" ); i++) usleep( 1000 );
    ret = 0;
done:
    pthread_mutex_unlock( &lock );
    return ret;
}

/* called by the patched ntdll (process.c spawn_process) on the parent's thread */
int winios_mp_spawn( int fd, char **argv )
{
    fprintf( stderr, "[mp] CreateProcess from a Windows process -> new slot\n" );
    return start_process( fd, argv );
}

/* called by the patched ntdll (server.c process_exit_wrapper) when a process ends; the
 * caller then ends its own thread */
void winios_mp_process_exit( int status )
{
    Dl_info info;
    struct slot *s = NULL;
    pthread_t th;

    pthread_mutex_lock( &lock );
    if (dladdr( pthread_getspecific( copy_key ), &info ))
        for (int i = 0; i < nb_slots; i++) if (slots[i].base == info.dli_fbase) s = &slots[i];
    live--;
    fprintf( stderr, "[mp] slot %d: Windows process ended, unix exit code %d, %d still running\n",
             s ? (int)(s - slots) : -1, status, live );
    if (!live)
    {
        fprintf( stderr, "[mp] last Windows process ended: exit(%d)\n", status );
        fflush( stdout );
        _exit( status );
    }
    if (s && routing)  /* routing gives us the copy of the current thread */
    {
        s->state = SLOT_ENDING;
        pthread_create( &th, NULL, reaper, s );
        pthread_detach( th );
    }
    pthread_mutex_unlock( &lock );
}

int main( int argc, char **argv )
{
    struct wineserver_inproc_options opt = { sizeof(opt) };
    int fd;

    if (argc < 5) { fprintf( stderr, "usage: mp_launch prefix nls exe slot0 [slot1...]\n" ); return 2; }
    setvbuf( stdout, NULL, _IONBF, 0 );
    pthread_key_create( &copy_key, NULL );
    if (getenv( "MP_NO_ROUTING" )) routing = 0;
    if (getenv( "MP_NO_REUSE" )) reuse = 0;
    fprintf( stderr, "[mp] signal routing per ntdll copy: %s, slot reuse: %s\n",
             routing ? "on" : "off", reuse && routing ? "on" : "off" );
    for (int i = 4; i < argc && nb_slots < MAX_SLOTS; i++) slots[nb_slots++].dir = argv[i];
    setenv( "WINEPREFIX", argv[1], 1 );
    opt.nls_dir = argv[2];
    if (wineserver_thread_start( &fd, argv[1], &opt )) { fprintf( stderr, "[mp] server start failed\n" ); return 1; }
    fprintf( stderr, "[mp] in-process wineserver up, unix pid %d\n", getpid() );
    char **wargv = calloc( 4, sizeof(char *) );
    wargv[0] = "wine"; wargv[1] = argv[3]; wargv[2] = getenv( "MP_ARG" );
    if (start_process( fd, wargv )) return 1;
    for (;;) pause();
}
