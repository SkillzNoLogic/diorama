/* MP prototype: parent process. Starts mp_child.exe with CreateProcess and talks to it
 * through a named event, a named shared section, ReadProcessMemory and its exit code. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static LRESULT CALLBACK wndproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    if (msg == WM_USER + 1) { printf("parent: window got WM_USER+1(%d) from another process, returns %d\n", (int)wp, (int)wp * 2); fflush(stdout); return wp * 2; }
    if (msg == WM_USER + 2) { printf("parent: window got posted WM_USER+2(%d)\n", (int)wp); fflush(stdout); return 0; }
    if (msg == WM_COPYDATA)
    {
        COPYDATASTRUCT *cds = (COPYDATASTRUCT *)lp;
        printf("parent: WM_COPYDATA from another process: \"%.*s\"\n", (int)cds->cbData, (char *)cds->lpData);
        fflush(stdout);
        return 1;
    }
    return DefWindowProcA( hwnd, msg, wp, lp );
}

static LONG veh_calls;
static LONG CALLBACK veh( EXCEPTION_POINTERS *ptrs )
{
    if (ptrs->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) InterlockedIncrement( &veh_calls );
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char **argv)
{
    char cmd[MAX_PATH + 32], dir[MAX_PATH], *p;
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD r, code = 0;
    SIZE_T got = 0;
    char remote[64] = "";
    void *remote_addr;

    if (argc > 1 && !strncmp(argv[1], "spawn", 5))
    {
        /* memory test: N idle children next to an idle parent */
        int i, n = atoi(argv[1] + 5);
        GetModuleFileNameA(NULL, dir, sizeof(dir));
        if ((p = strrchr(dir, '\\'))) *p = 0;
        snprintf(cmd, sizeof(cmd), "\"%s\\mp_child.exe\" sleep", dir);
        for (i = 0; i < n; i++)
            if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
                printf("parent: CreateProcess %d failed, error %lu\n", i, GetLastError());
        printf("parent: %d idle children started\n", n);
        fflush(stdout);
        Sleep(20000);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "gui"))
    {
        /* window messages between processes: both load user32/win32u (own win32u.so copy each) */
        WNDCLASSA wc = { 0 };
        MSG msg;
        HWND hwnd;
        wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "mp_wnd";
        RegisterClassA(&wc);
        hwnd = CreateWindowA("mp_wnd", "mp parent", WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, NULL, NULL, NULL, NULL);
        printf("parent: window %p created, user32 at %p\n", hwnd, GetModuleHandleA("user32.dll"));
        GetModuleFileNameA(NULL, dir, sizeof(dir));
        if ((p = strrchr(dir, '\\'))) *p = 0;
        snprintf(cmd, sizeof(cmd), "\"%s\\mp_child.exe\" gui", dir);
        fflush(stdout);
        if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        { printf("parent: CreateProcess failed, error %lu\n", GetLastError()); return 1; }
        for (;;)
        {
            r = MsgWaitForMultipleObjects(1, &pi.hProcess, FALSE, 20000, QS_ALLINPUT);
            if (r != WAIT_OBJECT_0 + 1) break;
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        }
        GetExitCodeProcess(pi.hProcess, &code);
        printf("parent: child %s, exit code %lu\n", r == WAIT_OBJECT_0 ? "ended" : "TIMEOUT", code);
        fflush(stdout);
        DestroyWindow(hwnd);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "twice"))
    {
        /* slot reuse: two children one after the other */
        int i;
        GetModuleFileNameA(NULL, dir, sizeof(dir));
        if ((p = strrchr(dir, '\\'))) *p = 0;
        snprintf(cmd, sizeof(cmd), "\"%s\\mp_child.exe\" quick", dir);
        for (i = 0; i < 3; i++)
        {
            if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
            { printf("parent: CreateProcess %d failed, error %lu\n", i, GetLastError()); return 1; }
            WaitForSingleObject(pi.hProcess, 20000);
            GetExitCodeProcess(pi.hProcess, &code);
            printf("parent: child %d (pid %lu) exited with %lu\n", i, pi.dwProcessId, code);
            fflush(stdout);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            Sleep(500);  /* let the launcher unload the ended child's slot */
        }
        return 0;
    }
    printf("parent: pid %lu, kernel32 at %p, CreateEventA at %p\n", GetCurrentProcessId(),
           GetModuleHandleA("kernel32.dll"), (void *)CreateEventA);
    HANDLE ready = CreateEventA(NULL, TRUE, FALSE, "Local\\mp_ready");
    HANDLE go = CreateEventA(NULL, TRUE, FALSE, "Local\\mp_go");
    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 4096, "Local\\mp_shared");
    char *mem = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 4096);
    strcpy(mem, "written by the parent");
    printf("parent: shared section view at %p\n", mem);

    GetModuleFileNameA(NULL, dir, sizeof(dir));
    if ((p = strrchr(dir, '\\'))) *p = 0;
    snprintf(cmd, sizeof(cmd), "\"%s\\mp_child.exe\" hello", dir);
    fflush(stdout);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        printf("parent: CreateProcess failed, error %lu\n", GetLastError());
        return 1;
    }
    printf("parent: CreateProcess ok, child pid %lu tid %lu\n", pi.dwProcessId, pi.dwThreadId);
    fflush(stdout);
    r = WaitForSingleObject(ready, 20000);
    printf("parent: child set the named event: %s\n", r == WAIT_OBJECT_0 ? "yes" : "NO (timeout)");
    printf("parent: shared section now says \"%s\"\n", mem);
    memcpy(&remote_addr, mem + 2048, sizeof(remote_addr));
    if (ReadProcessMemory(pi.hProcess, remote_addr, remote, sizeof(remote) - 1, &got))
        printf("parent: ReadProcessMemory(child, %p) = \"%s\"\n", remote_addr, remote);
    else
        printf("parent: ReadProcessMemory failed, error %lu\n", GetLastError());
    fflush(stdout);
    SetEvent(go);
    r = WaitForSingleObject(pi.hProcess, 20000);
    GetExitCodeProcess(pi.hProcess, &code);
    printf("parent: child process handle signalled: %s, exit code %lu\n",
           r == WAIT_OBJECT_0 ? "yes" : "NO (timeout)", code);
    if (argc > 1 && !strcmp(argv[1], "fault"))
    {
        /* a handled access violation in the parent, after the child's ntdll copy installed
         * its signal handlers: needs per-process signal routing */
        AddVectoredExceptionHandler( 1, veh );
        printf("parent: IsBadReadPtr(0x1234) = %d (1 = fault handled by SEH)\n", IsBadReadPtr((void *)0x1234, 1));
        printf("parent: its vectored handler saw %ld access violation(s) (expected 1)\n", veh_calls);
        fflush(stdout);
    }
    printf("parent: still running after the child ended; exiting with 7\n");
    fflush(stdout);
    return 7;
}
