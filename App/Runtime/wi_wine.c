// Wine launcher: in-process wineserver + ntdll __wine_main on a dedicated thread.
// See wi_wine.h and docs/m2/first-device-run.md.
#include "wi_wine.h"
#include "wi_jit.h"
#include "wi_jit_plan.h"
#include "wi_signed.h"
#include "wi_display.h"
#include "wi_slots.h"
#include "wi_mem.h"
#include "wi_stacks.h"
#include <dirent.h>
#include <time.h>
#include "winios_host.h"

#include <copyfile.h>
#include <crt_externs.h>
#include <removefile.h>
#include <TargetConditionals.h>
#include <dirent.h>
#include <strings.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <os/proc.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

// ---- in-process wineserver API (server/wineserver_inproc.h, winios/m2-merge) ---------
// Declared here so the app builds without the staged runtime; resolved with dlsym.
typedef void (*wineserver_exit_callback)(int status, const char *message, void *context);
struct wineserver_inproc_options {
    unsigned int size;
    const char *nls_dir;
    int debug_level;
    int idle_timeout;
    wineserver_exit_callback on_exit;
    void *context;
    int keep_desktop;
};
typedef int (*wineserver_thread_start_fn)(int *client_fd_out, const char *prefix_dir,
                                          const struct wineserver_inproc_options *options);
typedef int (*wineserver_inproc_setenv_fn)(int client_fd);
typedef unsigned int (*wineserver_inproc_mach_port_fn)(void);
typedef int (*wineserver_thread_stop_fn)(void);
typedef void (*wine_main_fn)(int argc, char *argv[]);

static char g_error[512];
static char g_log_path[1024];
static int g_log_fd = -1;
static struct timeval g_t0;
static bool g_launched;
static bool g_launch_started;
static bool g_slot_mode;            // this launch runs in slots (2 or more in the bundle)

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error, sizeof g_error, fmt, ap);
    va_end(ap);
    wi_wine_log("error: %s", g_error);
}

const char *wi_wine_error(void) { return g_error; }
bool wi_wine_launch_started(void) { return g_launch_started; }
const char *wi_wine_log_path(void) { return g_log_path; }

void wi_wine_log(const char *fmt, ...) {
    char msg[1024];
    struct timeval now;
    gettimeofday(&now, NULL);
    double t = g_t0.tv_sec ? (double)(now.tv_sec - g_t0.tv_sec) + (now.tv_usec - g_t0.tv_usec) / 1e6 : 0;
    int n = snprintf(msg, sizeof msg, "[winios %7.3fs] ", t);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(msg + n, sizeof msg - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof msg - 2) n = (int)sizeof msg - 2;
    msg[n++] = '\n';
    // The log fd is stderr once stdio is captured; before that, write to both.
    if (g_log_fd >= 0) write(g_log_fd, msg, (size_t)n);
    if (g_log_fd != STDERR_FILENO) write(STDERR_FILENO, msg, (size_t)n);
}

// ---- paths -----------------------------------------------------------------------------
static void bundle_path(char *out, size_t len, const char *rel) {
    char exe[1024];
    uint32_t sz = sizeof exe;
    if (_NSGetExecutablePath(exe, &sz) != 0) exe[0] = 0;
    char *slash = strrchr(exe, '/');
    if (slash) *slash = 0;
    snprintf(out, len, "%s/%s", exe, rel);
}

static bool exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

#define UNIXDIR_REL "wine/lib/wine/aarch64-unix"
#define NTDLL_REL  UNIXDIR_REL "/ntdll.so"
#define PEDIR_REL  "wine/lib/wine/aarch64-windows"
#define NLS_REL    "wine/share/wine/nls"
#define SERVER_REL "Frameworks/libwineserver_inproc.dylib"
#define TEMPLATE_REL "wine/prefix-template"
#define SIGNED_IDX_REL UNIXDIR_REL "/winedllcode.idx"

bool wi_wine_runtime_present(void) {
    const char *rels[] = { NTDLL_REL, PEDIR_REL "/ntdll.dll", PEDIR_REL "/kernel32.dll",
                           NLS_REL "/l_intl.nls", SERVER_REL };
    char p[1200];
    for (size_t i = 0; i < sizeof rels / sizeof *rels; i++) {
        bundle_path(p, sizeof p, rels[i]);
        if (!exists(p)) return false;
    }
    return true;
}

bool wi_wine_signed_code_present(void) {
    char p[1200];
    bundle_path(p, sizeof p, SIGNED_IDX_REL);
    return exists(p);
}

wi_wine_options wi_wine_default_options(void) {
    wi_wine_options o = {0};
    o.jit_mode = WI_WINE_JIT_NONE;
    o.jit_reserve = 8u << 20;
    o.capture_stdio = true;
    return o;
}

// ---- prefix ------------------------------------------------------------------------------
static int mkdirs(const char *path) {
    char tmp[1200];
    strlcpy(tmp, path, sizeof tmp);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) && errno != EEXIST) return -1;
        *p = '/';
    }
    return (mkdir(tmp, 0755) && errno != EEXIST) ? -1 : 0;
}

// Copies every file of the template that the prefix doesn't have yet (a bottle created by
// the app already has a drive_c skeleton and imported programs, but no registry).
static int merge_tree(const char *src, const char *dst) {
    DIR *d = opendir(src);
    if (!d) return -1;
    if (mkdir(dst, 0755) && errno != EEXIST) { closedir(d); return -1; }
    struct dirent *e;
    int rc = 0;
    while (!rc && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char s[1400], t[1400];
        struct stat st;
        snprintf(s, sizeof s, "%s/%s", src, e->d_name);
        snprintf(t, sizeof t, "%s/%s", dst, e->d_name);
        if (lstat(s, &st)) continue;
        if (S_ISDIR(st.st_mode)) rc = merge_tree(s, t);
        else if (lstat(t, &st) && copyfile(s, t, NULL, COPYFILE_ALL | COPYFILE_NOFOLLOW)) rc = -1;
    }
    closedir(d);
    return rc;
}

