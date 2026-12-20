#ifndef WINIOS_WI_WINE_H
#define WINIOS_WI_WINE_H
// Boots Wine inside the app: in-process wineserver thread + ntdll's __wine_main on a
// dedicated pthread, running one Windows program. See docs/m2/first-device-run.md.
//
// Bundle layout (scripts/stage-wine-runtime.sh, project.yml):
//   WiniOS.app/wine/lib/wine/aarch64-unix/ntdll.so      (signed dylib)
//   WiniOS.app/wine/lib/wine/aarch64-unix/{win32u,wineuikit}.so   (windowed programs; wi_display.h)
//   WiniOS.app/wine/lib/wine/aarch64-windows/*.dll
//   WiniOS.app/wine/share/wine/nls/*.nls
//   WiniOS.app/Frameworks/libwineserver_inproc.dylib
//
// Lifetime: one Wine launch per app process (the server can start only once, and ntdll
// is one-process-per-address-space). When the Windows program exits, ntdll calls
// exit(): the whole app ends. The launcher registers an atexit handler that writes a
// final line to the log and fsyncs it first.

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WI_WINE_JIT_NONE = 0,      // don't touch wi_jit (no debugger / no hooks yet)
    WI_WINE_JIT_DETACH = 1,    // prime the code cache, then let the debugger go before Wine starts
    WI_WINE_JIT_ATTACHED = 2,  // prime, and keep the debugger attached (hooks can prepare more)
} wi_wine_jit_mode;

typedef struct {
    const char *log_path;      // NULL: Documents/wine-logs/run-<date>-<pid>.log
    const char *winedebug;     // WINEDEBUG value; NULL leaves the environment as is
    int server_debug;          // in-process wineserver debug level (-d<n>), 0 = quiet
    wi_wine_jit_mode jit_mode;
    size_t jit_reserve;        // code-cache bytes for wi_jit_init (0: 32 MB)
    bool capture_stdio;        // dup stdout/stderr into the log (default true via wi_wine_default_options)
} wi_wine_options;

wi_wine_options wi_wine_default_options(void);

/// True if the bundle contains ntdll.so, the PE DLLs and the server library.
bool wi_wine_runtime_present(void);

/// Prepares `prefix_dir` for a run: if it has no drive_c, copies the bundled prefix
/// template (WiniOS.app/wine/prefix-template) or creates a minimal prefix
/// (drive_c/windows/system32, dosdevices/c: -> ../drive_c); if it has a drive_c but no
/// registry (a bottle skeleton made by the app), merges the template in without touching
/// existing files. Then, if exe_src is not NULL,
/// copies it to drive_c/<exe_name>. Returns 0, or -1 with wi_wine_error().
int wi_wine_prepare_prefix(const char *prefix_dir, const char *exe_src, const char *exe_name);

/// Starts Wine running `exe_windows_path` (e.g. "C:\\hello.exe") with extra arguments
/// argv[0..argc-1]. Returns 0 once the Wine thread is running (it never returns; the
/// process exits when the program does), or -1 with wi_wine_error().
int wi_wine_launch(const char *prefix_dir, const char *exe_windows_path,
                   int argc, const char *const *argv);
int wi_wine_launch_ex(const wi_wine_options *opts, const char *prefix_dir,
                      const char *exe_windows_path, int argc, const char *const *argv);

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
