// Which programs may run without the debugger, and with how much memory (App/Runtime/wi_jit_plan.c).
//   plan_test <prefix> <pe dir> <expected kind> <C:\program.exe>...   (prefix with dosdevices/c:)
#include "wi_jit_plan.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define MB ((size_t)1 << 20)

int main(int argc, char **argv) {
    int bad = 0;
    for (int i = 3; i + 1 < argc; i += 2) {
        wi_jit_program kind = wi_jit_program_kind(argv[1], argv[i + 1], argv[2]);
        bool ok = !strcmp(wi_jit_program_name(kind), argv[i]);
        printf("  %s %-46s %s, pool %zu MB\n", ok ? "ok  " : "FAIL", argv[i + 1], wi_jit_program_name(kind), wi_jit_pool_size(kind, 0) / MB);
        bad += !ok;
    }
    bool sizes = wi_jit_pool_size(WI_JIT_PROGRAM_NATIVE, 6000 * MB) == 0 && wi_jit_pool_size(WI_JIT_PROGRAM_UNKNOWN, 0) == 0
        && wi_jit_pool_size(WI_JIT_PROGRAM_STEAM, 6000 * MB) == 512 * MB && wi_jit_pool_size(WI_JIT_PROGRAM_STEAM, 1200 * MB) == 300 * MB
        && wi_jit_pool_size(WI_JIT_PROGRAM_X64, 6000 * MB) == 128 * MB && wi_jit_pool_size(WI_JIT_PROGRAM_X64, 10 * MB) == 16 * MB;
    printf("  %s sizes\n", sizes ? "ok  " : "FAIL");
    return bad || !sizes;
}