int wi_wine_prepare_prefix(const char *prefix_dir, const char *exe_src, const char *exe_name) {
    char p[1200], q[1200];
    snprintf(p, sizeof p, "%s/drive_c", prefix_dir);
    snprintf(q, sizeof q, "%s/system.reg", prefix_dir);
    if (exists(p) && !exists(q)) {
        char tmpl[1200];
        bundle_path(tmpl, sizeof tmpl, TEMPLATE_REL);
        if (exists(tmpl)) {
            wi_wine_log("prefix: merging template %s into %s", tmpl, prefix_dir);
            if (merge_tree(tmpl, prefix_dir)) { set_error("merging prefix template: %s", strerror(errno)); return -1; }
        }
    }
    if (!exists(p)) {
        char tmpl[1200];
        bundle_path(tmpl, sizeof tmpl, TEMPLATE_REL);
        if (exists(tmpl)) {
            // copyfile(COPYFILE_RECURSIVE) copies *into* an existing destination directory
            // (prefix/prefix-template/...), so create only the parent and let it create the prefix.
            char parent[1200];
            snprintf(parent, sizeof parent, "%s", prefix_dir);
            char *slash = strrchr(parent, '/');
            if (slash) { *slash = 0; if (mkdirs(parent)) { set_error("mkdir %s: %s", parent, strerror(errno)); return -1; } }
            rmdir(prefix_dir);   // in case an empty one exists
            snprintf(q, sizeof q, "%s/drive_c", tmpl);
            wi_wine_log("prefix: copying template %s -> %s", tmpl, prefix_dir);
            if (copyfile(tmpl, prefix_dir, NULL, COPYFILE_ALL | COPYFILE_RECURSIVE | COPYFILE_NOFOLLOW) != 0) {
                set_error("copying prefix template: %s", strerror(errno));
                return -1;
            }
        } else {
            if (mkdirs(prefix_dir)) { set_error("mkdir %s: %s", prefix_dir, strerror(errno)); return -1; }
            wi_wine_log("prefix: no template bundled; creating a minimal prefix in %s", prefix_dir);
            const char *dirs[] = { "drive_c/windows/system32", "drive_c/windows/temp",
                                   "drive_c/users/Public", "drive_c/Program Files", "dosdevices" };
            for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
                snprintf(q, sizeof q, "%s/%s", prefix_dir, dirs[i]);
                if (mkdirs(q)) { set_error("mkdir %s: %s", q, strerror(errno)); return -1; }
            }
        }
    }
    // Without wineboot there are no placeholder DLLs in system32, and outside bootstrap mode
    // the PE loader only loads a builtin when a file of that name exists in the search path
    // (dlls/ntdll/loader.c find_builtin_without_file). Copy the bundled builtins in; ntdll sees
    // the builtin marker and maps them like wineboot's fake DLLs. A prefix template replaces this.
    char pedir[1200];
    bundle_path(pedir, sizeof pedir, PEDIR_REL);
    DIR *d = opendir(pedir);
    if (d) {
        struct dirent *e;
        int copied = 0;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            // .drv: wineuikit.drv is not in the prefix template (the Mac host build that
            // creates the template has no UIKit driver), so it needs its file here.
            if (l < 5 || (strcasecmp(e->d_name + l - 4, ".dll") && strcasecmp(e->d_name + l - 4, ".drv"))) continue;
            snprintf(q, sizeof q, "%s/drive_c/windows/system32/%s", prefix_dir, e->d_name);
            if (exists(q)) continue;
            char src[1300];
            snprintf(src, sizeof src, "%s/%s", pedir, e->d_name);
            if (copyfile(src, q, NULL, COPYFILE_DATA) == 0) copied++;
        }
        closedir(d);
        if (copied) wi_wine_log("prefix: copied %d builtin DLLs into C:\\windows\\system32", copied);
    }
    // The template registers the x64 emulator as HKLM\Software\Microsoft\Wow64\amd64 =
    // box64ec.dll (docs/m2/prefix-template.md); the bundle ships it as xtajit64.dll (Wine's
    // default name). Make sure both names exist in system32.
    snprintf(q, sizeof q, "%s/drive_c/windows/system32/box64ec.dll", prefix_dir);
    if (!exists(q)) {
        char src[1300];
        snprintf(src, sizeof src, "%s/xtajit64.dll", pedir);
        if (exists(src) && copyfile(src, q, NULL, COPYFILE_DATA) == 0)
            wi_wine_log("prefix: installed box64ec.dll (x64 emulator) into system32");
    }

    // dosdevices as ntdll's setup_config_dir() would create them for a new prefix.
    snprintf(q, sizeof q, "%s/dosdevices", prefix_dir);
    mkdirs(q);
    snprintf(q, sizeof q, "%s/dosdevices/c:", prefix_dir);
    struct stat st;
    // c: must be a symlink to ../drive_c. A recursive copy that followed links would have turned
    // it into a separate copy of drive_c, so Windows' C: would not see files put in drive_c.
    if (lstat(q, &st) == 0 && !S_ISLNK(st.st_mode)) {
        wi_wine_log("prefix: dosdevices/c: is not a symlink; repairing");
        removefile_state_t rs = removefile_state_alloc();
        removefile(q, rs, REMOVEFILE_RECURSIVE);
        removefile_state_free(rs);
    }
    if (lstat(q, &st)) symlink("../drive_c", q);
    // z: -> / only for the minimal (no-template) prefix; the template deliberately has no z:
    // so Windows programs can't see the iOS root filesystem.
    snprintf(q, sizeof q, "%s/dosdevices/z:", prefix_dir);
    { char tmpl[1200]; bundle_path(tmpl, sizeof tmpl, TEMPLATE_REL);
      if (!exists(tmpl) && lstat(q, &st)) symlink("/", q); }

    if (exe_src && exe_name) {
        snprintf(q, sizeof q, "%s/drive_c/%s", prefix_dir, exe_name);
        unlink(q);
        if (copyfile(exe_src, q, NULL, COPYFILE_DATA) != 0) {
            set_error("copying %s -> %s: %s", exe_src, q, strerror(errno));
            return -1;
        }
        wi_wine_log("prefix: installed %s as C:\\%s", exe_src, exe_name);
    }
    return 0;
}

// ---- logging / exit ------------------------------------------------------------------------
static bool (*g_ended_callback)(void);
static bool g_ended_abnormally;
static unsigned int g_ended_status;

bool wi_wine_ended_abnormally(unsigned int *status) {
    if (status) *status = g_ended_status;
    return g_ended_abnormally;
}

void wi_wine_set_ended_callback(bool (*callback)(void)) { g_ended_callback = callback; }

void wi_wine_quit(void) {
    if (g_log_fd >= 0) fsync(g_log_fd);
    _exit(0);
}

// ntdll, when the Windows process was ended abnormally (unhandled exception, TerminateProcess):
// it calls _exit() when this returns. The reason is already in the log.
static void h_process_terminated(unsigned int status) {
    if (g_slot_mode) {      // only this process ends, not the app: see session_process_ended()
        wi_slots_note_terminated(status);
        return;
    }
    static bool once;
    if (once) return;
    once = true;
    g_ended_status = status;
    g_ended_abnormally = true;
    fflush(stdout);
    fflush(stderr);
    bool stay = g_ended_callback && g_ended_callback();
    wi_wine_log("the Windows process was terminated (status 0x%08x); %s", status,
                stay ? "the app stays up until the user closes it" : "app terminates");
    char jit[640];
    wi_jit_status_line(jit, sizeof jit);
    wi_wine_log("jit: final: %s", jit);
    if (g_log_fd >= 0) fsync(g_log_fd);
    if (stay) for (;;) pause();
}

static void at_exit(void) {
    // ntdll ends the Windows process with exit(). Wine can't be started twice in one process,
    // so the app has to end too; but the app may ask to stay up to tell the user first.
    static bool once;
    if (once) return;   // a second exit(), from the app itself
    once = true;
    fflush(stdout);
    fflush(stderr);
    bool stay = g_ended_callback && g_ended_callback();
    wi_wine_log("exit() called: the Windows process ended (or Wine hit a fatal error); %s",
                stay ? "the app stays up until the user closes it" : "app terminates");
    char jit[640];
    wi_jit_status_line(jit, sizeof jit);   // never blocks for long
    wi_wine_log("jit: final: %s", jit);
    if (g_log_fd >= 0) fsync(g_log_fd);
    // Never return: returning would finish exit(). This is the thread that called it, a Wine
    // thread; the UI runs on. wi_wine_quit() ends the process.
    if (stay) for (;;) pause();
}

static int open_log(const char *path) {
    if (path) {
        strlcpy(g_log_path, path, sizeof g_log_path);
    } else {
        char dir[1100];
        const char *home = getenv("HOME");
        snprintf(dir, sizeof dir, "%s/Documents/wine-logs", home ? home : "/tmp");
        mkdirs(dir);
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char stamp[32];
        strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
        snprintf(g_log_path, sizeof g_log_path, "%s/run-%s-%d.log", dir, stamp, getpid());
    }
    int fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) { set_error("open log %s: %s", g_log_path, strerror(errno)); return -1; }
    g_log_fd = fd;
    return 0;
}

static int g_saved_stdio[3] = { -1, -1, -1 };    // the app's own, while a log has their place

static void capture_stdio(void) {
    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < 3; i++)
        if (g_saved_stdio[i] < 0) g_saved_stdio[i] = fcntl(i, F_DUPFD_CLOEXEC, 3);
    int null_fd = open("/dev/null", O_RDONLY);
    if (null_fd >= 0) { dup2(null_fd, STDIN_FILENO); close(null_fd); }
    // fd 1 = the Windows program's stdout (ntdll wraps unix fd 1 as its std handle: not a
    // tty, so no conhost); fd 2 = Wine's debug channel output and server traces.
    dup2(g_log_fd, STDOUT_FILENO);
    dup2(g_log_fd, STDERR_FILENO);
    close(g_log_fd);
    g_log_fd = STDERR_FILENO;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
}

