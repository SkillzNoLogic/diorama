/* WiniOS M4 input test program (docs/m4/input.md).
 *
 * A window that logs, one line per event with milliseconds since start, everything input
 * brings it, so a device run is checked from wine.log with nobody at the phone:
 *   [inputcheck] +1234 key down vk 57 scan 11 ext 0 rep 0 (count 1)
 *   [inputcheck] +1240 raw mouse dx 40 dy -10 flags 0000 data 0
 *   [inputcheck] +1250 move 210 300 / L down / R up / X1 down / wheel -120 / hwheel 120
 *   [inputcheck] +1260 pad0 connected buttons 1000 lt 0 rt 255 lx -32768 ly 0 rx 0 ry 0 (packet 7)
 *   [inputcheck] +1300 pad0 rumble 40000/20000 -> 0 (XInputSetState)
 * Environment:
 *   INPUTCHECK_SECONDS  exit after that many seconds (default 30)
 *   INPUTCHECK_CAPTURE  1: after 1 s confine the cursor to the client area and hide it, as a
 *                       mouse-look game does (the app should switch to relative motion)
 *   INPUTCHECK_FULL     1: a maximized window (default: the work area's upper half)
 * XInput: xinput1_4.dll (else 1_3), all 4 slots polled every 10 ms; on a change of the A
 * button the program sets the rumble motors (A down: 40000/20000, up: 0/0).
 */
#include <windows.h>
#include <xinput.h>
#include <stdarg.h>

static DWORD start_ticks;
static DWORD (WINAPI *pXInputGetState)(DWORD, XINPUT_STATE *);
static DWORD (WINAPI *pXInputSetState)(DWORD, XINPUT_VIBRATION *);
static DWORD (WINAPI *pXInputGetCapabilities)(DWORD, DWORD, XINPUT_CAPABILITIES *);
static XINPUT_STATE last_state[4];
static BOOL last_connected[4];
static int event_count;

static void out(const char *fmt, ...)
{
    char buf[512];
    DWORD written;
    va_list ap;
    int n = wsprintfA(buf, "[inputcheck] +%lu ", GetTickCount() - start_ticks);
    va_start(ap, fmt);
    n += wvsprintfA(buf + n, fmt, ap);
    va_end(ap);
    buf[n++] = '\n';
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, n, &written, NULL);
}

static void log_key(const char *what, WPARAM wp, LPARAM lp)
{
    event_count++;
    out("key %s vk %02x scan %02x ext %d rep %d (count %d)", what, (int)wp, (int)((lp >> 16) & 0xff),
        (int)((lp >> 24) & 1), (int)((lp >> 30) & 1), (int)(lp & 0xffff));
}

