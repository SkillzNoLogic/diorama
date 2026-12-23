#ifndef WINIOS_WI_WINE_H
#define WINIOS_WI_WINE_H
// Boots Wine inside the app: in-process wineserver thread + ntdll's __wine_main on a
// dedicated pthread, running one Windows program. See docs/m2/first-device-run.md.
//
// Bundle layout (scripts/stage-all.sh, project.yml):
//   WiniOS.app/wine/lib/wine/aarch64-unix/ntdll.so      (signed dylib)
//   WiniOS.app/wine/lib/wine/aarch64-unix/{win32u,wineuikit}.so   (windowed programs; wi_display.h)
//   WiniOS.app/wine/lib/wine/aarch64-unix/winedllcode*            (signed code of the PE DLLs; wi_signed.h)
//   WiniOS.app/wine/lib/wine/aarch64-windows/*.dll
//   WiniOS.app/wine/share/wine/nls/*.nls
//   WiniOS.app/Frameworks/libwineserver_inproc.dylib
//
// Lifetime, bundle with one copy of the unix libraries (scripts/stage-slots.sh 1): one Wine
// launch per app process (the server can start only once, and ntdll is
// one-process-per-address-space). When the Windows program exits, ntdll calls exit(): the
// whole app ends. The launcher registers an atexit handler that writes a final line to the
// log and fsyncs it first.
//
// Lifetime, bundle with several copies ("slots", wi_slots.h, docs/m5/multiprocess.md): the
// program and the processes it starts run in a slot each. When the last one has ended, the
// server is stopped and unloaded, and the session-over callback says whether another program
// can be launched in this app process.

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// What to do with an attached debugger. It is a request: when no debugger is attached at
// launch, every mode becomes the no-JIT mode ("mode: no-jit signed-only" in the log): no
// code cache is primed, only the signed code in the bundle runs (Wine's own modules,
// docs/m3/signed-dlls.md), and BOX64_DYNAREC=0 makes Box64 interpret x86-64 programs.
// The launch fails if the bundle has no signed code either. With a debugger the log says
// "mode: jit attached ...".
typedef enum {
    WI_WINE_JIT_NONE = 0,      // no code cache (Box64 interpreter); native code is still primed on demand
    WI_WINE_JIT_DETACH = 1,    // prime the code cache, then let the debugger go before Wine starts
    WI_WINE_JIT_ATTACHED = 2,  // prime, and keep the debugger attached (hooks can prepare more)
    WI_WINE_JIT_POOL = 3,      // prime a large pool, let the debugger go, and run x64 programs at full JIT
                               // speed out of it (docs/m5/jit-detach.md). Becomes ATTACHED by itself for
                               // programs that need the debugger: imported ARM64
} wi_wine_jit_mode;

typedef struct {
    const char *log_path;      // NULL: Documents/wine-logs/run-<date>-<pid>.log
    const char *winedebug;     // WINEDEBUG value; NULL leaves the environment as is
    int server_debug;          // in-process wineserver debug level (-d<n>), 0 = quiet
    wi_wine_jit_mode jit_mode;
    size_t jit_reserve;        // code-cache bytes primed before Wine starts (0: 8 MB). With the debugger
                               // kept attached the cache grows from there on demand (docs/perf/jit-pool.md)
    size_t jit_max;            // the most the code cache may grow to (0: 640 MB; <= jit_reserve: fixed size)
    size_t jit_chunk;          // bytes primed per growth step (0: 4 MB)
    size_t jit_low_water;      // the next chunk is primed ahead when less room than this is left (0: 3 MB)
    bool jit_fixed;            // prime jit_reserve up front and never grow (always so for WI_WINE_JIT_DETACH)
    bool capture_stdio;        // dup stdout/stderr into the log (default true via wi_wine_default_options)
} wi_wine_options;

wi_wine_options wi_wine_default_options(void);

/// The mode for "attached", "detach", "pool"; WI_WINE_JIT_NONE for anything else (-wine-jit=<name>).
wi_wine_jit_mode wi_wine_jit_mode_named(const char *name);
/// For a setting in the app: from now on a launch that asks for WI_WINE_JIT_ATTACHED gets
/// WI_WINE_JIT_POOL. Off at start. `bytes` is the pool's size, 0: chosen by the kind of program.
/// The launch arguments -wine-jit= and -wine-jit-pool-mb= win over it.
void wi_wine_set_jit_pool(bool on, size_t bytes);
/// True if an x64 program started now gets JIT although no debugger is attached: the pool of an
/// earlier launch in this app run is still there. (With a debugger: wi_jit_debugger_attached().)
bool wi_wine_jit_pool_ready(void);