// The log is complete: the app's own output goes where it went before the run.
static void close_log(void) {
    fflush(stdout);
    fflush(stderr);
    if (g_log_fd >= 0) fsync(g_log_fd);
    for (int i = 0; i < 3; i++) {
        if (g_saved_stdio[i] < 0) continue;
        dup2(g_saved_stdio[i], i);
        close(g_saved_stdio[i]);
        g_saved_stdio[i] = -1;
    }
    int fd = g_log_fd;
    g_log_fd = -1;
    if (fd > STDERR_FILENO) close(fd);
}

static void server_exited(int status, const char *message, void *ctx) {
    (void)ctx;
    wi_wine_log("wineserver thread ended: status %d %s", status, message ? message : "");
    if (status) {
        if (g_log_fd >= 0) fsync(g_log_fd);
        abort();  // Wine can't continue without its server (inproc-server.md §4.3)
    }
}

// ---- JIT ---------------------------------------------------------------------------------
// How this launch gets executable memory. Decided once, before Wine starts:
//   jit attached        a debugger serves the JIT protocol: code cache for Box64's dynarec,
//                       unsigned native code is primed on demand
//   no-jit signed-only  no debugger: only the signed code in the bundle runs (Wine's own
//                       modules and box64ec, docs/m3/signed-dlls.md); x86-64 programs go
//                       through the Box64 interpreter (docs/m2/box64ec-port.md section 6)
//   jit pool            memory for the dynarec is prepared before Wine starts, then the debugger
//                       leaves; otherwise as no-jit (docs/m5/jit-detach.md)
static bool g_no_jit;       // no debugger was attached when Wine was launched
static bool g_no_dynarec;   // no code cache: BOX64_DYNAREC=0
static bool g_pool;         // jit pool: the code cache serves Box64 after the debugger has left
static bool g_pool_wanted;  // wi_wine_set_jit_pool
static size_t g_pool_bytes;

// Value of the launch argument -<name>=<value> ("" for a bare -<name>), or NULL. The code
// cache knobs are read here from the process arguments, so every way of starting Wine has
// them (docs/perf/jit-pool.md):
//   -wine-jit-mb=<n>        primed before Wine starts (the caller puts it in jit_reserve)
//   -wine-jit-max-mb=<n>    the most the cache may grow to (default 640; <= -wine-jit-mb: fixed size)
//   -wine-jit-chunk-mb=<n>  primed per growth step (default 4)
//   -wine-jit-low-mb=<n>    the next chunk is primed ahead when less room is left (default 3;
//                           0: no primer thread, a chunk is primed when an allocation needs it)
//   -wine-jit-fixed         prime -wine-jit-mb up front and never grow (the old behaviour)
//   -wine-jit-rw-low        let the kernel place the RW alias (default: above 64 GB)
//   -wine-jit-reclaim       MADV_FREE_REUSABLE the pages of freed blocks
//   -wine-jit-pool-mb=<n>   -wine-jit=pool: prepared before the debugger leaves (default: by program)
//   -wine-jit-prime=<mode>  how the Mac lldb server primes: byte (default), pair, byte-raw, pair-raw, zero
static const char *launch_arg(const char *name) {
    int argc = *_NSGetArgc();
    char **argv = *_NSGetArgv();
    size_t len = strlen(name);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || strncmp(a + 1, name, len)) continue;
        if (a[1 + len] == '=') return a + 2 + len;
        if (!a[1 + len]) return "";
    }
    return NULL;
}

static size_t launch_arg_mb(const char *name, size_t fallback) {
    const char *v = launch_arg(name);
    return v && *v ? (size_t)(strtod(v, NULL) * 1048576.0) : fallback;
}

static void jit_log(const char *line) { wi_wine_log("jit: %s", line); }

wi_wine_jit_mode wi_wine_jit_mode_named(const char *name) {
    return !strcmp(name, "attached") ? WI_WINE_JIT_ATTACHED : !strcmp(name, "detach") ? WI_WINE_JIT_DETACH
         : !strcmp(name, "pool") ? WI_WINE_JIT_POOL : WI_WINE_JIT_NONE;
}

void wi_wine_set_jit_pool(bool on, size_t bytes) {
    g_pool_wanted = on;
    g_pool_bytes = bytes;
}

bool wi_wine_jit_pool_ready(void) {
    wi_jit_status s = wi_jit_get_status();
    return g_pool && s.initialized && s.detached;
}

static double footprint_mb(void) {
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return 0;
    return (double)info.phys_footprint / 1048576;
}

/// Bytes to prepare for this program before the debugger leaves, or 0 if it has to stay.
static size_t plan_pool(const char *prefix_dir, const char *exe, bool attached) {
    char pe_dir[1200];
    size_t available = 0;
#if TARGET_OS_IPHONE
    available = os_proc_available_memory();
#endif
    bundle_path(pe_dir, sizeof pe_dir, PEDIR_REL);
    wi_jit_program kind = wi_jit_program_kind(prefix_dir, exe, pe_dir);
    size_t size = wi_jit_pool_size(kind, available);
    if (!size) {
        if (attached) wi_wine_log("jit: %s: the debugger stays attached (it has to prepare the program's own code)", wi_jit_program_name(kind));
        else wi_wine_log("jit: %s: needs an attached debugger for its own code, and it has left: enable JIT again before the start", wi_jit_program_name(kind));
        return 0;
    }
    if (!wi_wine_signed_code_present()) {
        wi_wine_log("jit: no signed code for Wine's modules in the app: the debugger has to stay attached");
        return 0;
    }
    if (g_pool_bytes) size = g_pool_bytes;
    size_t asked = launch_arg_mb("wine-jit-pool-mb", 0);
    if (asked) size = asked;
    wi_wine_log("jit: %s: pool of %zu MB%s (%zu MB of memory available)", wi_jit_program_name(kind), size >> 20,
                asked || g_pool_bytes ? ", as set" : "", available >> 20);
    return size;
}

/// The code cache is there: fill it up to `size` and let the debugger go.
static void pool_detach(size_t size) {
    double before = footprint_mb();
    if (!wi_jit_prepare_pool(size)) wi_wine_log("jit: pool smaller than wanted: %s", wi_jit_error());
    double after = footprint_mb();
    g_pool = true;
    if (!wi_jit_detach(false)) {
        // It has left on its own (or crashed). What is prepared works just the same.
        wi_wine_log("jit: the debugger could not be asked to leave: %s", wi_jit_error());
    }
    wi_jit_status s = wi_jit_get_status();
    if (s.detached)
        wi_wine_log("jit: debugger %s (%.0f ms after it was asked)", s.debugger_left ? "has left" : "STILL ATTACHED", s.detach_seconds * 1000);
    wi_wine_log("mode: jit pool (%zu MB prepared for the Box64 dynarec, %zu MB in use; no debugger from here on: imported ARM64 "
                "code can't be loaded); footprint %.0f -> %.0f MB", s.primed >> 20, s.used >> 20, before, after);
}

