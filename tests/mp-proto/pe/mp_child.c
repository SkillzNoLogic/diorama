/* MP prototype: child process started by mp_parent.exe */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static char secret[64] = "a string in the child's own .data";

int main(int argc, char **argv)
{
    printf("child: pid %lu, argv[1] \"%s\", kernel32 at %p, CreateEventA at %p\n", GetCurrentProcessId(),
           argc > 1 ? argv[1] : "", GetModuleHandleA("kernel32.dll"), (void *)CreateEventA);
    if (argc > 1 && !strcmp(argv[1], "gui"))
    {
        /* user32 is loaded only here, so that the other modes stay console-only processes
         * (a process that loaded win32u.so can't have its slot unloaded yet, see the doc) */
        HMODULE u32 = LoadLibraryA("user32.dll");
        HWND (WINAPI *pFindWindowA)(const char *, const char *) = (void *)GetProcAddress(u32, "FindWindowA");
        DWORD (WINAPI *pGetWindowThreadProcessId)(HWND, DWORD *) = (void *)GetProcAddress(u32, "GetWindowThreadProcessId");
        LRESULT (WINAPI *pSendMessageA)(HWND, UINT, WPARAM, LPARAM) = (void *)GetProcAddress(u32, "SendMessageA");
        BOOL (WINAPI *pPostMessageA)(HWND, UINT, WPARAM, LPARAM) = (void *)GetProcAddress(u32, "PostMessageA");
        HWND hwnd = pFindWindowA("mp_wnd", NULL);
        DWORD pid = 0, tid;
        COPYDATASTRUCT cds;
        const char text[] = "hello through WM_COPYDATA";
        LRESULT res;
        if (!hwnd) { printf("child: FindWindow failed\n"); return 5; }
        tid = pGetWindowThreadProcessId(hwnd, &pid);
        printf("child: found window %p of process %lu (thread %lu), user32 at %p\n", hwnd, pid, tid, u32);
        fflush(stdout);
        res = pSendMessageA(hwnd, WM_USER + 1, 21, 0);
        printf("child: SendMessage returned %d\n", (int)res);
        pPostMessageA(hwnd, WM_USER + 2, 7, 0);
        cds.dwData = 1; cds.cbData = sizeof(text) - 1; cds.lpData = (void *)text;
        res = pSendMessageA(hwnd, WM_COPYDATA, 0, (LPARAM)&cds);
        printf("child: WM_COPYDATA returned %d\n", (int)res);
        fflush(stdout);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "quick")) { fflush(stdout); return 43; }
    if (argc > 1 && !strcmp(argv[1], "sleep")) { fflush(stdout); Sleep(25000); return 0; }
    HANDLE ready = OpenEventA(EVENT_MODIFY_STATE, FALSE, "Local\\mp_ready");
    HANDLE go = OpenEventA(SYNCHRONIZE, FALSE, "Local\\mp_go");
    HANDLE map = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, "Local\\mp_shared");
    char *mem = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 4096) : NULL;
    if (!ready || !go || !mem) { printf("child: open failed (%p %p %p), error %lu\n", ready, go, mem, GetLastError()); return 3; }
    printf("child: shared section view at %p says \"%s\"\n", mem, mem);
    strcpy(mem, "written by the child");
    void *addr = secret;
    memcpy(mem + 2048, &addr, sizeof(addr));
    fflush(stdout);
    SetEvent(ready);
    WaitForSingleObject(go, 20000);
    printf("child: exiting with 42\n");
    fflush(stdout);
    return 42;
}
