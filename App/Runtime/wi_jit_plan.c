// See wi_jit_plan.h.
#include "wi_jit_plan.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

// The most translated code seen in a phone log: 56 MB for a single program, 399 MB for Steam with a
// Unity game (docs/m5/jit-detach.md). A pool that runs out can't be filled up later, so there is room.
#define POOL_DEFAULT ((size_t)128 << 20)
#define POOL_STEAM   ((size_t)512 << 20)
#define POOL_LEAST   ((size_t)16 << 20)

static bool read_at(int fd, void *buf, size_t n, uint64_t off) { return pread(fd, buf, n, (off_t)off) == (ssize_t)n; }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }

// An x86-64 image whose load configuration points to CHPE metadata holds ARM64EC code.
static bool has_arm64ec_code(int fd, uint32_t pe) {
    uint8_t coff[24], opt[112 + 11 * 8], sec[40], ptr[8], size[4];
    if (!read_at(fd, coff, sizeof coff, pe) || !read_at(fd, opt, sizeof opt, pe + 24)) return false;
    if (u16(opt) != 0x20b || u32(opt + 108) <= 10) return false;
    uint32_t rva = u32(opt + 112 + 10 * 8);
    for (unsigned i = 0; rva && i < u16(coff + 6); i++) {
        if (!read_at(fd, sec, sizeof sec, (uint64_t)pe + 24 + u16(coff + 20) + i * 40u)) return false;
        uint32_t va = u32(sec + 12), raw_size = u32(sec + 16);
        if (rva < va || rva - va >= raw_size) continue;
        uint64_t off = (uint64_t)u32(sec + 20) + (rva - va);
        return read_at(fd, size, 4, off) && u32(size) >= 0xd0 &&        // IMAGE_LOAD_CONFIG_DIRECTORY64
               read_at(fd, ptr, 8, off + 0xc8) && (u32(ptr) || u32(ptr + 4));   // .CHPEMetadataPointer
    }
    return false;
}

wi_jit_program wi_jit_program_kind(const char *prefix_dir, const char *exe, const char *pe_dir) {
    char path[1400], own[1400], low[1024];
    if (!exe || !isalpha((unsigned char)exe[0]) || exe[1] != ':' || strlen(exe) >= sizeof low) return WI_JIT_PROGRAM_UNKNOWN;
    size_t n = 0;
    for (; exe[n]; n++) low[n] = exe[n] == '\\' ? '/' : (char)tolower((unsigned char)exe[n]);
    low[n] = 0;
    const char *base = strrchr(low, '/');
    if (!base++) return WI_JIT_PROGRAM_UNKNOWN;

    snprintf(own, sizeof own, "%s/%s", pe_dir, base);
    if (!strncmp(low, "c:/windows/", 11) && access(own, R_OK) == 0) return WI_JIT_PROGRAM_WINE;

    snprintf(path, sizeof path, "%s/dosdevices/%c:%s", prefix_dir, low[0], exe + 2);
    for (char *p = path + strlen(prefix_dir); *p; p++) if (*p == '\\') *p = '/';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return WI_JIT_PROGRAM_UNKNOWN;
    uint8_t dos[64], nt[6];
    wi_jit_program kind = WI_JIT_PROGRAM_UNKNOWN;
    if (read_at(fd, dos, sizeof dos, 0) && dos[0] == 'M' && dos[1] == 'Z' &&
        read_at(fd, nt, sizeof nt, u32(dos + 60)) && !memcmp(nt, "PE\0", 4)) {
        uint16_t machine = u16(nt + 4);
        if (machine == 0x14c || (machine == 0x8664 && !has_arm64ec_code(fd, u32(dos + 60))))
            kind = !strcmp(base, "steam.exe") || strstr(low, "/steamapps/") ? WI_JIT_PROGRAM_STEAM : WI_JIT_PROGRAM_X64;
        else if (machine == 0x8664 || machine == 0xaa64 || machine == 0xa641)
            kind = WI_JIT_PROGRAM_NATIVE;
    }
    close(fd);
    return kind;
}

const char *wi_jit_program_name(wi_jit_program kind) {
    static const char *const names[] = { "x64 program", "Steam", "program of Wine's own", "imported ARM64 program", "unreadable program file" };
    return names[kind];
}

size_t wi_jit_pool_size(wi_jit_program kind, size_t available) {
    if (kind == WI_JIT_PROGRAM_NATIVE || kind == WI_JIT_PROGRAM_UNKNOWN) return 0;
    size_t size = kind == WI_JIT_PROGRAM_STEAM ? POOL_STEAM : POOL_DEFAULT;
    if (available && size > available / 4) size = (available / 4) & ~(((size_t)1 << 20) - 1);
    return size < POOL_LEAST ? POOL_LEAST : size;
}
