/* pe-smc: x64 code that is rewritten while a dynarec has translations of it (what V8 and .NET do).
 *
 *   smc-x86_64.exe [test]     exit code = number of failures
 *
 * Every test puts small functions into a 16 KB block, runs them until they are translated, changes them
 * with plain stores (no FlushInstructionCache: x86 does not need it) and checks that the new code runs.
 * What differs is the state of the other 4 KB pages of the same 16 KB: an emulator that write-protects
 * 4 KB pages on a host with 16 KB pages misses the store if a neighbour is writable. That was the cause
 * of the restarts of Steam's web helper under box64ec. Docs: docs/m5/exception-loop.md section 12 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define ROUNDS 300
typedef int (*func_t)(void);
static int failures;

/* mov eax, value; ret (padded so that the immediate is 4-byte aligned) */
static void emit(BYTE *p, int value)
{
    static const BYTE nops[3] = { 0x90, 0x90, 0x90 };
    memcpy(p, nops, 3); p[3] = 0xb8; memcpy(p + 4, &value, 4); p[8] = 0xc3;
}
static void patch(BYTE *p, int value) { *(volatile int *)(p + 4) = value; }
static int run(BYTE *p) { int i, r = 0; for (i = 0; i < 20; i++) r = ((func_t)p)(); return r; }
static void report(const char *name, int stale, int total)
{
    printf("%s %-22s %d of %d calls ran stale code\n", stale ? "FAIL" : "PASS", name, stale, total);
    fflush(stdout);
    failures += !!stale;
}
static BYTE *block(DWORD prot)
{
    BYTE *p = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, prot);
    if (!p) { printf("VirtualAlloc failed\n"); exit(99); }
    return p;
}

/* one function per round in page 'page' of an all-RWX block, neighbours untouched */
static void neighbours_rwx(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE);
    int i, page, stale = 0;
    for (page = 0; page < 4; page++)
        for (i = 0; i < ROUNDS; i++)
        {
            BYTE *f = p + page * 0x1000 + 0x40;
            if (!i) emit(f, 0); else patch(f, i);
            stale += run(f) != i;
        }
    report("neighbours_rwx", stale, 4 * ROUNDS);
}

/* the neighbours are data pages (RW), and are written all the time */
static void neighbours_data(void)
{
    BYTE *p = block(PAGE_READWRITE);
    DWORD old;
    int i, stale = 0;
    VirtualProtect(p + 0x1000, 0x1000, PAGE_EXECUTE_READWRITE, &old);
    emit(p + 0x1040, 0);
    for (i = 0; i < ROUNDS; i++)
    {
        patch(p + 0x1040, i);
        p[0] = p[0x2000] = p[0x3000] = i;
        stale += run(p + 0x1040) != i || p[0x2000] != (BYTE)i;
    }
    report("neighbours_data", stale, ROUNDS);
}

/* code in all four pages, one of them is changed */
static void all_pages_code(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE);
    int i, j, stale = 0;
    for (j = 0; j < 4; j++) emit(p + j * 0x1000 + 0x80, j);
    for (i = 0; i < ROUNDS; i++)
    {
        for (j = 0; j < 4; j++) run(p + j * 0x1000 + 0x80);
        patch(p + (i & 3) * 0x1000 + 0x80, i);
        stale += run(p + (i & 3) * 0x1000 + 0x80) != i;
    }
    report("all_pages_code", stale, ROUNDS);
}

/* The page changes from "write-protected" (code in all four 4 KB pages) to "cannot be protected" (a store
 * into page 0 drops that code, so the pages without checked code are writable again) while the block in
 * page 2 is still valid: from then on that block has to notice changes itself. */
static void revalidated(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE);
    int i, j, k, stale = 0;
    for (i = 0; i < ROUNDS; i++)
    {
        for (j = 0; j < 4; j++) emit(p + j * 0x1000 + 0x80, j);
        for (k = 0; k < 3; k++) for (j = 0; j < 4; j++) run(p + j * 0x1000 + 0x80);
        patch(p + 0x80, i);
        stale += run(p + 0x2080) != 2;
        patch(p + 0x2080, i + 1000);
        stale += run(p + 0x2080) != i + 1000;
    }
    report("revalidated", stale, 2 * ROUNDS);
}

/* a function that crosses a 4 KB boundary: the changed bytes are in the second page */
static void crossing(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE), *f = p + 0x2000 - 4;
    int i, stale = 0;
    emit(f, 0);
    for (i = 0; i < ROUNDS; i++) { patch(f, i); stale += run(f) != i; }
    report("crossing", stale, ROUNDS);
}

/* W^X: RW to write, RX to run, one 4 KB page at a time */
static void write_xor_exec(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE);
    DWORD old;
    int i, stale = 0;
    emit(p + 0x1040, 0);
    for (i = 0; i < ROUNDS; i++)
    {
        VirtualProtect(p + 0x1000, 0x1000, PAGE_READWRITE, &old);
        patch(p + 0x1040, i);
        VirtualProtect(p + 0x1000, 0x1000, PAGE_EXECUTE_READ, &old);
        stale += run(p + 0x1040) != i || old != PAGE_READWRITE;
    }
    report("write_xor_exec", stale, ROUNDS);
}

/* page decommitted, committed again and filled with other code */
static void recommit(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE);
    int i, stale = 0;
    for (i = 0; i < ROUNDS; i++)
    {
        emit(p + 0x1040, i);
        stale += run(p + 0x1040) != i;
        VirtualFree(p + 0x1000, 0x1000, MEM_DECOMMIT);
        VirtualAlloc(p + 0x1000, 0x1000, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    }
    report("recommit", stale, ROUNDS);
}

/* the store comes from another thread, handed over with events */
static struct { BYTE *f; int value; HANDLE go, done; } job;
static DWORD WINAPI writer(void *arg)
{
    for (;;)
    {
        WaitForSingleObject(job.go, INFINITE);
        if (job.value < 0) return 0;
        patch(job.f, job.value);
        SetEvent(job.done);
    }
}
static void other_thread(void)
{
    BYTE *p = block(PAGE_EXECUTE_READWRITE);
    HANDLE thread;
    int i, stale = 0;
    job.f = p + 0x3040;
    job.go = CreateEventW(NULL, FALSE, FALSE, NULL);
    job.done = CreateEventW(NULL, FALSE, FALSE, NULL);
    emit(job.f, 0);
    thread = CreateThread(NULL, 0, writer, NULL, 0, NULL);
    for (i = 0; i < ROUNDS; i++)
    {
        job.value = i;
        SetEvent(job.go);
        WaitForSingleObject(job.done, INFINITE);
        stale += run(job.f) != i;
    }
    job.value = -1;
    SetEvent(job.go);
    WaitForSingleObject(thread, INFINITE);
    report("other_thread", stale, ROUNDS);
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*func)(void); } tests[] =
    {
        { "neighbours_rwx", neighbours_rwx }, { "neighbours_data", neighbours_data },
        { "all_pages_code", all_pages_code }, { "revalidated", revalidated },
        { "crossing", crossing },
        { "write_xor_exec", write_xor_exec }, { "recommit", recommit }, { "other_thread", other_thread },
    };
    int i;
    for (i = 0; i < (int)(sizeof(tests) / sizeof(tests[0])); i++)
        if (argc < 2 || !strcmp(argv[1], tests[i].name)) tests[i].func();
    printf("[smc] %d failure(s)\n", failures);
    return failures;
}
