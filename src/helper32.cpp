// 32-bit apps can only be hooked from a 32-bit process; this does that on request.
// Usage: helper <controller pid> <dll path>
#include <windows.h>
#include <shellapi.h>
#include <map>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")

static HOOKPROC g_proc;
static HMODULE g_dll;
static std::map<DWORD, HHOOK> g_hooks;

// WM_APP+1: hook thread wParam -> 0 or error code. WM_APP+2: unhook thread wParam.
static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_APP + 1) {
        if (g_hooks.count((DWORD)w)) return 0;
        HHOOK k = SetWindowsHookExW(WH_CALLWNDPROC, g_proc, g_dll, (DWORD)w);
        if (!k) return GetLastError();
        g_hooks[(DWORD)w] = k;
        return 0;
    }
    if (m == WM_APP + 2) {
        auto it = g_hooks.find((DWORD)w);
        if (it != g_hooks.end()) { UnhookWindowsHookEx(it->second); g_hooks.erase(it); }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    int argc; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc < 3) return 1;
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, _wtoi(argv[1]));
    g_dll = LoadLibraryW(argv[2]);
    if (!parent || !g_dll) return 2;
    g_proc = (HOOKPROC)GetProcAddress(g_dll, "FkHookProc");
    if (!g_proc) g_proc = (HOOKPROC)GetProcAddress(g_dll, "_FkHookProc@12");
    if (!g_proc) return 3;
    WNDCLASSW wc = {}; wc.lpfnWndProc = Proc; wc.hInstance = inst; wc.lpszClassName = L"FocusKeeperHelper32";
    RegisterClassW(&wc);
    CreateWindowW(wc.lpszClassName, argv[1], 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    for (;;) {
        if (MsgWaitForMultipleObjects(1, &parent, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0) break;
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    }
    for (auto& k : g_hooks) UnhookWindowsHookEx(k.second);
    return 0;
}
