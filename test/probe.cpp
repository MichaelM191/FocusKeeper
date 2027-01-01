// Test window: logs every focus change it is told about, and polls focus on a
// tight background loop. Usage: probe <log file>
#include <windows.h>
#include <stdio.h>
#include <shellapi.h>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
static FILE* f; static HWND g, e; static volatile LONG polls, lost;
static DWORD WINAPI Poll(void*) {
    for (;;) { InterlockedIncrement(&polls); if (GetForegroundWindow() != g) InterlockedIncrement(&lost); Sleep(0); }
}
static void Log(const char* s, int v) { fprintf(f, "%lu %s %d\n", GetTickCount(), s, v); fflush(f); }
static WNDPROC oldEdit;
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) Log("child-focus", m == WM_SETFOCUS);
    return CallWindowProcW(oldEdit, h, m, w, l);
}
static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ACTIVATE: Log("activate", LOWORD(w)); if (LOWORD(w)) SetFocus(e); return 0;
    case WM_ACTIVATEAPP: Log("activateapp", (int)w); break;
    case WM_NCACTIVATE: Log("ncactivate", (int)w); break;
    case WM_TIMER: {
        LONG p = InterlockedExchange(&polls, 0), x = InterlockedExchange(&lost, 0);
        fprintf(f, "%lu poll n=%ld lost=%ld getfocus=%d\n", GetTickCount(), p, x, GetFocus() == e); fflush(f); break; }
    case WM_DESTROY: PostQuitMessage(0); break;
    }
    return DefWindowProcW(h, m, w, l);
}
int WINAPI wWinMain(HINSTANCE i, HINSTANCE, PWSTR, int) {
    int n; auto a = CommandLineToArgvW(GetCommandLineW(), &n);
    _wfopen_s(&f, a[1], L"w");
    WNDCLASSW c = {}; c.lpfnWndProc = Proc; c.hInstance = i; c.lpszClassName = L"FkProbe"; RegisterClassW(&c);
    g = CreateWindowW(L"FkProbe", L"FocusKeeper test probe", WS_OVERLAPPEDWINDOW, 80, 80, 320, 160, 0, 0, i, 0);
    e = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE, 5, 5, 200, 24, g, 0, i, 0);
    oldEdit = (WNDPROC)SetWindowLongPtrW(e, GWLP_WNDPROC, (LONG_PTR)EditProc);
    ShowWindow(g, SW_SHOW); SetForegroundWindow(g); SetTimer(g, 1, 500, 0);
    CreateThread(0, 0, Poll, 0, 0, 0);
    MSG m; while (GetMessageW(&m, 0, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
}
