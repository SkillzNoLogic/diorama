/* Shared helpers of the graphics test programs (tests/pe-gfx, docs/m4/graphics.md).
 * Output goes to stdout ("[name] ..."), which the app copies to its log.
 * GFX_FRAMES (environment): frames to render before exiting (default 300).
 * Every program ends with one final line: "[name] ok, N frames, X fps" or
 * "[name] FAIL <call>: <error>". */
#ifndef GFXTEST_H
#define GFXTEST_H

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static const char *gfx_name = "gfx";

static inline void out(const char *fmt, ...)
{
    char buf[1024];
    DWORD written;
    va_list ap;
    int n = snprintf(buf, sizeof(buf), "[%s] ", gfx_name);
    va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof(buf) - n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, n, &written, NULL);
}

static inline void fail(const char *call, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    out("FAIL %s: %s", call, msg);
    ExitProcess(1);
}

static inline int gfx_frames(void)
{
    char v[32];
    DWORD n = GetEnvironmentVariableA("GFX_FRAMES", v, sizeof(v));
    int frames = n && n < sizeof(v) ? atoi(v) : 0;
    return frames > 0 ? frames : 300;
}

/* GFX_EARLY=1: use the graphics API before the first window exists (games often create their
 * device or Vulkan instance first). On iOS that loads the display driver from inside the
 * Vulkan / D3DKMT initialisation (docs/m4/graphics.md, "early" deadlock). */
static inline int gfx_early(void)
{
    char v[8];
    DWORD n = GetEnvironmentVariableA("GFX_EARLY", v, sizeof(v));
    return n && n < sizeof(v) && v[0] != '0';
}

static inline double gfx_now(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

static volatile int gfx_resized, gfx_closed;

static inline LRESULT CALLBACK gfx_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE: gfx_resized = 1; return 0;
    case WM_CLOSE: gfx_closed = 1; return 0;
    case WM_ERASEBKGND: return 1;   /* the GPU draws everything */
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* A visible top-level window with a client area of width x height. */
static inline HWND gfx_window(const char *title, int width, int height)
{
    WNDCLASSA wc = {0};
    RECT rc = {0, 0, width, height};
    HWND hwnd;

    wc.lpfnWndProc = gfx_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.lpszClassName = "gfxtest";
    RegisterClassA(&wc);
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowA("gfxtest", title, WS_OVERLAPPEDWINDOW, 20, 20, rc.right - rc.left, rc.bottom - rc.top,
                         NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) fail("CreateWindowA", "error %lu", GetLastError());
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    return hwnd;
}

static inline void gfx_pump(void)
{
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

/* frame counter: "[name] frame N, X fps" every 60 frames */
struct gfx_counter { double start, last; int frames; };

static inline void gfx_frame_done(struct gfx_counter *c)
{
    double t = gfx_now();
    if (!c->frames) c->start = c->last = t;
    c->frames++;
    if (c->frames % 60 == 0)
    {
        out("frame %d, %.1f fps", c->frames, t > c->last ? 60.0 / (t - c->last) : 0.0);
        c->last = t;
    }
}

static inline void gfx_finish(struct gfx_counter *c)
{
    double t = gfx_now() - c->start;
    out("ok, %d frames, %.1f fps", c->frames, t > 0 && c->frames > 1 ? (c->frames - 1) / t : 0.0);
}

#endif