static int setup_jit(const wi_wine_options *o, const char *prefix_dir, const char *exe) {
    g_no_jit = g_no_dynarec = false;
    wi_wine_jit_mode mode = o->jit_mode;
    if (mode == WI_WINE_JIT_ATTACHED && g_pool_wanted && !launch_arg("wine-jit")) mode = WI_WINE_JIT_POOL;
    bool attached = wi_jit_debugger_attached();
    if (!attached && wi_wine_jit_pool_ready() && (mode == WI_WINE_JIT_POOL || mode == WI_WINE_JIT_ATTACHED)) {
        // A later program of the same app run: the blocks of the earlier ones are free again.
        wi_jit_reattach();      // (notes that the debugger is gone)
        wi_jit_status s = wi_jit_get_status();
        size_t want = plan_pool(prefix_dir, exe, false);
        if (want > s.primed)
            wi_wine_log("jit: only %zu MB were prepared before the debugger left; enable JIT again before the start to get %zu MB",
                        s.primed >> 20, want >> 20);
        wi_wine_log("mode: jit pool (%zu MB prepared by an earlier launch, %zu MB in use; no debugger)", s.primed >> 20, s.used >> 20);
        return 0;
    }
    if (attached && wi_jit_get_status().detached) {
        if (wi_jit_reattach()) wi_wine_log("jit: a debugger is attached again");
        else wi_wine_log("jit: %s", wi_jit_error());
    }
    g_pool = g_pool && mode != WI_WINE_JIT_DETACH && wi_jit_get_status().detached;
    size_t pool = 0;
    if (attached && mode == WI_WINE_JIT_POOL && !(pool = plan_pool(prefix_dir, exe, true))) mode = WI_WINE_JIT_ATTACHED;
    if (!wi_jit_debugger_attached()) {
        // Never touch wi_jit here: there is nobody to prime a pool. Whatever mode was asked for.
        g_no_jit = g_no_dynarec = true;
        wi_wine_log("mode: no-jit signed-only (no debugger attached; requested jit mode %d ignored)", mode);
        return 0;
    }
    if (mode == WI_WINE_JIT_NONE) {
        g_no_dynarec = true;
        wi_wine_log("mode: jit attached, no code cache (jit mode none): native code is primed on demand, "
                    "Box64 runs its interpreter");
        return 0;
    }
    size_t reserve = o->jit_reserve ? o->jit_reserve : (8u << 20);
    // `reserve` is primed now; with the debugger staying attached the cache then grows on
    // demand up to `max`. A pool that will be detached can't grow, so it stays fixed.
    wi_jit_options jo = { .reserve = reserve };
    size_t max = launch_arg_mb("wine-jit-max-mb", o->jit_max ? o->jit_max : (640u << 20));
    if (!o->jit_fixed && !launch_arg("wine-jit-fixed") && mode != WI_WINE_JIT_DETACH && max > reserve) {
        jo.reserve = max;
        jo.initial = reserve;
        jo.prime_chunk = launch_arg_mb("wine-jit-chunk-mb", o->jit_chunk ? o->jit_chunk : (4u << 20));
        if (!jo.prime_chunk) jo.prime_chunk = 4u << 20;
        jo.low_water = launch_arg_mb("wine-jit-low-mb", o->jit_low_water ? o->jit_low_water : (3u << 20));
        jo.rw_hint = launch_arg("wine-jit-rw-low") ? NULL : WI_JIT_RW_HIGH;
        jo.reclaim_idle = launch_arg("wine-jit-reclaim") != NULL;
    }
    if (pool) {
        // The range is larger than the pool, so that more can be prepared if JIT is enabled again
        // for a later program. No primer thread: there is nobody to ask while Wine runs.
        jo = (wi_jit_options){
            .reserve = max > pool ? max : pool, .prime_chunk = 4u << 20, .initial = pool < (16u << 20) ? pool : 16u << 20,
            .rw_hint = launch_arg("wine-jit-rw-low") ? NULL : WI_JIT_RW_HIGH, .reclaim_idle = launch_arg("wine-jit-reclaim") != NULL,
        };
    }
    wi_jit_set_log(jit_log);   // one "jit: ..." line per grow
    const char *prime = launch_arg("wine-jit-prime");
    if (prime && *prime && !wi_jit_set_prime_mode(prime))
        wi_wine_log("jit: -wine-jit-prime=%s ignored: %s", prime, wi_jit_error());
    if (wi_jit_is_initialized()) {
        // Somebody else set up a code cache in this process; there can be only one.
        wi_wine_log("jit: using the existing code cache (%zu MB asked for)", reserve >> 20);
    } else {
        const char *err = wi_jit_init_ex(&jo);
        if (err) { set_error("jit: wi_jit_init(%zu MB): %s", reserve >> 20, err); return -1; }
    }
    if (pool) { pool_detach(pool); return 0; }
    wi_jit_status s = wi_jit_get_status();
    bool grows = s.chunk && s.primed < s.reserve;
    char growth[160] = "";
    if (grows)
        snprintf(growth, sizeof growth, "; grows on demand to %zu MB (chunk %.1f MB, primed ahead below %.1f MB)",
                 s.reserve >> 20, (double)s.chunk / 1048576, (double)s.low_water / 1048576);
    wi_wine_log("jit: %zu MB code cache primed in %.2f s (server ext %d)%s", s.primed >> 20,
                s.prime_seconds, s.server_extensions, growth);
    if (mode == WI_WINE_JIT_DETACH) {
        if (!wi_jit_detach(true)) { set_error("jit: detach: %s", wi_jit_error()); return -1; }
        wi_wine_log("jit: debugger detached (signals no longer go through it)");
        wi_wine_log("mode: jit detached (%zu MB code cache for the Box64 dynarec; nothing new can be primed)",
                    wi_jit_get_status().primed >> 20);
    } else if (grows) {
        wi_wine_log("mode: jit attached (%zu MB code cache for the Box64 dynarec, growing on demand to %zu MB; "
                    "native code is primed on demand)", s.primed >> 20, s.reserve >> 20);
    } else {
        wi_wine_log("mode: jit attached (%zu MB code cache for the Box64 dynarec; native code is primed on demand)",
                    s.primed >> 20);
    }
    return 0;
}

// ---- host hooks (ntdll asks us for executable memory; docs/m2/ntdll-host-hooks.md) --------
// Called with ntdll's virtual-memory lock held and async signals blocked, from any Wine
// thread: no Wine calls, no locks a Wine thread could hold. Only wi_jit's brk may trap.
static void *h_make_exec(void *a, size_t n) {
    void *rw = wi_jit_make_executable_at(a, n);
    if (!rw) wi_wine_log("hook: make_executable_at(%p, 0x%zx) failed: %s", a, n, wi_jit_error());
    return rw;
}
static int h_release(void *a) { return wi_jit_release_alias(a); }
static void h_flush(void *rx, size_t n) { wi_jit_flush(rx, n); }
static int h_available(void) { return wi_jit_debugger_attached() && !wi_jit_get_status().detached; }
static int h_alloc(size_t n, size_t al, void **rx, void **rw) {
    // -wine-jit=detach keeps the interpreter (it is a test mode); a pool goes on without the debugger.
    if (!wi_jit_is_initialized() || (!g_pool && wi_jit_get_status().detached)) return WINIOS_JIT_UNAVAILABLE;
    wi_jit_block b = wi_jit_alloc(n, al);
    if (!b.rx) return WINIOS_JIT_NO_MEMORY;
    *rx = b.rx;
    *rw = b.rw;
    return WINIOS_JIT_OK;
}
static void h_free(void *rx, void *rw, size_t n) { wi_jit_free((wi_jit_block){ rx, rw, n }); }
static size_t h_page(void) { return WI_JIT_PAGE; }
static void h_log(int lvl, const char *m) { wi_wine_log("ntdll[%d]: %s", lvl, m); }

static bool g_hooks_set;

static int setup_host_hooks(void *ntdll) {
    winios_set_host_hooks_fn set = (winios_set_host_hooks_fn)dlsym(ntdll, "__wine_winios_set_host_hooks");
    if (!set) {
        wi_wine_log("hooks: ntdll has no __wine_winios_set_host_hooks; running without JIT hooks "
                    "(native PE images can't become executable)");
        return 0;
    }
    // Signed code of the bundled PE modules (docs/m3/signed-dlls.md). Before the table is
    // installed; 0 or -1 mean no signed code, and the hooks then never find anything.
    int signed_images = wi_signed_init(NULL);
    if (signed_images < 0) wi_wine_log("signed: unusable (%s); native PE images are primed by the debugger", wi_signed_error());
    if (g_no_jit && signed_images <= 0) {
        set_error("no debugger is attached and the app has no signed code for Wine's modules "
                  "(scripts/stage-all.sh), so nothing can run: enable JIT, or rebuild with signed code");
        return -1;
    }
    static const struct winios_host_hooks hooks = {
        .size = sizeof(hooks), .version = WINIOS_HOST_HOOKS_VERSION,
        .jit_make_executable_at = h_make_exec, .jit_release_alias = h_release, .jit_flush = h_flush,
        .jit_available = h_available, .jit_alloc = h_alloc, .jit_free = h_free,
        .host_page_size = h_page, .log = h_log, .jit_error = wi_jit_error,
        .signed_image_find = wi_signed_find, .signed_image_map = wi_signed_map,
        .process_terminated = h_process_terminated,
    };
    int rc = set(&hooks);
    if (rc) {
        set_error("__wine_winios_set_host_hooks returned %d%s", rc,
                  rc == -1 ? " (ntdll.so is older than this hook table: rebuild and restage Wine)" : "");
        return -1;
    }
    g_hooks_set = true;
    wi_wine_log("hooks: installed (version %d, signed code for %d images)", WINIOS_HOST_HOOKS_VERSION,
                signed_images > 0 ? signed_images : 0);
    return 0;
}

