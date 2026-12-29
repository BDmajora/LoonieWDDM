#include <windows.h>
int WINAPI WinMain(HINSTANCE i, HINSTANCE p, LPSTR c, int s) {
    WNDCLASSA w = {0}; MSG m; DWORD t; HWND h;
    w.lpfnWndProc = DefWindowProcA; w.hInstance = i; w.lpszClassName = "hungwin"; w.hbrBackground = (HBRUSH)6; RegisterClassA(&w);
    h = CreateWindowA("hungwin", "hungwin", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 400, 300, 0, 0, i, 0); SetForegroundWindow(h);
    t = GetTickCount(); while (GetTickCount() - t < 1500) { while (PeekMessageA(&m, 0, 0, 0, 1)) DispatchMessageA(&m); Sleep(10); }
    Sleep(12500);
    t = GetTickCount(); while (GetTickCount() - t < 1500) { while (PeekMessageA(&m, 0, 0, 0, 1)) DispatchMessageA(&m); Sleep(10); }
    return 0; }
