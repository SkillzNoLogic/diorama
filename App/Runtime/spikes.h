#ifndef WINIOS_SPIKES_H
#define WINIOS_SPIKES_H

/// M1 feasibility experiments, driven by launch arguments (see DiagnosticReport).
/// All output is appended to the file set with wi_spike_set_log().
void wi_spike_set_log(const char *path);
/// Appends one timestamped line to the log.
void wi_spike_log_line(const char *line);

/// Debugger-assisted JIT write paths. name: mirror, mirror-prime, entry,
/// entry-prime, protect, codecache. Needs an attached debugger running jit_serve.
void wi_spike_run_jit(const char *name);

/// wi_jit API tests (wi_jit_test.c): jitapi, jitapi-grow, jitapi-lazy, prime-bench,
/// prime-modes. The jitapi* ones also run without a debugger, to check the error path.
void wi_jit_run_test(const char *name);

/// Environment checks: page granularity, big reservations, low-4GB mapping,
/// in-process server IPC, process spawning, usable memory. No debugger needed.
void wi_spike_run_env(void);

/// x18 preservation tests (Windows ARM64 TEB register). No debugger needed.
void wi_spike_run_x18(void);
/// Alternatives to x18 for a per-thread TEB pointer (TPIDR_EL0, TPIDRRO_EL0+TSD slot).
void wi_spike_run_tls(void);
/// Signed __TEXT code remapped elsewhere: still executable? No debugger needed.
void wi_spike_run_signed(void);
/// Primed JIT page purged with madvise: still executable? Needs debugger (-spike=purge).
void wi_spike_run_purge(void);
void wi_spike_run_purge_pool(void);
/// TSD slot 6 free on device? Does the bundled Wine ntdll.so dlopen?
void wi_spike_run_winelib(void);
/// In-process wineserver harness on device; output appended to log_path.
void wi_spike_run_inproc(const char *log_path);
void wi_spike_run_machport(void);

#endif
