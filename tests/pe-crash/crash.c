/* WiniOS robustness test: ways a Windows program can end badly.
 *
 * The way is chosen with the Unix/Windows environment variable WINIOS_CRASH (the device runs
 * pass no command line): -wine-env=WINIOS_CRASH=<mode>
 *   null     write through a NULL pointer on the main thread (unhandled access violation)
 *   stub     call an export Wine doesn't implement (EXCEPTION_WINE_STUB), like a missing DLL function
 *   abort    C abort()
 *   thread   NULL write on a second thread while the main thread waits
 *   exit3    ExitProcess(3) from a second thread
 *   term     TerminateProcess(self, 4)
 *   seh      NULL write caught by __try/__except-style vectored handler, then normal exit (must survive)
 *   gui      create a window first, then NULL write (what happens to the desktop?)
 * Prints "[crash] <mode>: about to ..." first; a line "[crash] survived" means the fault was handled.
 * What matters on the device: the process (the app) must end by itself, quickly, with a reason
 * in wine.log, never hang.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile int *null_ptr;

static LONG CALLBACK veh(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        printf("[crash] vectored handler: access violation at %p, ending cleanly\n",
               e->ExceptionRecord->ExceptionAddress);
        fflush(stdout);
        printf("[crash] survived\n"); fflush(stdout);
        ExitProcess(0);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI thread_null(void *arg) { *null_ptr = 1; return 0; }
static DWORD WINAPI thread_exit(void *arg) { ExitProcess(3); return 0; }

int main(void)
{
    char mode[32] = "null";
    GetEnvironmentVariableA("WINIOS_CRASH", mode, sizeof mode);
    printf("[crash] %s: about to do it\n", mode); fflush(stdout);

    if (!strcmp(mode, "null")) *null_ptr = 1;
    else if (!strcmp(mode, "stub")) {
        /* ntdll.RtlpNotOwnerCriticalSection is a real export that Wine stubs; fall back on a
         * name that cannot exist so that at least the loader path is exercised. */
        HMODULE ole = LoadLibraryA("ole32.dll");
        FARPROC p = ole ? GetProcAddress(ole, "CoRegisterSurrogateEx") : NULL;
        printf("[crash] stub export %p\n", (void *)p); fflush(stdout);
        if (p) ((void (WINAPI *)(void *, void *))p)(NULL, NULL);
        else RaiseException(0x80000100 /* EXCEPTION_WINE_STUB */, EXCEPTION_NONCONTINUABLE, 0, NULL);
    }
    else if (!strcmp(mode, "abort")) abort();
    else if (!strcmp(mode, "thread")) {
        HANDLE t = CreateThread(NULL, 0, thread_null, NULL, 0, NULL);
        WaitForSingleObject(t, 30000);
    }
    else if (!strcmp(mode, "exit3")) {
        HANDLE t = CreateThread(NULL, 0, thread_exit, NULL, 0, NULL);
        WaitForSingleObject(t, 30000);
    }
    else if (!strcmp(mode, "term")) TerminateProcess(GetCurrentProcess(), 4);
    else if (!strcmp(mode, "seh")) {
        AddVectoredExceptionHandler(1, veh);
        *null_ptr = 1;
    }
    else if (!strcmp(mode, "gui")) {
        HWND w = CreateWindowExA(0, "STATIC", "about to crash", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 20, 40, 300, 120, NULL, NULL, NULL, NULL);
        MSG msg; DWORD end = GetTickCount() + 1500;
        while (GetTickCount() < end) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
            Sleep(10);
        }
        printf("[crash] window %p shown, now the NULL write\n", (void *)w); fflush(stdout);
        *null_ptr = 1;
    }
    printf("[crash] %s: still alive after it (unexpected)\n", mode); fflush(stdout);
    return 9;
}