// ---- address-space diagnostics -------------------------------------------------------------
// Logs the task's VM limits and every mapped region (top-level), so Wine-side placement
// problems (KUSER_SHARED_DATA, reserve_area, image bases) can be read from the run log.
static void log_address_space(const char *when) {
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) == KERN_SUCCESS)
        wi_wine_log("vm (%s): min_address 0x%llx max_address 0x%llx, footprint %llu MB", when,
                    (unsigned long long)info.min_address, (unsigned long long)info.max_address,
                    (unsigned long long)info.phys_footprint >> 20);
    vm_address_t addr = 0;
    int n = 0;
    for (;;) {
        vm_size_t size = 0;
        natural_t depth = 0;
        struct vm_region_submap_info_64 ri;
        mach_msg_type_number_t c = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &addr, &size, &depth, (vm_region_recurse_info_t)&ri, &c) != KERN_SUCCESS)
            break;
        // Collapse the many small regions below 4 GB-ish app/dyld area: print big ones and
        // everything above 8 GB.
        if (size >= (64u << 20) || addr >= 0x200000000ull ||
            (addr + size > 0x130000000ull && addr < 0x180000000ull))
            wi_wine_log("vm   0x%011llx-0x%011llx %7llu MB prot %d/%d%s", (unsigned long long)addr,
                        (unsigned long long)(addr + size), (unsigned long long)size >> 20,
                        ri.protection, ri.max_protection, ri.is_submap ? " submap" : "");
        n++;
        addr += size;
    }
    wi_wine_log("vm (%s): %d regions", when, n);
    // Which KUSER_SHARED_DATA-style addresses (low 32 bits 0x7ffe0000) can be mapped fixed?
    static const unsigned long long probes[] = {
        0x140000000ull, 0x7fffe0000ull, 0x17ffe0000ull, 0xf7ffe0000ull, 0x107ffe0000ull, 0x707ffe0000ull, 0x7f7ffe0000ull,
    };
    for (size_t i = 0; i < sizeof probes / sizeof *probes; i++) {
        vm_address_t a = (vm_address_t)probes[i];
        kern_return_t kr = vm_allocate(mach_task_self(), &a, 0x10000, VM_FLAGS_FIXED);
        wi_wine_log("vm probe: vm_allocate FIXED 64 KB at 0x%llx -> %s", probes[i], mach_error_string(kr));
        if (kr == KERN_SUCCESS) vm_deallocate(mach_task_self(), a, 0x10000);
    }
    void *big = mmap(NULL, 64ull << 30, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    wi_wine_log("vm probe: mmap(NULL, 64 GB, PROT_NONE) -> %p", big);
    if (big != MAP_FAILED) munmap(big, 64ull << 30);
}

// ---- launch --------------------------------------------------------------------------------
static wine_main_fn g_wine_main;
static int g_argc;
static char **g_argv;

static void *wine_thread(void *arg) {
    (void)arg;
    pthread_setname_np("wine-main");
    wi_wine_log("calling __wine_main(%d, {\"%s\", \"%s\", ...}) on thread %p", g_argc, g_argv[0],
                g_argv[1], (void *)pthread_self());
    fsync(g_log_fd);
    g_wine_main(g_argc, g_argv);
    wi_wine_log("__wine_main returned (unexpected)");
    return NULL;
}

int wi_wine_launch(const char *prefix_dir, const char *exe_windows_path,
                   int argc, const char *const *argv) {
    wi_wine_options o = wi_wine_default_options();
    return wi_wine_launch_ex(&o, prefix_dir, exe_windows_path, argc, argv);
}

// The x64 emulator lives in the prefix as C:\windows\system32\box64ec.dll, a copy of the
// bundle's xtajit64.dll made when the prefix was created. Its code is found in the signed pages
// by content, so a copy from an older app build would need JIT to load and can't start at all
// without a debugger: bring it up to date before every launch.
static bool same_file(const char *a, const char *b) {
    struct stat sa, sb;
    if (stat(a, &sa) || stat(b, &sb) || sa.st_size != sb.st_size) return false;
    int fa = open(a, O_RDONLY), fb = open(b, O_RDONLY);
    bool same = fa >= 0 && fb >= 0;
    if (same && sa.st_size) {
        void *ma = mmap(NULL, (size_t)sa.st_size, PROT_READ, MAP_PRIVATE, fa, 0);
        void *mb = mmap(NULL, (size_t)sa.st_size, PROT_READ, MAP_PRIVATE, fb, 0);
        same = ma != MAP_FAILED && mb != MAP_FAILED && !memcmp(ma, mb, (size_t)sa.st_size);
        if (ma != MAP_FAILED) munmap(ma, (size_t)sa.st_size);
        if (mb != MAP_FAILED) munmap(mb, (size_t)sa.st_size);
    }
    if (fa >= 0) close(fa);
    if (fb >= 0) close(fb);
    return same;
}

static void refresh_translator(const char *prefix_dir) {
    char src[1300], dst[1300], pedir[1200];
    bundle_path(pedir, sizeof pedir, PEDIR_REL);
    snprintf(src, sizeof src, "%s/xtajit64.dll", pedir);
    snprintf(dst, sizeof dst, "%s/drive_c/windows/system32/box64ec.dll", prefix_dir);
    if (!exists(src) || same_file(src, dst)) return;
    bool had = exists(dst);
    unlink(dst);
    if (copyfile(src, dst, NULL, COPYFILE_DATA) == 0)
        wi_wine_log("prefix: %s box64ec.dll (x64 emulator) in system32 from this app build",
                    had ? "replaced an older" : "installed");
    else
        wi_wine_log("prefix: could not update box64ec.dll in system32: %s", strerror(errno));
}

// D: is the app's Documents folder, the one the Files app shows as "On My iPhone > WiniOS": how
// a person gets files into and out of a Windows program. The container path changes when the app
// is reinstalled, so the link is checked at every launch.
static void refresh_shared_drive(const char *prefix_dir) {
    const char *home = getenv("HOME");
    char link[1300], target[1200], cur[1200];
    struct stat st;
    if (!home) return;
    snprintf(target, sizeof target, "%s/Documents", home);
    snprintf(link, sizeof link, "%s/dosdevices/d:", prefix_dir);
    ssize_t n = readlink(link, cur, sizeof cur - 1);
    if (n > 0) { cur[n] = 0; if (!strcmp(cur, target)) return; }
    if (lstat(link, &st) == 0 && !S_ISLNK(st.st_mode)) return;   // not ours: leave it alone
    unlink(link);
    if (symlink(target, link) == 0)
        wi_wine_log("prefix: D: is the app's Documents folder (the WiniOS folder in the Files app)");
    else
        wi_wine_log("prefix: could not link D: to %s: %s", target, strerror(errno));
}

// .NET programs (docs/m4/dotnet.md): Wine Mono is in the bundle once, wine/share/wine/mono/
// wine-mono-<version>, and C:\windows\mono\mono-2.0 (where mscoree looks first) links to it; the
// bundle path changes with every install, so the link is checked at every launch. A bottle that
// lacks the .NET registry keys (made before they were in the template) also gets those and the
// C:\windows\Microsoft.NET files, from wine/share/wine/mono/prefix (scripts/stage-wine-mono.sh).
static bool file_contains(const char *path, const char *text) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    bool found = false;
    if (fd < 0) return false;
    if (!fstat(fd, &st) && st.st_size > 0) {
        void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) { found = memmem(m, (size_t)st.st_size, text, strlen(text)) != NULL; munmap(m, (size_t)st.st_size); }
    }
    close(fd);
    return found;
}

