/* 32-bit x86 test program for the WoW64 work (docs/m4/wow64.md).
 * Prints where its own image, stack, heap, TEB/PEB and KUSER_SHARED_DATA are, so a run on the
 * Mac test bed or the phone shows which addresses a 32-bit process got, then exercises a few
 * calls that pass pointers through Wine's wow64 layer (file write/read, VirtualAlloc,
 * GetModuleFileName, a thread). Exit code 0 = every check passed. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static DWORD WINAPI thread_proc(void *arg)
{
    *(volatile LONG *)arg = 0x32323232;
    return 7;
}

int main(void)
{
    int fails = 0;
    char path[MAX_PATH];
    volatile LONG flag = 0;
    DWORD code = 0, n = 0;
    HANDLE h;
    char *mem;
    const volatile ULONG *usd_tick = (const volatile ULONG *)0x7ffe0320; /* TickCountLowDeprecated */
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();

    printf("hello32: 32-bit x86 process, sizeof(void*)=%u\n", (unsigned)sizeof(void *));
    printf("hello32: image %p stack %p teb %p peb %p\n", (void *)GetModuleHandleA(NULL), (void *)&flag,
           (void *)tib, *(void **)((char *)tib + 0x30));
    printf("hello32: kuser NtMajorVersion=%lu tick=%lu\n", *(const volatile ULONG *)0x7ffe026c, *usd_tick);

    GetModuleFileNameA(NULL, path, sizeof(path));
    printf("hello32: module %s\n", path);

    mem = VirtualAlloc(NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    printf("hello32: VirtualAlloc %p\n", (void *)mem);
    if (!mem) fails++; else { memset(mem, 0x5a, 0x10000); VirtualFree(mem, 0, MEM_RELEASE); }

    h = CreateThread(NULL, 0, thread_proc, (void *)&flag, 0, NULL);
    if (h) { WaitForSingleObject(h, 5000); GetExitCodeThread(h, &code); CloseHandle(h); }
    printf("hello32: thread exit %lu flag %08lx\n", code, (unsigned long)flag);
    if (code != 7 || flag != 0x32323232) fails++;

    GetTempPathA(sizeof(path), path);
    strcat(path, "hello32.txt");
    h = CreateFileA(path, GENERIC_WRITE | GENERIC_READ, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        char buf[16] = {0};
        WriteFile(h, "wow64", 5, &n, NULL);
        SetFilePointer(h, 0, NULL, FILE_BEGIN);
        ReadFile(h, buf, 5, &n, NULL);
        CloseHandle(h);
        printf("hello32: file round trip '%s'\n", buf);
        if (strcmp(buf, "wow64")) fails++;
    } else { printf("hello32: CreateFile failed %lu\n", GetLastError()); fails++; }

    printf("hello32: %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    fflush(stdout);
    return fails;
}
