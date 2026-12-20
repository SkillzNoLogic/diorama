#include <windows.h>

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)inst; (void)prev; (void)cmd; (void)show;
    MessageBoxA(NULL, "hello from x86_64 (GUI)", "WiniOS", MB_OK | MB_ICONINFORMATION);
    return 0;
}