static void poll_pads(void)
{
    DWORD i;
    if (!pXInputGetState) return;
    for (i = 0; i < 4; i++)
    {
        XINPUT_STATE s;
        BOOL connected = pXInputGetState(i, &s) == ERROR_SUCCESS;
        if (connected != last_connected[i])
        {
            last_connected[i] = connected;
            if (connected && pXInputGetCapabilities)
            {
                XINPUT_CAPABILITIES caps;
                DWORD rc = pXInputGetCapabilities(i, 0, &caps);
                out("pad%lu connected (caps rc %lu type %d subtype %d rumble %u)", i, rc, caps.Type, caps.SubType,
                    caps.Vibration.wLeftMotorSpeed);
            }
            else out("pad%lu %s", i, connected ? "connected" : "disconnected");
            if (!connected) memset(&last_state[i], 0, sizeof(last_state[i]));
        }
        if (!connected || s.dwPacketNumber == last_state[i].dwPacketNumber) continue;
        event_count++;
        out("pad%lu buttons %04x lt %u rt %u lx %d ly %d rx %d ry %d (packet %lu)", i, s.Gamepad.wButtons,
            s.Gamepad.bLeftTrigger, s.Gamepad.bRightTrigger, s.Gamepad.sThumbLX, s.Gamepad.sThumbLY,
            s.Gamepad.sThumbRX, s.Gamepad.sThumbRY, s.dwPacketNumber);
        if ((s.Gamepad.wButtons ^ last_state[i].Gamepad.wButtons) & XINPUT_GAMEPAD_A && pXInputSetState)
        {
            XINPUT_VIBRATION v;
            BOOL down = !!(s.Gamepad.wButtons & XINPUT_GAMEPAD_A);
            v.wLeftMotorSpeed = down ? 40000 : 0;
            v.wRightMotorSpeed = down ? 20000 : 0;
            out("pad%lu rumble %u/%u -> %lu (XInputSetState)", i, v.wLeftMotorSpeed, v.wRightMotorSpeed, pXInputSetState(i, &v));
        }
        last_state[i] = s;
    }
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_KEYDOWN: log_key("down", wp, lp); return 0;
    case WM_KEYUP: log_key("up", wp, lp); return 0;
    case WM_SYSKEYDOWN: log_key("sysdown", wp, lp); return 0;   /* no DefWindowProc: Alt doesn't open a menu */
    case WM_SYSKEYUP: log_key("sysup", wp, lp); return 0;
    case WM_CHAR: out("char %04x", (int)wp); return 0;
    case WM_MOUSEMOVE: out("move %d %d", (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_LBUTTONDOWN: event_count++; out("L down %d %d", (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_LBUTTONUP: out("L up %d %d", (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_RBUTTONDOWN: event_count++; out("R down %d %d", (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_RBUTTONUP: out("R up %d %d", (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_MBUTTONDOWN: event_count++; out("M down"); return 0;
    case WM_MBUTTONUP: out("M up"); return 0;
    case WM_XBUTTONDOWN: event_count++; out("X%d down", HIWORD(wp)); return TRUE;
    case WM_XBUTTONUP: out("X%d up", HIWORD(wp)); return TRUE;
    case WM_MOUSEWHEEL: event_count++; out("wheel %d", (short)HIWORD(wp)); return 0;
    case WM_MOUSEHWHEEL: event_count++; out("hwheel %d", (short)HIWORD(wp)); return 0;
    case WM_INPUT:
    {
        RAWINPUT raw;
        UINT size = sizeof(raw);
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            raw.header.dwType == RIM_TYPEMOUSE)
        {
            event_count++;
            out("raw mouse dx %ld dy %ld flags %04x buttons %04x data %d", raw.data.mouse.lLastX, raw.data.mouse.lLastY,
                raw.data.mouse.usFlags, raw.data.mouse.usButtonFlags, (short)raw.data.mouse.usButtonData);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
    case WM_KILLFOCUS: out("focus lost"); return 0;
    case WM_SETFOCUS: out("focus"); return 0;
    case WM_TIMER:
        if (wp == 1) poll_pads();
        else if (wp == 2)
        {
            RECT rc;
            POINT tl = {0, 0}, br;
            GetClientRect(hwnd, &rc);
            br.x = rc.right; br.y = rc.bottom;
            ClientToScreen(hwnd, &tl);
            ClientToScreen(hwnd, &br);
            SetRect(&rc, tl.x, tl.y, br.x, br.y);
            out("capture: ClipCursor %ld,%ld-%ld,%ld -> %d, ShowCursor(FALSE) -> %d", rc.left, rc.top, rc.right, rc.bottom,
                ClipCursor(&rc), ShowCursor(FALSE));
            SetCursorPos((tl.x + br.x) / 2, (tl.y + br.y) / 2);
            KillTimer(hwnd, 2);
        }
        else if (wp == 3)
        {
            out("time is up: %d events", event_count);
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        char text[64];
        HDC dc = BeginPaint(hwnd, &ps);
        int n = wsprintfA(text, "inputcheck: %d events", event_count);
        TextOutA(dc, 10, 10, text, n);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        ClipCursor(NULL);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASSA wc = {0};
    RAWINPUTDEVICE rid;
    HMODULE xinput;
    HWND hwnd;
    MSG msg;
    char value[32];
    int seconds = 30;
    RECT work;

    start_ticks = GetTickCount();
    if (GetEnvironmentVariableA("INPUTCHECK_SECONDS", value, sizeof(value))) seconds = atoi(value);
    if (seconds <= 0) seconds = 30;

    if ((xinput = LoadLibraryA("xinput1_4.dll")) || (xinput = LoadLibraryA("xinput1_3.dll")))
    {
        pXInputGetState = (void *)GetProcAddress(xinput, "XInputGetState");
        pXInputSetState = (void *)GetProcAddress(xinput, "XInputSetState");
        pXInputGetCapabilities = (void *)GetProcAddress(xinput, "XInputGetCapabilities");
    }
    out("start: %d s, xinput %s", seconds, xinput ? "loaded" : "MISSING");

    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "inputcheck";
    RegisterClassA(&wc);
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    hwnd = CreateWindowA("inputcheck", "Input check", WS_OVERLAPPEDWINDOW, work.left, work.top,
                         work.right - work.left, (work.bottom - work.top) / 2, NULL, NULL, inst, NULL);
    if (GetEnvironmentVariableA("INPUTCHECK_FULL", value, sizeof(value)) && value[0] == '1') show = SW_MAXIMIZE;
    ShowWindow(hwnd, show == SW_MAXIMIZE ? SW_MAXIMIZE : SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;                      /* mouse */
    rid.dwFlags = 0;
    rid.hwndTarget = hwnd;
    out("raw input mouse: %s", RegisterRawInputDevices(&rid, 1, sizeof(rid)) ? "registered" : "FAILED");

    SetTimer(hwnd, 1, 10, NULL);
    if (GetEnvironmentVariableA("INPUTCHECK_CAPTURE", value, sizeof(value)) && value[0] == '1') SetTimer(hwnd, 2, 1000, NULL);
    SetTimer(hwnd, 3, seconds * 1000, NULL);
    {
        RECT r;
        GetWindowRect(hwnd, &r);
        out("window %ld,%ld-%ld,%ld", r.left, r.top, r.right, r.bottom);
    }

    while (GetMessageA(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    out("bye");
    return 0;
}
