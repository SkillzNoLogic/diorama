#include "winios_runtime.h"
#include "wi_jit.h"

#include <libkern/OSCacheControl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// csops() is a public kernel syscall without a public SDK header.
extern int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);
#define CS_OPS_STATUS 0
#define CS_DEBUGGED 0x10000000

uint32_t wi_codesign_flags(void) {
    uint32_t flags = 0;
    if (csops(getpid(), CS_OPS_STATUS, &flags, sizeof(flags)) != 0) return 0;
    return flags;
}

bool wi_process_is_debugged(void) {
    return (wi_codesign_flags() & CS_DEBUGGED) != 0;
}

wi_jit_result wi_jit_selftest(void) {
    if (!wi_process_is_debugged()) return WI_JIT_NOT_DEBUGGED;

    size_t size = (size_t)getpagesize();
    void *page = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (page == MAP_FAILED) return WI_JIT_MMAP_FAILED;

    // mov w0, #42 ; ret
    static const uint32_t code[] = { 0x52800540, 0xd65f03c0 };
    memcpy(page, code, sizeof(code));

    if (mprotect(page, size, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, size);
        return WI_JIT_MPROTECT_FAILED;
    }
    sys_icache_invalidate(page, sizeof(code));

    int (*fn)(void) = (int (*)(void))page;
    int value = fn();
    munmap(page, size);
    return value == 42 ? WI_JIT_OK : WI_JIT_WRONG_RESULT;
}

// Both go through the universal brk #0xf00d trap with WiniOS-only command
// numbers (see wi_jit.h); only scripts/lldb_wait_attach.py answers them.
void *wi_dbg_alloc(uint64_t size, uint64_t perms) {
    return (void *)(uintptr_t)wi_jit_trap(WI_JIT_CMD_ALLOC, size, perms, 0);
}

int wi_dbg_copy(void *dst, const void *src, uint64_t len) {
    return (int)wi_jit_trap(WI_JIT_CMD_COPY, (uint64_t)(uintptr_t)dst, (uint64_t)(uintptr_t)src, len);
}

int wi_call_code(void *code, uint64_t len) {
    sys_icache_invalidate(code, (size_t)len);
    int (*fn)(void) = (int (*)(void))code;
    return fn();
}

bool wi_runtime_available(const char *bundle_path) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/Frameworks/wine", bundle_path);
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int wi_runtime_launch(const char *prefix_path, const char *exe_path,
                      char *err, int err_len) {
    (void)prefix_path;
    (void)exe_path;
    snprintf(err, (size_t)err_len,
             "The Wine runtime isn't built for iOS yet (milestone M2 in docs/ROADMAP.md).");
    return -1;
}