static void refresh_mono(const char *prefix_dir) {
    char dir[1200], name[256] = "", target[1500], link[1300], cur[1500], q[1400];
    struct stat st;
    bundle_path(dir, sizeof dir, "wine/share/wine/mono");
    DIR *d = opendir(dir);
    if (!d) return;   // this build has no .NET
    struct dirent *e;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, "wine-mono-", 10) && strcmp(e->d_name, name) > 0) strlcpy(name, e->d_name, sizeof name);
    closedir(d);
    if (!name[0]) return;
    snprintf(target, sizeof target, "%s/%s", dir, name);
    snprintf(link, sizeof link, "%s/drive_c/windows/mono", prefix_dir);
    mkdirs(link);
    strlcat(link, "/mono-2.0", sizeof link);
    ssize_t n = readlink(link, cur, sizeof cur - 1);
    if (n > 0) cur[n] = 0;
    if (n <= 0 || strcmp(cur, target)) {
        if (lstat(link, &st) == 0 && !S_ISLNK(st.st_mode))
            wi_wine_log("prefix: C:\\windows\\mono\\mono-2.0 is a folder of its own; not linking %s", name);
        else if (unlink(link), symlink(target, link) == 0)
            wi_wine_log("prefix: C:\\windows\\mono\\mono-2.0 is the app's %s (.NET)", name);
        else
            wi_wine_log("prefix: could not link C:\\windows\\mono\\mono-2.0: %s", strerror(errno));
    }
    snprintf(q, sizeof q, "%s/system.reg", prefix_dir);
    if (!exists(q) || file_contains(q, "[Software\\\\Microsoft\\\\NET Framework Setup\\\\NDP\\\\v4\\\\Full]")) return;
    char src[1300], dst[1300];
    snprintf(src, sizeof src, "%s/prefix/drive_c", dir);
    snprintf(dst, sizeof dst, "%s/drive_c", prefix_dir);
    int files = exists(src) ? merge_tree(src, dst) : -1;
    snprintf(src, sizeof src, "%s/prefix/system.reg.add", dir);
    int in = open(src, O_RDONLY), out = open(q, O_WRONLY | O_APPEND);
    bool ok = in >= 0 && out >= 0 && write(out, "\n", 1) == 1;
    char buf[16384];
    ssize_t r;
    while (ok && (r = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, (size_t)r) == r;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    wi_wine_log("prefix: .NET registry keys %s, C:\\windows\\Microsoft.NET files %s", ok ? "added" : "NOT added",
                files == 0 ? "added" : "NOT added");
}

// ---- sessions in slots (docs/m5/multiprocess.md) -------------------------------------------
static void (*g_session_callback)(const wi_wine_session_result *result);
static pthread_mutex_t g_session_lock = PTHREAD_MUTEX_INITIALIZER;
static wi_wine_session_result g_session;    // of the running session, under g_session_lock
static bool g_session_open;                 // launched, result not reported yet
static bool g_session_clean;
static bool g_can_launch_again;
static unsigned g_session_serial;
static void *g_server;                      // dlopen handle of the server library
static char **g_saved_env;                  // copy of the environment before the run
static char g_saved_cwd[1200];
#ifndef LEFTOVER_SECONDS
#define LEFTOVER_SECONDS 60                 // see session_process_ended()
#endif

void wi_wine_set_session_callback(void (*callback)(const wi_wine_session_result *result)) {
    g_session_callback = callback;
}

int wi_wine_slot_count(void) {
    static int count;
    if (!count) {
        char dir[1200];
        const char *v = launch_arg("wine-slots");
        bundle_path(dir, sizeof dir, UNIXDIR_REL);
        count = wi_slots_count(dir, v && *v ? atoi(v) : 0);
    }
    return count;
}

void wi_wine_begin_session(void) {
    if (g_saved_env) return;
    char **env = *_NSGetEnviron();
    size_t n = 0;
    while (env[n]) n++;
    if (!(g_saved_env = calloc(n + 1, sizeof *g_saved_env))) return;
    for (size_t i = 0; i < n; i++) g_saved_env[i] = strdup(env[i]);
    if (!getcwd(g_saved_cwd, sizeof g_saved_cwd)) g_saved_cwd[0] = 0;
}

static bool in_saved_env(const char *entry, size_t name_len) {
    for (char **e = g_saved_env; *e; e++) if (!strncmp(*e, entry, name_len + 1)) return true;
    return false;
}

static void restore_environment(void) {
    if (!g_saved_env) return;
    // unsetenv() moves the entries: start over after each one.
    for (bool again = true; again;) {
        again = false;
        for (char **e = *_NSGetEnviron(); *e && !again; e++) {
            const char *eq = strchr(*e, '=');
            if (!eq || eq == *e || in_saved_env(*e, (size_t)(eq - *e))) continue;
            char *name = strndup(*e, (size_t)(eq - *e));
            again = name && unsetenv(name) == 0;
            free(name);
        }
    }
    for (char **e = g_saved_env; *e; e++) {
        char *eq = strchr(*e, '=');
        if (eq && eq != *e) {
            *eq = 0;
            const char *cur = getenv(*e);
            if (!cur || strcmp(cur, eq + 1)) setenv(*e, eq + 1, 1);
        }
        free(*e);
    }
    free(g_saved_env);
    g_saved_env = NULL;
    if (g_saved_cwd[0]) chdir(g_saved_cwd);
}

static void log_memory(const char *when) {
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return;
    int fds = 0;
    for (int fd = 0; fd < 1024; fd++) fds += fcntl(fd, F_GETFD) != -1;
    // Free address space below 8 GB, where unsigned native code can be primed: what a run with a
    // debugger took from it may not come back.
    vm_address_t at = (vm_address_t)_dyld_get_image_header(0), end = 0x200000000ull;
    unsigned long long room = 0, largest = 0;
    while (at < end) {
        vm_address_t next = at;
        vm_size_t size = 0;
        vm_region_basic_info_data_64_t ri;
        mach_msg_type_number_t c = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object;
        if (vm_region_64(mach_task_self(), &next, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&ri, &c, &object)
            || next > end) next = end;
        if (next > at) { room += next - at; if (next - at > largest) largest = next - at; }
        at = next + size;
    }
    wi_wine_log("mem (%s): footprint %.1f MB, %d fds, %u images, %llu MB free below 8 GB (largest hole %llu MB)", when,
                (double)info.phys_footprint / 1048576, fds, _dyld_image_count(), room >> 20, largest >> 20);
}

/// The free address space above the shared region, in holes of 256 MB and more: iOS gives an app about
/// 64 GB there without the extended-virtual-addressing entitlement, and Chromium reserves pools of 16 GB.
/// (-wine-va-log=1, at the start of a program and every 5 s.)
static void log_free_address_space(void) {
    char line[900];
    int len = 0, holes = 0;
    unsigned long long total = 0;
    vm_address_t at = 0x1000000000ull, end = 0x8000000000ull;
    line[0] = 0;
    while (at < end) {
        vm_address_t next = at;
        vm_size_t size = 0;
        vm_region_basic_info_data_64_t ri;
        mach_msg_type_number_t c = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object;
        if (vm_region_64(mach_task_self(), &next, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&ri, &c, &object)
            || next > end) next = end;
        if (next - at >= 256 << 20) {
            total += next - at;
            holes++;
            if (len < (int)sizeof line - 48)
                len += snprintf(line + len, sizeof line - (size_t)len, " %llx-%llx(%.1f)", (unsigned long long)at,
                                (unsigned long long)next, (double)(next - at) / (1 << 30));
        }
        at = next + size;
    }
    wi_wine_log("address space: %.1f GB free in %d holes:%s", (double)total / (1 << 30), holes, line);
}

static void *watch_address_space(void *arg) {
    (void)arg;
    pthread_setname_np("wine-va-log");
    for (;;) { log_free_address_space(); sleep(5); }
    return NULL;
}

