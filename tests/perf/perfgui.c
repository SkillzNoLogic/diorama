/* WiniOS GDI / window-message throughput tests. Docs: docs/perf/benchmarks.md
 *
 * Opens one window (the size and place of tests/pe-gui/wingui.c, so it fits the phone's
 * desktop), runs the tests below and closes it again by itself: no input is needed.
 * Output: "[perf] <name> <value> <unit>" lines on stdout, timed as in perf.c
 * (perf_harness.h; PERF_MS / PERF_FILTER / PERF_VERBOSE work the same way).
 *
 * "_mem" tests draw into a 256 x 256 32-bit DIB section (pure GDI, no display driver);
 * "_win" tests draw on the window's DC, which goes through the window surface and the
 * display driver's flush; the rest are window-manager round trips.
 */
#include "perf_harness.h"

#define MEM_W 256
#define MEM_H 256

static HINSTANCE g_inst;
static HWND g_hwnd;
static HDC g_win, g_mem1, g_mem2;
static HBITMAP g_bmp1, g_bmp2;
static HBRUSH g_brush[4];
static HPEN g_pen;
static uint64_t g_paints, g_app_msgs;
static const WCHAR g_text[] = L"WiniOS perf 0123";
#define TEXT_LEN 16

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            RECT rc = { 8, 8, 168, 56 };
            HDC hdc = BeginPaint(hwnd, &ps);
            FillRect(hdc, &rc, g_brush[g_paints & 3]);
            SetBkMode(hdc, TRANSPARENT);
            TextOutW(hdc, 16, 20, g_text, TEXT_LEN);
            EndPaint(hwnd, &ps);
            g_paints++;
        }
        return 0;
    case WM_APP:
        g_app_msgs++;
        return 0;
    case WM_APP + 1:
        return (LRESULT)(wp + 1);
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static HDC make_mem_dc(HDC ref, HBITMAP *bmp)
{
    BITMAPINFO bi;
    void *bits;
    HDC dc = CreateCompatibleDC(ref);

    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = MEM_W;
    bi.bmiHeader.biHeight = -MEM_H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    if (!dc || !(*bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0))) return NULL;
    SelectObject(dc, *bmp);
    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SelectObject(dc, g_pen);
    SelectObject(dc, g_brush[1]);
    SetBkMode(dc, TRANSPARENT);
    return dc;
}

/* ---- tests: each returns the number of calls that succeeded ---------------------------------- */

static uint64_t fill_rects(HDC dc, uint64_t n)
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        int x = (int)(i * 7 % 160), y = (int)(i * 13 % 160);
        RECT rc = { x, y, x + 64, y + 64 };
        ok += FillRect(dc, &rc, g_brush[i & 3]) != 0;
    }
    return ok;
}

static uint64_t text_outs(HDC dc, uint64_t n)
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++) ok += TextOutW(dc, 4 + (int)(i & 31), 4 + (int)(i & 15) * 14, g_text, TEXT_LEN) != 0;
    return ok;
}

static uint64_t t_fillrect_mem(uint64_t n) { return fill_rects(g_mem1, n); }    /* 64 x 64 solid FillRect */
static uint64_t t_textout_mem(uint64_t n)  { return text_outs(g_mem1, n); }     /* TextOutW, 16 characters */
static uint64_t t_fillrect_win(uint64_t n) { return fill_rects(g_win, n); }
static uint64_t t_textout_win(uint64_t n)  { return text_outs(g_win, n); }

static uint64_t t_shapes_mem(uint64_t n)    /* unit: Rectangle + MoveToEx/LineTo + Ellipse */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        int d = (int)(i & 31);
        ok += Rectangle(g_mem1, 10 + d, 10, 110 + d, 90) != 0;
        MoveToEx(g_mem1, 8, 100 + d, NULL);
        ok += LineTo(g_mem1, 240, 150 - d) != 0;
        ok += Ellipse(g_mem1, 120, 20 + d, 220, 100 + d) != 0;
    }
    return ok;
}

static uint64_t t_bitblt_mem_mem(uint64_t n)    /* 256 x 256 x 32 bpp SRCCOPY between DIB sections (256 KB) */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++) ok += BitBlt(g_mem2, 0, 0, MEM_W, MEM_H, g_mem1, 0, 0, SRCCOPY) != 0;
    return ok;
}

static uint64_t t_bitblt_mem_win(uint64_t n)    /* the same onto the window */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++) ok += BitBlt(g_win, 4, 4, MEM_W, MEM_H, g_mem1, 0, 0, SRCCOPY) != 0;
    return ok;
}

static uint64_t t_paint_roundtrip(uint64_t n)   /* InvalidateRect + UpdateWindow: one WM_PAINT each */
{
    uint64_t i, before = g_paints;
    for (i = 0; i < n; i++)
    {
        InvalidateRect(g_hwnd, NULL, FALSE);
        UpdateWindow(g_hwnd);
    }
    return g_paints - before;
}

