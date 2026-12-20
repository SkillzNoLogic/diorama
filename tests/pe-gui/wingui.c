/* WiniOS M3 test window: GDI drawing, mouse clicks, keys, a child button, a timer.
 *
 * Everything it sees is written to stdout as one line per event ("[wingui] ..."), so a
 * device run can be checked from wine.log without looking at the screen:
 *   created / paint N / L down x y / L up x y / R down x y / move x y (while a button is
 *   down) / wheel d / key down vk scan / char c / button clicked / tick N / bye
 * Left clicks leave a red square at the click position, right clicks a blue one.
 * The "Close" button (or Esc) ends the program with exit code 0.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>

#define MAX_MARKS 64
#define ID_CLOSE  100
#define ID_TIMER  1

static struct { int x, y; COLORREF color; } marks[MAX_MARKS];
static int mark_count, paint_count, tick_count, click_count;

static void out(const char *fmt, ...)
{
    char buf[256];
    DWORD written;
    va_list ap;
    int n;

    n = wsprintfA(buf, "[wingui] ");
    va_start(ap, fmt);
    n += wvsprintfA(buf + n, fmt, ap);
    va_end(ap);
    buf[n++] = '\n';
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, n, &written, NULL);
}

static void add_mark(HWND hwnd, int x, int y, COLORREF color)
{
    RECT rc = { x - 6, y - 6, x + 7, y + 7 };
    if (mark_count < MAX_MARKS)
    {
        marks[mark_count].x = x;
        marks[mark_count].y = y;
        marks[mark_count].color = color;
        mark_count++;
    }
    InvalidateRect(hwnd, &rc, FALSE);
}

static void paint(HWND hwnd)
{
    static const COLORREF bars[] = { RGB(220, 40, 40), RGB(240, 160, 30), RGB(240, 220, 40), RGB(60, 180, 75),
                                     RGB(40, 120, 220), RGB(140, 70, 200) };
    PAINTSTRUCT ps;
    RECT client, rc;
    HBRUSH brush;
    HPEN pen, old_pen;
    char text[64];
    int i, w;
    HDC hdc = BeginPaint(hwnd, &ps);

    GetClientRect(hwnd, &client);
    w = (client.right - 20) / 6;

    /* colour bars */
    for (i = 0; i < 6; i++)
    {
        SetRect(&rc, 10 + i * w, 10, 10 + (i + 1) * w, 50);
        brush = CreateSolidBrush(bars[i]);
        FillRect(hdc, &rc, brush);
        DeleteObject(brush);
    }

    /* grey ramp */
    for (i = 0; i < 64; i++)
    {
        SetRect(&rc, 10 + i * (client.right - 20) / 64, 56, 10 + (i + 1) * (client.right - 20) / 64, 72);
        brush = CreateSolidBrush(RGB(i * 4, i * 4, i * 4));
        FillRect(hdc, &rc, brush);
        DeleteObject(brush);
    }

    /* shapes: ellipse, rounded rectangle, polygon, lines */
    brush = CreateSolidBrush(RGB(255, 200, 0));
    pen = CreatePen(PS_SOLID, 3, RGB(0, 0, 128));
    old_pen = SelectObject(hdc, pen);
    SelectObject(hdc, brush);
    Ellipse(hdc, 10, 82, 110, 142);
    SelectObject(hdc, GetStockObject(WHITE_BRUSH));
    RoundRect(hdc, 120, 82, 220, 142, 20, 20);
    {
        POINT tri[3] = { { 280, 82 }, { 330, 142 }, { 230, 142 } };
        SelectObject(hdc, GetStockObject(GRAY_BRUSH));
        Polygon(hdc, tri, 3);
    }
    SelectObject(hdc, old_pen);
    DeleteObject(pen);
    DeleteObject(brush);
    for (i = 0; i < 8; i++)
    {
        pen = CreatePen(PS_SOLID, 1, RGB(i * 32, 0, 255 - i * 32));
        old_pen = SelectObject(hdc, pen);
        MoveToEx(hdc, 10, 150 + i * 4, NULL);
        LineTo(hdc, client.right - 10, 150 + (7 - i) * 4);
        SelectObject(hdc, old_pen);
        DeleteObject(pen);
    }

    /* text (needs fonts; harmless without) */
    SetBkMode(hdc, TRANSPARENT);
    wsprintfA(text, "clicks: %d   ticks: %d", click_count, tick_count);
    TextOutA(hdc, 10, 186, text, lstrlenA(text));

    /* the timer-driven square */
    SetRect(&rc, 10, 206, client.right - 10, 218);
    FillRect(hdc, &rc, GetStockObject(LTGRAY_BRUSH));
    i = 10 + (tick_count * 8) % (client.right - 32);
    SetRect(&rc, i, 206, i + 12, 218);
    FillRect(hdc, &rc, GetStockObject(BLACK_BRUSH));

    /* click marks */
    for (i = 0; i < mark_count; i++)
    {
        SetRect(&rc, marks[i].x - 6, marks[i].y - 6, marks[i].x + 7, marks[i].y + 7);
        brush = CreateSolidBrush(marks[i].color);
        FillRect(hdc, &rc, brush);
        DeleteObject(brush);
    }

    EndPaint(hwnd, &ps);
    if (++paint_count <= 3 || !(paint_count % 50)) out("paint %d", paint_count);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp);

    switch (msg)
    {
    case WM_CREATE:
        CreateWindowA("BUTTON", "Close", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 10, 226, 100, 30,
                      hwnd, (HMENU)ID_CLOSE, ((CREATESTRUCTA *)lp)->hInstance, NULL);
        SetTimer(hwnd, ID_TIMER, 250, NULL);
        out("created");
        return 0;
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_LBUTTONDOWN:
        click_count++;
        out("L down %d %d", x, y);
        add_mark(hwnd, x, y, RGB(230, 30, 30));
        SetCapture(hwnd);
        return 0;
    case WM_LBUTTONUP:
        out("L up %d %d", x, y);
        ReleaseCapture();
        return 0;
    case WM_RBUTTONDOWN:
        click_count++;
        out("R down %d %d", x, y);
        add_mark(hwnd, x, y, RGB(30, 60, 230));
        return 0;
    case WM_RBUTTONUP:
        out("R up %d %d", x, y);
        return 0;
    case WM_MOUSEMOVE:
        if (wp & MK_LBUTTON)
        {
            out("move %d %d", x, y);
            add_mark(hwnd, x, y, RGB(250, 150, 150));
        }
        return 0;
    case WM_MOUSEWHEEL:
        out("wheel %d", (short)HIWORD(wp));
        return 0;
    case WM_KEYDOWN:
        out("key down vk %02x scan %02x", (int)wp, (int)((lp >> 16) & 0xff));
        if (wp == VK_ESCAPE) DestroyWindow(hwnd);
        return 0;
    case WM_CHAR:
        out("char %02x", (int)wp);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_CLOSE)
        {
            out("button clicked");
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_TIMER:
        {
            RECT rc, client;
            GetClientRect(hwnd, &client);
            SetRect(&rc, 10, 186, client.right - 10, 218);
            tick_count++;
            if (!(tick_count % 20)) out("tick %d", tick_count);
            InvalidateRect(hwnd, &rc, TRUE);
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER);
        out("bye (clicks %d, paints %d, ticks %d)", click_count, paint_count, tick_count);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc = {0};
    HWND hwnd;
    MSG msg;

    (void)prev; (void)cmd; (void)show;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "WiniOSTestWindow";
    if (!RegisterClassA(&wc)) { out("RegisterClass failed %lu", GetLastError()); return 2; }

    /* client area 340 x 266; fits a 402 px wide desktop (iPhone portrait, scale 1) */
    hwnd = CreateWindowExA(0, wc.lpszClassName, "WiniOS test window",
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                           20, 40, 356, 305, NULL, NULL, inst, NULL);
    if (!hwnd) { out("CreateWindow failed %lu", GetLastError()); return 3; }
    {
        RECT wr, cr;
        POINT origin = { 0, 0 };
        GetWindowRect(hwnd, &wr);
        GetClientRect(hwnd, &cr);
        ClientToScreen(hwnd, &origin);
        out("window %ld,%ld-%ld,%ld client %ldx%ld at screen %ld,%ld, screen %dx%d", wr.left, wr.top, wr.right,
            wr.bottom, cr.right, cr.bottom, origin.x, origin.y, GetSystemMetrics(SM_CXSCREEN),
            GetSystemMetrics(SM_CYSCREEN));
    }
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    while (GetMessageA(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return (int)msg.wParam;
}
