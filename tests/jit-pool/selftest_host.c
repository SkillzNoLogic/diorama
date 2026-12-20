// Runs the DEVICE self-tests (App/Runtime/wi_jit_test.c: -spike=jitapi, jitapi-grow,
// jitapi-lazy, prime-modes) on the Mac, against the real wi_jit.c with a fake debugger,
// so a mistake in the test code itself is found before a device run is spent on it.
// The output is what Documents/selftest.txt shows on the phone (timings aside).
#include "wi_jit.h"
#include "spikes.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static atomic_bool attached = true;
static atomic_int in_trap, failures;

bool wi_process_is_debugged(void) { return true; }
bool wi_jit_test_traced(void) { return atomic_load(&attached); }
void wi_spike_log_line(const char *line) {
    printf("%s\n", line);
    if (strstr(line, "FAILED") || strstr(line, "not available")) atomic_fetch_add(&failures, 1);
}

uint64_t wi_jit_test_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    (void)a2;
    if (!atomic_load(&attached)) { printf("FAIL: trap 0x%llx after the debugger left\n", (unsigned long long)cmd); _exit(1); }
    if (atomic_fetch_add(&in_trap, 1)) { printf("FAIL: two traps in flight\n"); _exit(1); }
    uint64_t r = a0;
    if (cmd == WI_JIT_CMD_PING) r = WI_JIT_PING_REPLY;
    else if (cmd == WI_JIT_CMD_PRIME_MODE) r = WI_JIT_PRIME_MODE_REPLY + a0;
    else if (cmd == WI_JIT_CMD_DETACH) atomic_store(&attached, false);
    else if (cmd == WI_JIT_CMD_PREPARE) {
        if (!a0) { printf("FAIL: debugger-allocated prepare is not faked\n"); _exit(1); }
        usleep((useconds_t)(a1 / WI_JIT_PAGE) * 20);   // 20 us per page
    }
    atomic_fetch_sub(&in_trap, 1);
    return r;
}

int main(int argc, char **argv) {
    wi_jit_run_test(argc > 1 ? argv[1] : "jitapi-grow");
    return atomic_load(&failures) != 0;
}
