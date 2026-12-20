/*
 * In-process wineserver test harness (macOS host).
 *
 * Starts the wineserver as a thread of this process with wineserver_thread_start() and
 * then plays the part of ntdll: it performs the same client handshake that
 * server_init_process() / server_init_process_done() do, over the returned socket, and
 * exercises a few server features that matter for the in-process design.
 *
 * Usage: harness <wine-source-dir/nls> [prefix-dir]
 */

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>
#include <execinfo.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "wine/server.h"

#include "wineserver_inproc.h"

static int failures;

#define CHECK(cond, ...) do { \
    if (cond) { printf( "  ok    " ); printf( __VA_ARGS__ ); printf( "\n" ); } \
    else { printf( "  FAIL  " ); printf( __VA_ARGS__ ); printf( "  [%s:%d]\n", __FILE__, __LINE__ ); failures++; } \
    fflush( stdout ); } while (0)

#define CURRENT_PROCESS ((obj_handle_t)~0u)

/* per-"process" client state, i.e. what ntdll keeps in its globals and thread_data */
struct client
{
    const char  *name;
    int          socket;        /* fd_socket */
    int          request_fd;
    int          reply_fd;
    int          wait_fd[2];
    unsigned int pid;
    unsigned int tid;
    mach_port_t  message_port;
    pthread_t    thread;
};

static __thread struct client *current_client;

/* ---- the client side of the protocol, as in dlls/ntdll/unix/server.c ---- */

unsigned int CDECL wine_server_call( void *req_ptr )
{
    struct __server_request_info * const req = req_ptr;
    struct client *c = current_client;
    struct iovec vec[__SERVER_MAX_DATA + 1];
    unsigned int i;
    ssize_t ret, to_write = sizeof(req->u.req) + req->u.req.request_header.request_size;
    char *ptr;
    size_t size;

    vec[0].iov_base = (void *)&req->u.req;
    vec[0].iov_len = sizeof(req->u.req);
    for (i = 0; i < req->data_count; i++)
    {
        vec[i + 1].iov_base = (void *)req->data[i].ptr;
        vec[i + 1].iov_len = req->data[i].size;
    }
    if ((ret = writev( c->request_fd, vec, i + 1 )) != to_write)
    {
        fprintf( stderr, "%s: request write failed: %zd %s\n", c->name, ret, strerror( errno ));
        exit( 1 );
    }

    for (ptr = (char *)&req->u.reply, size = sizeof(req->u.reply); size; ptr += ret, size -= ret)
        if ((ret = read( c->reply_fd, ptr, size )) <= 0) goto read_failed;
    for (ptr = req->reply_data, size = req->u.reply.reply_header.reply_size; size; ptr += ret, size -= ret)
        if ((ret = read( c->reply_fd, ptr, size )) <= 0) goto read_failed;
    return req->u.reply.reply_header.error;

read_failed:
    fprintf( stderr, "%s: reply read failed: %zd %s\n", c->name, ret, strerror( errno ));
    exit( 1 );
}

static void send_fd( struct client *c, int fd )
{
    struct send_fd data = { .tid = c->tid, .fd = fd };
    char cmsg_buffer[CMSG_SPACE(sizeof(int))];
    struct iovec vec = { &data, sizeof(data) };
    struct msghdr msghdr = { .msg_iov = &vec, .msg_iovlen = 1,
                             .msg_control = cmsg_buffer, .msg_controllen = sizeof(cmsg_buffer) };
    struct cmsghdr *cmsg = CMSG_FIRSTHDR( &msghdr );

    cmsg->cmsg_len   = CMSG_LEN( sizeof(fd) );
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type  = SCM_RIGHTS;
    memcpy( CMSG_DATA(cmsg), &fd, sizeof(fd) );
    if (sendmsg( c->socket, &msghdr, 0 ) != sizeof(data))
    {
        perror( "sendmsg" );
        exit( 1 );
    }
}

static int receive_fd( struct client *c, obj_handle_t *handle )
{
    char cmsg_buffer[256];
    struct iovec vec = { handle, sizeof(*handle) };
    struct msghdr msghdr = { .msg_iov = &vec, .msg_iovlen = 1,
                             .msg_control = cmsg_buffer, .msg_controllen = sizeof(cmsg_buffer) };
    struct cmsghdr *cmsg;
    int fd = -1;

    if (recvmsg( c->socket, &msghdr, 0 ) <= 0) return -1;
    for (cmsg = CMSG_FIRSTHDR( &msghdr ); cmsg; cmsg = CMSG_NXTHDR( &msghdr, cmsg ))
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS)
            memcpy( &fd, CMSG_DATA(cmsg), sizeof(fd) );
    return fd;
}