/// True if the bundle contains ntdll.so, the PE DLLs and the server library.
bool wi_wine_runtime_present(void);

/// Called (on a Wine thread, inside exit()) when the Windows process has ended normally. Return
/// true to keep the app running, for example to show that the program closed; the app must
/// then end with wi_wine_quit(), since Wine can't be launched again in this process. Return
/// false, or set no callback, and the app terminates at once as before. Also called when the
/// Windows process was ended abnormally (a crash, TerminateProcess); the log then holds the reason.
void wi_wine_set_ended_callback(bool (*callback)(void));
/// Valid from inside the ended callback on: true if Windows ended the process abnormally, with
/// its NTSTATUS in *status (0xC0000005 = access violation, ...); false if the program ended by
/// itself (exit code not known).
bool wi_wine_ended_abnormally(unsigned int *status);
/// Ends the app after the Windows process has ended.
void wi_wine_quit(void);
/// Several slots: ends the program and every process it started; the app goes on. The session
/// callback reports the end as usual. Blocks for up to 3 s: not on the main thread. Returns the
/// number of processes still there, or -1 if there is no session that can be ended this way.
int wi_wine_end_session(void);

/// Programs that can be loaded at a time in this app run: the slots in the bundle, or fewer with
/// the launch argument -wine-slots=<n>. 1 = the one-launch way; the ended callback is used then
/// and never the session-over callback.
int wi_wine_slot_count(void);
/// What became of a session, i.e. of a launched program and all processes it started.
typedef struct {
    bool can_launch;           // everything was unloaded: wi_wine_launch_ex() works again
    bool abnormal;             // Windows ended the launched program (a crash), with `ntstatus`
    unsigned int ntstatus;
    int exit_code;
    int processes;             // Windows processes that ran in the session
    char detail[512];          // one line per launch: slot, teardown, or why nothing more can run
} wi_wine_session_result;
/// Called on a background thread when a session is over (2 or more slots).
void wi_wine_set_session_callback(void (*callback)(const wi_wine_session_result *result));
/// Remembers the environment and the current directory; they are put back when the session is
/// over, so that one program's settings don't reach the next. Call before changing either for a
/// run; wi_wine_launch_ex() does it if the caller did not.
void wi_wine_begin_session(void);
/// True if the bundle has signed code for Wine's PE modules (scripts/stage-all.sh),
/// which is what a launch without a debugger needs.
bool wi_wine_signed_code_present(void);

/// Prepares `prefix_dir` for a run: if it has no drive_c, copies the bundled prefix
/// template (WiniOS.app/wine/prefix-template) or creates a minimal prefix
/// (drive_c/windows/system32, dosdevices/c: -> ../drive_c); if it has a drive_c but no
/// registry (a bottle skeleton made by the app), merges the template in without touching
/// existing files. Then, if exe_src is not NULL,
/// copies it to drive_c/<exe_name>. Returns 0, or -1 with wi_wine_error().
int wi_wine_prepare_prefix(const char *prefix_dir, const char *exe_src, const char *exe_name);

/// Starts Wine running `exe_windows_path` (e.g. "C:\\hello.exe") with extra arguments
/// argv[0..argc-1]. Returns 0 once the Wine thread is running, or -1 with wi_wine_error().
int wi_wine_launch(const char *prefix_dir, const char *exe_windows_path,
                   int argc, const char *const *argv);
int wi_wine_launch_ex(const wi_wine_options *opts, const char *prefix_dir,
                      const char *exe_windows_path, int argc, const char *const *argv);

/// True once wi_wine_launch_ex got as far as touching the process for Wine (JIT pool,
/// ntdll.so): from then on there is no JIT test in this process, and a second launch only
/// after a session that ended with can_launch.
bool wi_wine_launch_started(void);

/// Path of the current run's log ("" before a launch).
const char *wi_wine_log_path(void);
/// Last error message ("" if none).
const char *wi_wine_error(void);
/// Appends a "[winios] ..." line to the run log (and stderr when not captured).
void wi_wine_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
#endif