/// Unloads the server so that the next session starts a new one (another bottle, a registry
/// changed by the app). Every client is gone. Returns false if that didn't work.
static bool stop_server(void) {
    if (!g_server) return true;
    wineserver_thread_stop_fn stop = (wineserver_thread_stop_fn)dlsym(g_server, "wineserver_thread_stop");
    int status = stop ? stop() : -1;
    dlclose(g_server);
    g_server = NULL;
    char path[1200];
    bundle_path(path, sizeof path, SERVER_REL);
    void *still = dlopen(path, RTLD_NOLOAD | RTLD_LAZY);
    if (still) dlclose(still);
    wi_wine_log("wineserver: stopped (status %d), registry saved, library %s", status,
                still ? "STILL LOADED" : "unloaded");
    return status == 0 && !still;
}

static int slot_prepare(void *ntdll, const char *dir, int slot) {
    if (setup_host_hooks(ntdll)) return -1;
    if (wi_display_install(slot, dir) < 0) { set_error("display driver: %s", wi_display_error()); return -1; }
    return 0;
}

static void slot_ending(int slot) { wi_display_ending(slot); }
static void slot_release(int slot) { wi_display_uninstall(slot); }

static void slot_log(const char *line) { wi_wine_log("%s", line); }

static int kill_all_processes(void) {
    // The server is not unloaded while the session is open and this lock is held.
    pthread_mutex_lock(&g_session_lock);
    int (*kill_all)(void) = g_session_open && g_server ? (int (*)(void))dlsym(g_server, "wineserver_inproc_kill_all") : NULL;
    int rc = kill_all ? kill_all() : -1;
    pthread_mutex_unlock(&g_session_lock);
    return rc;
}

/// The session's result goes to the app, once.
static void finish_session(unsigned serial, bool all_gone) {
    pthread_mutex_lock(&g_session_lock);
    if (!g_session_open || serial != g_session_serial) { pthread_mutex_unlock(&g_session_lock); return; }
    g_session_open = false;
    bool clean = g_session_clean && all_gone;
    wi_wine_session_result r = g_session;
    pthread_mutex_unlock(&g_session_lock);

    if (clean) clean = stop_server();
    char jit[640];
    wi_jit_status_line(jit, sizeof jit);
    wi_wine_log("jit: final: %s", jit);
    wi_mem_watch_stop();
    log_memory("after the session");
    r.can_launch = clean;
    if (!clean && !all_gone) strlcat(r.detail, "; processes it started are still running", sizeof r.detail);
    wi_wine_log("session over: %d Windows process(es), %s: %s", r.processes,
                clean ? "another program can start" : "NO other program can start in this app run", r.detail);
    if (clean) {
        close_log();
        restore_environment();
        g_launched = false;
        g_can_launch_again = true;
    } else if (g_log_fd >= 0) fsync(g_log_fd);
    if (g_session_callback) g_session_callback(&r);
    else {      // nobody would start another program (-wine-hello, -wine-gui): end with it, as with one slot
        wi_wine_log("no session callback: the app ends with the program");
        exit(r.abnormal ? 1 : r.exit_code);
    }
}

static void session_process_ended(const wi_slot_result *slot, int running) {
    pthread_mutex_lock(&g_session_lock);
    unsigned serial = g_session_serial;
    g_session.processes++;
    if (!slot->clean) g_session_clean = false;
    if (slot->toplevel) {
        g_session.abnormal = slot->abnormal;
        g_session.ntstatus = slot->ntstatus;
        g_session.exit_code = slot->exit_code;
        snprintf(g_session.detail, sizeof g_session.detail, "slot %d use %d, threads gone after %d ms, %s; %s",
                 slot->slot, slot->use, slot->threads_ms, slot->clean ? "unloaded" : "NOT unloaded", slot->teardown);
    }
    pthread_mutex_unlock(&g_session_lock);
    if (!running) { finish_session(serial, true); return; }
    if (!slot->toplevel) return;
    // What it started runs on: a launcher that has started its game, or helpers that wait for
    // something that won't come. The session goes on while there is a window to be seen; without
    // one the rest is ended, so that another program can start.
    wi_wine_log("the program has ended; %d process(es) it started run(s) on", running);
    int idle = 0;       // tenths of a second
    for (; wi_slots_busy(); usleep(100000)) {
        if (wi_display_window_count(-1)) idle = 0;
        else if (++idle > LEFTOVER_SECONDS * 10) break;
    }
    if (!wi_slots_busy()) return;       // the last one's reaper reports the session
    wi_wine_log("no window for %d s: ending the %d process(es) that are left", LEFTOVER_SECONDS, wi_slots_busy());
    if (wi_slots_end_all(kill_all_processes)) finish_session(serial, false);
}

int wi_wine_end_session(void) {
    pthread_mutex_lock(&g_session_lock);
    bool open = g_slot_mode && g_session_open;
    pthread_mutex_unlock(&g_session_lock);
    if (!open) return -1;
    return wi_slots_end_all(kill_all_processes);
}

/// A directory in Caches (iOS may empty it) for ntdll's map_section_from_cache(): large parts of
/// programs in files that can be mapped, so that they don't count as the app's memory.
/// -wine-image-cache=off: without it.
static void set_image_cache(void) {
    const char *home = getenv("HOME"), *arg = launch_arg("wine-image-cache");
    char dir[1024], path[1400];
    unsetenv("WINIOS_IMAGE_CACHE");
    if (!home || (arg && !strcmp(arg, "off"))) return;
    snprintf(dir, sizeof dir, "%s/Library/Caches/images", home);
    if (mkdir(dir, 0700) && errno != EEXIST) return;
    DIR *d = opendir(dir);
    if (!d) return;
    long long total = 0;
    int files = 0, removed = 0;
    for (struct dirent *e; (e = readdir(d));) {
        struct stat st;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (lstat(path, &st) || !S_ISREG(st.st_mode)) continue;
        // not used for two weeks, or left behind by a run that was cut off
        if (time(NULL) - st.st_mtime > (strstr(e->d_name, ".tmp") ? 3600 : 14 * 86400)) { removed += !unlink(path); continue; }
        total += st.st_size;
        files++;
    }
    closedir(d);
    setenv("WINIOS_IMAGE_CACHE", dir, 1);
    wi_wine_log("image cache: %d files, %lld MB, %d old ones removed", files, total >> 20, removed);
}