/* as ntdll's send_mach_port(), with the in-process port name instead of a bootstrap lookup */
static kern_return_t send_mach_port( struct client *c, mach_port_t port, obj_handle_t handle )
{
    struct
    {
        mach_msg_header_t header;
        obj_handle_t      handle;
        unsigned int      tid;
    } msg;

    msg.header.msgh_bits        = MACH_MSGH_BITS_SET_PORTS( MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_COPY_SEND, 0 );
    msg.header.msgh_size        = sizeof(msg);
    msg.header.msgh_remote_port = wineserver_inproc_mach_port();
    msg.header.msgh_local_port  = port;
    msg.header.msgh_voucher_port = 0;
    msg.header.msgh_id          = 0;
    msg.handle = handle;
    msg.tid    = c->tid;
    return mach_msg_send( &msg.header );
}

/* the handshake of server_init_process() + server_init_process_done() */
static int client_init( struct client *c, int socket )
{
    obj_handle_t version;
    unsigned short machines[8];
    int reply_pipe[2], ret;
    static char fake_teb[4096], fake_peb[4096];

    current_client = c;
    c->socket = socket;

    /* receive the first thread request fd on the main socket */
    c->request_fd = receive_fd( c, &version );
    CHECK( c->request_fd != -1, "%s: received request fd %d", c->name, c->request_fd );
    CHECK( version == SERVER_PROTOCOL_VERSION, "%s: protocol version %u (expected %u)",
           c->name, version, SERVER_PROTOCOL_VERSION );
    if (c->request_fd == -1 || version != SERVER_PROTOCOL_VERSION) return -1;

    /* init_thread_pipe() */
    if (pipe( reply_pipe ) == -1 || pipe( c->wait_fd ) == -1) return -1;
    send_fd( c, reply_pipe[1] );
    send_fd( c, c->wait_fd[1] );
    c->reply_fd = reply_pipe[0];

    SERVER_START_REQ( init_first_thread )
    {
        req->unix_pid    = getpid();
        req->unix_tid    = mach_thread_self();
        req->reply_fd    = reply_pipe[1];
        req->wait_fd     = c->wait_fd[1];
        req->debug_level = 0;
        req->page_size   = getpagesize();
        wine_server_set_reply( req, machines, sizeof(machines) );
        if (!(ret = wine_server_call( req )))
        {
            c->pid = reply->pid;
            c->tid = reply->tid;
            CHECK( wine_server_reply_size( reply ) >= sizeof(machines[0]),
                   "%s: init_first_thread: pid %04x tid %04x, native machine %04x",
                   c->name, c->pid, c->tid, machines[0] );
        }
    }
    SERVER_END_REQ;
    close( reply_pipe[1] );
    CHECK( !ret, "%s: init_first_thread status %#x", c->name, ret );
    if (ret) return -1;

    /* init_wineserver_port(): send our task port and a message port */
    if (mach_port_allocate( mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &c->message_port ) ||
        mach_port_insert_right( mach_task_self(), c->message_port, c->message_port, MACH_MSG_TYPE_MAKE_SEND ))
        return -1;
    /* never the task port: it is immovable on iOS and sending it kills the process;
     * the in-process server uses mach_task_self() itself */
    ret = send_mach_port( c, c->message_port, 2 );
    CHECK( !ret, "%s: sent message port to server port %u (no task port)", c->name,
           wineserver_inproc_mach_port() );

    SERVER_START_REQ( init_process_done )
    {
        req->teb = wine_server_client_ptr( fake_teb );
        req->peb = wine_server_client_ptr( fake_peb );
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    CHECK( !ret, "%s: init_process_done status %#x", c->name, ret );
    return ret ? -1 : 0;
}

/* ---- signal bookkeeping: we play ntdll, which owns the process signal handlers ---- */

static volatile sig_atomic_t sigquit_count;
static volatile sig_atomic_t sigquit_on_b;
static pthread_t thread_b;

static void sigquit_handler( int sig )
{
    sigquit_count++;
    if (pthread_equal( pthread_self(), thread_b )) sigquit_on_b = 1;
}

static const int watched_signals[] = { SIGCHLD, SIGINT, SIGTERM, SIGQUIT, SIGHUP, SIGIO, SIGALRM,
                                       SIGXFSZ, SIGUSR1, SIGUSR2, SIGPIPE, SIGSEGV };
static struct sigaction saved_actions[sizeof(watched_signals) / sizeof(watched_signals[0])];

static void save_signals(void)
{
    for (unsigned int i = 0; i < sizeof(watched_signals) / sizeof(watched_signals[0]); i++)
        sigaction( watched_signals[i], NULL, &saved_actions[i] );
}

static int signals_unchanged(void)
{
    struct sigaction sa;
    int ok = 1;

    for (unsigned int i = 0; i < sizeof(watched_signals) / sizeof(watched_signals[0]); i++)
    {
        sigaction( watched_signals[i], NULL, &sa );
        if (sa.sa_handler != saved_actions[i].sa_handler || sa.sa_flags != saved_actions[i].sa_flags)
        {
            printf( "        signal %d handler changed\n", watched_signals[i] );
            ok = 0;
        }
    }
    return ok;
}

/* ---- a second Windows process, on its own thread ---- */

static struct client client_b = { .name = "process B" };
static volatile int b_ready, b_done;

static void *process_b_thread( void *arg )
{
    int fd = (int)(intptr_t)arg;
    sigset_t set;

    sigemptyset( &set );
    sigaddset( &set, SIGQUIT );
    pthread_sigmask( SIG_UNBLOCK, &set, NULL );

    if (client_init( &client_b, fd )) b_ready = -1;
    else b_ready = 1;
    /* idle like a Windows thread running user code, until the server kills us */
    for (int i = 0; i < 500 && !sigquit_on_b; i++) usleep( 10000 );
    b_done = 1;
    return NULL;
}

static WCHAR *to_wstr( const char *s, data_size_t *len )
{
    size_t n = strlen( s );
    WCHAR *w = malloc( (n + 1) * sizeof(WCHAR) );
    for (size_t i = 0; i <= n; i++) w[i] = (unsigned char)s[i];
    *len = n * sizeof(WCHAR);
    return w;
}

static void sigabrt_handler( int sig )
{
    void *frames[64];
    int n = backtrace( frames, 64 );
    static const char msg[] = "harness: SIGABRT, backtrace:\n";
    write( 2, msg, sizeof(msg) - 1 );
    backtrace_symbols_fd( frames, n, 2 );
    signal( SIGABRT, SIG_DFL );
    abort();
}

static void on_server_exit( int status, const char *message, void *context )
{
    printf( "  [on_exit callback: status %d%s%s]\n", status, message ? ", " : "", message ? message : "" );
}

int main( int argc, char *argv[] )
{
    static struct client client_a = { .name = "process A" };
    struct wineserver_inproc_options opts = { .size = sizeof(opts) };
    char cwd_before[PATH_MAX], cwd_after[PATH_MAX], prefix[PATH_MAX], path[PATH_MAX + 64];
    const char *debug = getenv( "INPROC_DEBUG" );
    struct sigaction sa;
    unsigned int ret;
    int fd, status;
    obj_handle_t event = 0, hkey = 0, hproc_b = 0;

    setvbuf( stdout, NULL, _IOLBF, 0 );
    if (argc < 2)
    {
        fprintf( stderr, "usage: %s <nls-dir> [prefix-dir]\n", argv[0] );
        return 2;
    }

    if (argc > 2) snprintf( prefix, sizeof(prefix), "%s", argv[2] );
    else
    {
        snprintf( prefix, sizeof(prefix), "%s/inproc-prefix-XXXXXX", getenv( "TMPDIR" ) ? getenv( "TMPDIR" ) : "/tmp" );
        if (!mkdtemp( prefix )) { perror( "mkdtemp" ); return 2; }
    }
    mkdir( prefix, 0755 );
    snprintf( path, sizeof(path), "%s/drive_c", prefix );
    mkdir( path, 0755 );

    /* we are "ntdll": install a SIGQUIT handler like signal_init_process() does */
    memset( &sa, 0, sizeof(sa) );
    sa.sa_handler = sigquit_handler;
    sigaction( SIGQUIT, &sa, NULL );
    signal( SIGABRT, sigabrt_handler );

    getcwd( cwd_before, sizeof(cwd_before) );
    save_signals();

    printf( "== start the server thread (prefix %s, host pid %d)\n", prefix, getpid() );
    opts.nls_dir = argv[1];
    opts.debug_level = debug ? atoi( debug ) : 0;
    opts.on_exit = on_server_exit;
    status = wineserver_thread_start( &fd, prefix, &opts );
    CHECK( !status, "wineserver_thread_start() = %d, client fd %d", status, fd );
    if (status) return 1;
    CHECK( wineserver_inproc_mach_port() != 0, "server mach port %u", wineserver_inproc_mach_port() );
    CHECK( !wineserver_inproc_setenv( fd ) && getenv( "WINESERVERSOCKET" ) && getenv( "WINEINPROCSERVER" ),
           "wineserver_inproc_setenv(): WINESERVERSOCKET=%s WINESERVERMACHPORT=%s",
           getenv( "WINESERVERSOCKET" ), getenv( "WINESERVERMACHPORT" ));
    getcwd( cwd_after, sizeof(cwd_after) );
    CHECK( !strcmp( cwd_before, cwd_after ), "process cwd unchanged (%s)", cwd_after );
    CHECK( signals_unchanged(), "no process signal disposition changed by the server" );
    snprintf( path, sizeof(path), "%s/.wineserver", prefix );
    CHECK( !access( path, F_OK ), "server dir created inside the prefix (%s)", path );

    printf( "== process A: client handshake (as ntdll server_init_process)\n" );
    if (client_init( &client_a, fd )) return 1;

    printf( "== process A: requests\n" );
    SERVER_START_REQ( get_process_info )
    {
        req->handle = CURRENT_PROCESS;
        ret = wine_server_call( req );
        CHECK( !ret && reply->pid == client_a.pid, "get_process_info: pid %04x, status %#x", reply->pid, ret );
    }
    SERVER_END_REQ;

    {
        /* memory access through the task port that the client sent (= mach_task_self()) */
        static char secret[32] = "read by the server";
        static char target[32] = "original";
        char buffer[32] = { 0 };
        data_size_t written = 0;

        SERVER_START_REQ( read_process_memory )
        {
            req->handle = CURRENT_PROCESS;
            req->addr   = wine_server_client_ptr( secret );
            wine_server_set_reply( req, buffer, sizeof(buffer) );
            ret = wine_server_call( req );
        }
        SERVER_END_REQ;
        CHECK( !ret && !strcmp( buffer, secret ), "read_process_memory via task port: \"%s\" (status %#x)",
               buffer, ret );

        SERVER_START_REQ( write_process_memory )
        {
            req->handle = CURRENT_PROCESS;
            req->addr   = wine_server_client_ptr( target );
            wine_server_add_data( req, "written by server", 18 );
            ret = wine_server_call( req );
            written = reply->written;
        }
        SERVER_END_REQ;
        CHECK( !ret && written == 18 && !strcmp( target, "written by server" ),
               "write_process_memory via task port: \"%s\" (status %#x)", target, ret );
    }

    SERVER_START_REQ( create_event )
    {
        req->access = EVENT_ALL_ACCESS;
        req->manual_reset = 1;
        req->initial_state = 0;
        ret = wine_server_call( req );
        event = reply->handle;
    }
    SERVER_END_REQ;
    CHECK( !ret && event, "create_event: handle %#x", event );
    SERVER_START_REQ( event_op )
    {
        req->handle = event;
        req->op = SET_EVENT;
        ret = wine_server_call( req );
        CHECK( !ret && reply->state == 0, "event_op(SET_EVENT): previous state %d", reply->state );
    }
    SERVER_END_REQ;
    SERVER_START_REQ( event_op )
    {
        req->handle = event;
        req->op = RESET_EVENT;
        ret = wine_server_call( req );
        CHECK( !ret && reply->state == 1, "event_op(RESET_EVENT): previous state %d", reply->state );
    }
    SERVER_END_REQ;
    SERVER_START_REQ( close_handle )
    {
        req->handle = event;
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    CHECK( !ret, "close_handle" );

    {
        /* registry: written through config_dir_fd, checked on disk after the stop */
        struct object_attributes objattr = { 0 };
        data_size_t name_len, value_len, data_len;
        WCHAR *name = to_wstr( "\\Registry\\Machine\\WiniOSInprocTest", &name_len );
        WCHAR *value = to_wstr( "Greeting", &value_len );
        WCHAR *data = to_wstr( "hello from the in-process server", &data_len );
        WCHAR result[64] = { 0 };

        objattr.attributes = OBJ_CASE_INSENSITIVE;
        objattr.name_len = name_len;
        SERVER_START_REQ( create_key )
        {
            req->access = KEY_ALL_ACCESS;
            req->options = 0;
            wine_server_add_data( req, &objattr, sizeof(objattr) );
            wine_server_add_data( req, name, name_len );
            ret = wine_server_call( req );
            hkey = reply->hkey;
        }
        SERVER_END_REQ;
        CHECK( !ret && hkey, "create_key HKLM\\WiniOSInprocTest: handle %#x status %#x", hkey, ret );

        SERVER_START_REQ( set_key_value )
        {
            req->hkey = hkey;
            req->type = REG_SZ;
            req->namelen = value_len;
            wine_server_add_data( req, value, value_len );
            wine_server_add_data( req, data, data_len + sizeof(WCHAR) );
            ret = wine_server_call( req );
        }
        SERVER_END_REQ;
        CHECK( !ret, "set_key_value Greeting: status %#x", ret );

        SERVER_START_REQ( get_key_value )
        {
            req->hkey = hkey;
            wine_server_add_data( req, value, value_len );
            wine_server_set_reply( req, result, sizeof(result) - sizeof(WCHAR) );
            ret = wine_server_call( req );
        }
        SERVER_END_REQ;
        CHECK( !ret && !memcmp( result, data, data_len ), "get_key_value Greeting matches: status %#x", ret );
        free( name );
        free( value );
        free( data );
    }

    printf( "== process B: second client from wineserver_inproc_new_client(), on another thread\n" );
    {
        int fd_b;
        status = wineserver_inproc_new_client( &fd_b );
        CHECK( !status, "wineserver_inproc_new_client() = %d, fd %d", status, fd_b );
        pthread_create( &thread_b, NULL, process_b_thread, (void *)(intptr_t)fd_b );
        while (!b_ready) usleep( 1000 );
        CHECK( b_ready == 1 && client_b.pid != client_a.pid, "process B initialized (pid %04x)", client_b.pid );
    }

    printf( "== process A terminates process B (server signals B's thread, never the unix pid)\n" );
    SERVER_START_REQ( open_process )
    {
        req->pid = client_b.pid;
        req->access = PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION;
        req->attributes = 0;
        ret = wine_server_call( req );
        hproc_b = reply->handle;
    }
    SERVER_END_REQ;
    CHECK( !ret && hproc_b, "open_process(B): handle %#x", hproc_b );
    SERVER_START_REQ( terminate_process )
    {
        req->handle = hproc_b;
        req->exit_code = 42;
        ret = wine_server_call( req );
        CHECK( !ret && !reply->self, "terminate_process(B, 42): status %#x self %d", ret, reply->self );
    }
    SERVER_END_REQ;
    while (!b_done) usleep( 1000 );
    CHECK( sigquit_on_b, "SIGQUIT delivered to process B's thread only (count %d)", (int)sigquit_count );
    pthread_join( thread_b, NULL );

    /* upstream would now poll kill(unix_pid, 0) and SIGKILL the unix process after ~0.5s */
    sleep( 2 );
    CHECK( 1, "host process still alive 2s after process B died (no kill() of our own pid)" );
    SERVER_START_REQ( get_process_info )
    {
        req->handle = hproc_b;
        ret = wine_server_call( req );
        CHECK( !ret && reply->exit_code == 42, "process B exit code %d (status %#x)", reply->exit_code, ret );
    }
    SERVER_END_REQ;

    printf( "== stop the server\n" );
    status = wineserver_thread_stop();
    CHECK( status == 0, "wineserver_thread_stop() = %d", status );
    getcwd( cwd_after, sizeof(cwd_after) );
    CHECK( !strcmp( cwd_before, cwd_after ), "process cwd still unchanged" );
    CHECK( signals_unchanged(), "signal dispositions still unchanged" );
    {
        char line[512];
        int found = 0;
        FILE *f;

        snprintf( path, sizeof(path), "%s/system.reg", prefix );
        if ((f = fopen( path, "r" )))
        {
            while (fgets( line, sizeof(line), f ))
                if (strstr( line, "hello from the in-process server" )) found = 1;
            fclose( f );
        }
        CHECK( found, "registry flushed to %s with the new value", path );
    }
    CHECK( wineserver_inproc_new_client( &fd ) == -1, "new client after stop fails cleanly" );

    printf( "\n%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures );
    return failures ? 1 : 0;
}
