/* MP-0 harness (Mac only): child process started by mp_parent.exe, or run on its own as a
 * top-level program (modes quick, threads, window) for the start/exit cycle tests. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static char secret[64] = "a string in the child's own .data";

static DWORD WINAPI sleeper( void *arg )
{
    Sleep(INFINITE);
    return 0;
}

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
    if (argc > 1 && !strcmp(argv[1], "threads"))
    {
        /* a process that ends while 3 more threads are still running (ExitProcess kills them) */
        int i;
        for (i = 0; i < 3; i++) CreateThread(NULL, 0, sleeper, NULL, 0, NULL);
        Sleep(100);
        printf("child: 4 threads, exiting with 45\n");
        fflush(stdout);
        return 45;
    }
    if (argc > 1 && !strcmp(argv[1], "window"))
    {
        /* a GUI process on its own: loads user32/win32u (and the display driver) */
        HMODULE u32 = LoadLibraryA("user32.dll");
        ATOM (WINAPI *pRegisterClassA)(const WNDCLASSA *) = (void *)GetProcAddress(u32, "RegisterClassA");
        HWND (WINAPI *pCreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID) = (void *)GetProcAddress(u32, "CreateWindowExA");
        BOOL (WINAPI *pDestroyWindow)(HWND) = (void *)GetProcAddress(u32, "DestroyWindow");
        BOOL (WINAPI *pPeekMessageA)(MSG *, HWND, UINT, UINT, UINT) = (void *)GetProcAddress(u32, "PeekMessageA");
        LRESULT (WINAPI *pDispatchMessageA)(const MSG *) = (void *)GetProcAddress(u32, "DispatchMessageA");
        WNDCLASSA wc = { 0 };
        MSG msg;
        HWND hwnd;
        wc.lpfnWndProc = (WNDPROC)GetProcAddress(u32, "DefWindowProcA");
        wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "mp_child_wnd";
        pRegisterClassA(&wc);
        hwnd = pCreateWindowExA(0, "mp_child_wnd", "mp child", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100, NULL, NULL, NULL, NULL);
        while (pPeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) pDispatchMessageA(&msg);
        printf("child: window %p created and destroyed: %d, exiting with 44\n", hwnd, hwnd && pDestroyWindow(hwnd));
        fflush(stdout);
        return 44;
    }
    if (argc > 2 && !strcmp(argv[1], "dirs"))
    {
        /* list one directory 300 times; every listing must give the same entries. The unix
         * cwd is shared by all processes and NtQueryDirectoryFile fchdir()s into the directory */
        WIN32_FIND_DATAA fd;
        char pattern[MAX_PATH];
        int i, n, first = -1, bad = 0;
        HANDLE h;
        snprintf(pattern, sizeof(pattern), "%s\\*", argv[2]);
        for (i = 0; i < 300; i++)
        {
            n = 0;
            if ((h = FindFirstFileA(pattern, &fd)) != INVALID_HANDLE_VALUE)
            {
                do n++; while (FindNextFileA(h, &fd));
                FindClose(h);
            }
            if (first == -1) first = n;
            else if (n != first) bad++;
        }
        printf("child: %s: %d entries, %d of 300 listings differed\n", argv[2], first, bad);
        fflush(stdout);
        return bad ? 1 : 0;
    }
    if (argc > 1 && !strcmp(argv[1], "sleep4"))
    {
        int i;
        for (i = 0; i < 3; i++) CreateThread(NULL, 0, sleeper, NULL, 0, NULL);
        printf("child: 4 threads, sleeping until killed\n");
        fflush(stdout);
        Sleep(30000);
        return 0;
    }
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