static uint64_t t_postmessage_peek(uint64_t n)  /* PostMessage, then PeekMessage + DispatchMessage */
{
    uint64_t i, before = g_app_msgs;
    MSG msg;
    for (i = 0; i < n; i++)
    {
        PostMessageW(g_hwnd, WM_APP, (WPARAM)i, 0);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }
    return g_app_msgs - before;
}

static uint64_t t_sendmessage(uint64_t n)       /* SendMessage to a window of the same thread */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++) ok += SendMessageW(g_hwnd, WM_APP + 1, (WPARAM)i, 0) == (LRESULT)(i + 1);
    return ok;
}

static uint64_t t_getdc_release(uint64_t n)
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        HDC dc = GetDC(g_hwnd);
        if (dc) { ok++; ReleaseDC(g_hwnd, dc); }
    }
    return ok;
}

static uint64_t t_brush_create_delete(uint64_t n)   /* CreateSolidBrush + DeleteObject */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        HBRUSH brush = CreateSolidBrush(RGB(i & 255, (i >> 8) & 255, 64));
        if (brush) { ok++; DeleteObject(brush); }
    }
    return ok;
}

static uint64_t t_window_create_destroy(uint64_t n)     /* a visible child window created and destroyed */
{
    uint64_t i, ok = 0;
    for (i = 0; i < n; i++)
    {
        HWND child = CreateWindowExW(0, L"STATIC", L"x", WS_CHILD | WS_VISIBLE, 280, 200, 40, 20,
                                     g_hwnd, NULL, g_inst, NULL);
        if (child) { ok++; DestroyWindow(child); }
    }
    return ok;
}

static const struct perf_test tests[] = {
    /* name                    function                 first scale unit       */
    { "fillrect_mem",          t_fillrect_mem,          20,   1,    "calls/s" },
    { "textout_mem",           t_textout_mem,           10,   1,    "calls/s" },
    { "shapes_mem",            t_shapes_mem,            5,    3,    "calls/s" },
    { "bitblt_mem_mem",        t_bitblt_mem_mem,        5,    1,    "calls/s" },
    { "fillrect_win",          t_fillrect_win,          20,   1,    "calls/s" },
    { "textout_win",           t_textout_win,           10,   1,    "calls/s" },
    { "bitblt_mem_win",        t_bitblt_mem_win,        5,    1,    "calls/s" },
    { "paint_roundtrip",       t_paint_roundtrip,       5,    1,    "paints/s" },
    { "postmessage_peek",      t_postmessage_peek,      20,   1,    "msgs/s" },
    { "sendmessage",           t_sendmessage,           50,   1,    "msgs/s" },
    { "getdc_release",         t_getdc_release,         10,   1,    "pairs/s" },
    { "brush_create_delete",   t_brush_create_delete,   20,   1,    "pairs/s" },
    { "window_create_destroy", t_window_create_destroy, 2,    1,    "pairs/s" },
};

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    static const COLORREF colors[4] = { RGB(220, 40, 40), RGB(60, 180, 75), RGB(40, 120, 220), RGB(240, 220, 40) };
    WNDCLASSW wc;
    RECT cr;
    MSG msg;
    unsigned i;

    (void)prev; (void)cmd; (void)show;
    g_inst = inst;
    perf_init(__argc, __argv, "gui ");

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"WiniOSPerfWindow";
    if (!RegisterClassW(&wc)) { perf_out("[perf] # RegisterClass failed %lu", GetLastError()); return 2; }
    /* as wingui.c: client area 350 x 273 on the phone, fits a 402 px wide desktop */
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"WiniOS perf", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                             20, 40, 356, 305, NULL, NULL, inst, NULL);
    if (!g_hwnd) { perf_out("[perf] # CreateWindow failed %lu", GetLastError()); return 3; }
    for (i = 0; i < 4; i++) g_brush[i] = CreateSolidBrush(colors[i]);
    g_pen = CreatePen(PS_SOLID, 2, RGB(0, 0, 128));
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_hwnd);
    pump();

    g_win = GetDC(g_hwnd);
    g_mem1 = make_mem_dc(g_win, &g_bmp1);
    g_mem2 = make_mem_dc(g_win, &g_bmp2);
    if (!g_win || !g_mem1 || !g_mem2) { perf_out("[perf] # cannot create the device contexts (error %lu)", GetLastError()); return 4; }
    SelectObject(g_win, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(g_win, TRANSPARENT);
    GetClientRect(g_hwnd, &cr);
    if (perf_verbose)
        perf_out("[perf] # client %ldx%ld, screen %dx%d, %d bpp", cr.right, cr.bottom, GetSystemMetrics(SM_CXSCREEN),
                 GetSystemMetrics(SM_CYSCREEN), GetDeviceCaps(g_win, BITSPIXEL));

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        perf_run(&tests[i]);
        pump();
    }

    ReleaseDC(g_hwnd, g_win);
    perf_finish();
    DestroyWindow(g_hwnd);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) DispatchMessageW(&msg);
    return 0;
}