/// The part of a launch that differs from the one-program way: server, then the slot.
static int launch_in_slot(const wi_wine_options *o, const char *prefix_dir, const char *exe,
                          int argc, const char *const *argv, const char *server_path, const char *nls_dir) {
    static const wi_slots_host host = {
        .prepare = slot_prepare, .ending = slot_ending, .release = slot_release, .ended = session_process_ended, .log = slot_log,
    };
    char unix_dir[1200];
    bundle_path(unix_dir, sizeof unix_dir, UNIXDIR_REL);
    wi_display_set_slot_lookup(wi_slots_current);
    if (wi_slots_init(unix_dir, wi_wine_slot_count(), &host)) { set_error("slots: %s", wi_slots_error()); return -1; }
    g_server = dlopen(server_path, RTLD_NOW | RTLD_LOCAL);
    if (!g_server) { set_error("dlopen server: %s", dlerror()); return -1; }
    wineserver_thread_start_fn start = (wineserver_thread_start_fn)dlsym(g_server, "wineserver_thread_start");
    wineserver_inproc_mach_port_fn port = (wineserver_inproc_mach_port_fn)dlsym(g_server, "wineserver_inproc_mach_port");
    if (!start || !port) { set_error("server library lacks the wineserver_* API"); return -1; }
    struct wineserver_inproc_options so = {
        .size = sizeof so, .nls_dir = nls_dir, .debug_level = o->server_debug,
        .idle_timeout = 0, .on_exit = server_exited, .context = NULL,
        .keep_desktop = 1,      // there is no explorer.exe: a program made the desktop window
    };
    int client_fd = -1;
    if (start(&client_fd, prefix_dir, &so) != 0) {
        set_error("wineserver_thread_start failed: %s", strerror(errno));
        return -1;
    }
    wi_slots_set_server_port(port());
    wi_wine_log("wineserver: running in-process, client fd %d, port %u (passed as arguments)", client_fd, port());
    log_memory("before the program");
    wi_mem_watch((int)(launch_arg_mb("wine-mem-log", 0) >> 20));
    wi_stacks_at((int)(launch_arg_mb("wine-stacks-at", 0) >> 20));
    if (launch_arg_mb("wine-va-log", 0)) {
        static bool watching;
        pthread_t th;
        if (!watching && !pthread_create(&th, NULL, watch_address_space, NULL)) { watching = true; pthread_detach(th); }
    }

    char **args = calloc((size_t)argc + 3, sizeof *args);
    if (!args) { set_error("out of memory"); return -1; }
    args[0] = (char *)"wine";
    args[1] = (char *)exe;
    for (int i = 0; i < argc; i++) args[2 + i] = (char *)argv[i];
    pthread_mutex_lock(&g_session_lock);
    memset(&g_session, 0, sizeof g_session);
    g_session_open = g_session_clean = true;
    g_session_serial++;
    pthread_mutex_unlock(&g_session_lock);
    g_launched = true;
    int rc = wi_slots_start(client_fd, args);       // copies the arguments
    free(args);
    if (rc) {
        pthread_mutex_lock(&g_session_lock);
        g_session_open = false;
        pthread_mutex_unlock(&g_session_lock);
        close(client_fd);
        set_error("slots: %s", wi_slots_error());
        return -1;
    }
    return 0;
}

int wi_wine_launch_ex(const wi_wine_options *o, const char *prefix_dir,
                      const char *exe_windows_path, int argc, const char *const *argv) {
    if (g_launched || (g_launch_started && !g_can_launch_again)) {
        set_error("Wine was already launched in this process (one run per launch)");
        return -1;
    }
    g_can_launch_again = false;
    g_slot_mode = wi_wine_slot_count() > 1;
    if (g_slot_mode) wi_wine_begin_session();
    gettimeofday(&g_t0, NULL);
    if (open_log(o->log_path)) return -1;
    static bool at_exit_set;
    if (!at_exit_set) { at_exit_set = true; atexit(at_exit); }
    wi_wine_log("launch: prefix %s, program %s (+%d args), log %s", prefix_dir, exe_windows_path,
                argc, g_log_path);

    char ntdll_path[1200], server_path[1200], nls_dir[1200];
    bundle_path(ntdll_path, sizeof ntdll_path, NTDLL_REL);
    bundle_path(server_path, sizeof server_path, SERVER_REL);
    bundle_path(nls_dir, sizeof nls_dir, NLS_REL);
    if (!wi_wine_runtime_present()) {
        set_error("the Wine runtime is not bundled (run scripts/stage-all.sh, rebuild)");
        return -1;
    }
    refresh_translator(prefix_dir);
    refresh_shared_drive(prefix_dir);
    refresh_mono(prefix_dir);

    // 1. Executable memory. Before stdio capture so failures show in the app's own stderr too.
    g_launch_started = true;
    if (setup_jit(o, prefix_dir, exe_windows_path)) return -1;

    // With slots, 2 and 2b are done for each process by slot_prepare().
    if (g_slot_mode) wi_wine_log("slots: %d copies of the unix libraries", wi_wine_slot_count());
    else {
        // 2. ntdll.so (signed dylib in the bundle). Only dlopen here; __wine_main runs later.
        void *ntdll = dlopen(ntdll_path, RTLD_NOW | RTLD_LOCAL);
        if (!ntdll) { set_error("dlopen ntdll.so: %s", dlerror()); return -1; }
        g_wine_main = (wine_main_fn)dlsym(ntdll, "__wine_main");
        if (!g_wine_main) { set_error("ntdll.so has no __wine_main"); return -1; }
        wi_wine_log("ntdll.so loaded from %s", ntdll_path);
        if (setup_host_hooks(ntdll)) return -1;

        // 2b. Display driver host (wineuikit.so links win32u.so and ntdll.so; both resolve next
        // to it). Only when a UI configured a desktop; otherwise Wine uses its null driver.
        {
            char unix_dir[1200];
            bundle_path(unix_dir, sizeof unix_dir, UNIXDIR_REL);
            if (wi_display_install(0, unix_dir) < 0) { set_error("display driver: %s", wi_display_error()); return -1; }
        }
    }

    // 3. Environment (before the server: it reads WINEPREFIX only through prefix_dir).
    setenv("WINEPREFIX", prefix_dir, 1);
    if (o->winedebug) setenv("WINEDEBUG", o->winedebug, 1);
    set_image_cache();
    if (!getenv("LANG")) setenv("LANG", "en_US.UTF-8", 1);
    setenv("USER", "winios", 1);   // must match the template's user profile (C:\\users\\winios)
    unsetenv("WINEDLLPATH");  // dll_dir comes from ntdll.so's location in the bundle
    unsetenv("WINELOADER");
    // Without a code cache box64ec must not start its dynarec. It would fall back by itself
    // when its first allocation is refused; this skips the attempt (box64ec-port.md section 6).
    if (g_no_dynarec) setenv("BOX64_DYNAREC", "0", 1);
    wi_wine_log("env: WINEPREFIX=%s WINEDEBUG=%s LANG=%s HOME=%s BOX64_DYNAREC=%s", prefix_dir,
                getenv("WINEDEBUG") ? getenv("WINEDEBUG") : "(unset)", getenv("LANG"), getenv("HOME"),
                getenv("BOX64_DYNAREC") ? getenv("BOX64_DYNAREC") : "(unset: dynarec on)");

    // 4. From here on, Wine and the server write to fds 1/2: capture them into the log.
    if (o->capture_stdio) capture_stdio();

    if (g_slot_mode) return launch_in_slot(o, prefix_dir, exe_windows_path, argc, argv, server_path, nls_dir);

    // 5. In-process wineserver.
    void *srv = dlopen(server_path, RTLD_NOW | RTLD_LOCAL);
    if (!srv) { set_error("dlopen server: %s", dlerror()); return -1; }
    wineserver_thread_start_fn start = (wineserver_thread_start_fn)dlsym(srv, "wineserver_thread_start");
    wineserver_inproc_setenv_fn set_env = (wineserver_inproc_setenv_fn)dlsym(srv, "wineserver_inproc_setenv");
    if (!start || !set_env) { set_error("server library lacks the wineserver_* API"); return -1; }
    struct wineserver_inproc_options so = {
        .size = sizeof so, .nls_dir = nls_dir, .debug_level = o->server_debug,
        .idle_timeout = 0, .on_exit = server_exited, .context = NULL,
        .keep_desktop = 1,      // there is no explorer.exe: a program made the desktop window
    };
    int client_fd = -1;
    if (start(&client_fd, prefix_dir, &so) != 0) {
        set_error("wineserver_thread_start failed: %s", strerror(errno));
        return -1;
    }
    if (set_env(client_fd) != 0) { set_error("wineserver_inproc_setenv failed"); return -1; }
    wi_wine_log("wineserver: running in-process, client fd %d, WINESERVERSOCKET=%s WINESERVERMACHPORT=%s",
                client_fd, getenv("WINESERVERSOCKET"), getenv("WINESERVERMACHPORT"));

    log_address_space("before __wine_main");

    // 6. __wine_main on its own thread (never returns: the program's exit ends the process).
    g_argc = 2 + argc;
    g_argv = calloc((size_t)g_argc + 1, sizeof *g_argv);
    g_argv[0] = strdup("wine");
    g_argv[1] = strdup(exe_windows_path);
    for (int i = 0; i < argc; i++) g_argv[2 + i] = strdup(argv[i]);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int rc = pthread_create(&th, &attr, wine_thread, NULL);
    pthread_attr_destroy(&attr);
    if (rc) { set_error("pthread_create: %s", strerror(rc)); return -1; }
    g_launched = true;
    return 0;
}
