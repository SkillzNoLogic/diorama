#ifndef WINIOS_WI_SLOTS_H
#define WINIOS_WI_SLOTS_H
// Several Windows processes in the app's one Unix process ("slots", docs/m5/multiprocess.md).
//
// A slot is a copy of Wine's Unix libraries with install names of its own
// (scripts/stage-slots.sh), so dyld gives it its own globals. One Windows process runs in it;
// when the process has ended, a reaper waits for its threads, lets its ntdll.so unmap what the
// process mapped (__wine_mp_teardown), unloads the libraries and frees the slot.
//
// This file knows slots, threads, signals and the current directory. What a Windows program
// needs from the app (host hooks, display, server, log) is wi_wine.c's, through wi_slots_host.
//
// The unix libraries find their side of the interface with dlsym(RTLD_DEFAULT): winios_mp_spawn,
// winios_mp_process_exit, winios_mp_sigaction, winios_mp_thread_init, winios_mp_cwd_lock (ntdll.so),
// winios_mp_audio_session (winecoreaudio.so).

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/// How one Windows process ended and what became of its slot.
typedef struct {
    int slot;                 // 0..count-1
    int use;                  // 1 = the first process in this slot since the app started
    bool toplevel;            // started by the app, not by another Windows process
    bool abnormal;            // ended by Windows (crash, TerminateProcess), with `ntstatus`
    unsigned int ntstatus;
    int exit_code;            // exit code of a normal end, as Unix reports it
    int threads_left;         // still alive when the reaper gave up (then nothing was unloaded)
    int threads_ms;           // how long it took until the last thread was gone
    int images_left;          // libraries of the slot that dyld did not unload
    bool clean;               // threads gone, memory unmapped, libraries unloaded: slot is free
    char program[256];        // Windows path
    char teardown[320];       // ntdll's own account of what it unmapped
} wi_slot_result;

typedef struct {
    /// Before a process starts in a freshly loaded ntdll.so. Returns 0, or -1: not started.
    int (*prepare)(void *ntdll, const char *slot_dir, int slot);
    /// The process in the slot has ended; its last threads may still be on their way out.
    void (*ending)(int slot);
    /// All threads of the process are gone and its libraries are about to be unloaded: drop every
    /// pointer into them.
    void (*release)(int slot);
    /// After the slot was dealt with. Reaper thread, no lock held. `running` = processes left.
    void (*ended)(const wi_slot_result *result, int running);
    void (*log)(const char *line);
} wi_slots_host;

/// Slots in the bundle's unix library folder, at most `limit` (0: no limit). 1 = no copies, or
/// an ntdll.so without slot support: only the one-program-per-launch way is possible.
int wi_slots_count(const char *unix_dir, int limit);
/// Once per app process, with 2 or more slots.
int wi_slots_init(const char *unix_dir, int count, const wi_slots_host *host);
/// The server's Mach port, which every process started from now on uses.
void wi_slots_set_server_port(unsigned int port);
/// Starts a program of the app's own (argv[0] = "wine", argv[1] = Windows path) on a new thread.
/// `server_fd` is a client connection of the in-process server. argv is copied. 0 or -1.
int wi_slots_start(int server_fd, char *const *argv);
/// Ends every process: `kill_all` has the server send SIGQUIT to their threads. A thread that is
/// inside MoltenVK, Metal, malloc or the app's own code can hold a lock the app needs, so it goes
/// on until it is out of there, for `grace_ms` at most. Returns the number of processes that are
/// still there after that and another second. Not on the main thread, which may hold such locks.
int wi_slots_end_all(int (*kill_all)(void), int grace_ms);
/// Processes running or being torn down.
int wi_slots_busy(void);
/// Records the NTSTATUS of an abnormal end for the calling thread's process.
void wi_slots_note_terminated(unsigned int ntstatus);
/// The slot of the calling thread's Windows process, -1 for other threads.
int wi_slots_current(void);
const char *wi_slots_error(void);

#ifdef __cplusplus
}
#endif
#endif
