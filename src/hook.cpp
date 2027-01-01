// Runs inside each kept app. Swallows focus-loss messages before the app's own
// window procedure sees them, and answers focus queries as if still in front.
#include <windows.h>
#include <commctrl.h>
#include <psapi.h>
#include <set>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "comctl32.lib")

static const UINT_PTR kSubId = 0xF0C5;
static HMODULE g_self;
static UINT g_msgSet, g_msgQuery, g_msgWake, g_msgSleep, g_msgBack;
static volatile bool g_on;
static HWND g_ctrl;            // controller window; if it dies, we go inert
static HWND g_active;          // window we claim is in the foreground
static bool g_usesMouse;       // app has clipped or moved the cursor
static POINT g_frozen;         // cursor position reported while in background
static thread_local HWND t_focus, t_active;

static bool Ours(HWND h) {
    DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId();
}
static bool On() { return g_on && IsWindow(g_ctrl); }
static bool Away() { return On() && !Ours(GetForegroundWindow()); }

// ---- Replacements for polled APIs ----------------------------------------
static HWND WINAPI My_GetForegroundWindow() {
    HWND h = GetForegroundWindow();
    return (On() && !Ours(h) && IsWindow(g_active)) ? g_active : h;
}
static HWND WINAPI My_GetActiveWindow() {
    HWND h = GetActiveWindow();
    return (!h && Away() && IsWindow(t_active)) ? t_active : h;
}
static HWND WINAPI My_GetFocus() {
    HWND h = GetFocus();
    return (!h && Away() && IsWindow(t_focus)) ? t_focus : h;
}
// Typing in another app must not leak into the kept one.
static SHORT WINAPI My_GetAsyncKeyState(int vk) { return Away() ? 0 : GetAsyncKeyState(vk); }
// A game that thinks it is focused must not grab the mouse from the real front app.
static BOOL WINAPI My_ClipCursor(const RECT* r) {
    if (r) g_usesMouse = true;
    return Away() ? TRUE : ClipCursor(r);
}
static BOOL WINAPI My_SetCursorPos(int x, int y) {
    g_usesMouse = true;
    if (Away()) { g_frozen = { x, y }; return TRUE; }
    return SetCursorPos(x, y);
}
static BOOL WINAPI My_GetCursorPos(POINT* p) {
    if (p && g_usesMouse && Away()) { *p = g_frozen; return TRUE; }
    return GetCursorPos(p);
}

struct Patch { void* real; void* mine; };
static Patch g_patches[7];

static void PatchModule(HMODULE m) {
    __try {
        BYTE* b = (BYTE*)m;
        auto nt = (IMAGE_NT_HEADERS*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return;
        for (auto d = (IMAGE_IMPORT_DESCRIPTOR*)(b + dir.VirtualAddress); d->Name; ++d) {
            for (auto t = (IMAGE_THUNK_DATA*)(b + d->FirstThunk); t->u1.Function; ++t) {
                for (auto& p : g_patches) {
                    if ((void*)t->u1.Function != p.real) continue;
                    DWORD old;
                    if (VirtualProtect(&t->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) {
                        t->u1.Function = (ULONG_PTR)p.mine;
                        VirtualProtect(&t->u1.Function, sizeof(void*), old, &old);
                    }
                    break;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void PatchNewModules() {
    static SRWLOCK lock = SRWLOCK_INIT;
    static std::set<HMODULE> done;
    AcquireSRWLockExclusive(&lock);
    if (!g_patches[0].real) {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        #define P(i, f) g_patches[i] = { (void*)GetProcAddress(u, #f), (void*)My_##f }
        P(0, GetForegroundWindow); P(1, GetActiveWindow); P(2, GetFocus);
        P(3, GetAsyncKeyState); P(4, ClipCursor); P(5, SetCursorPos); P(6, GetCursorPos);
        #undef P
    }
    wchar_t win[MAX_PATH]; UINT wl = GetWindowsDirectoryW(win, MAX_PATH);
    HMODULE mods[1024]; DWORD need = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) {
        DWORD n = min(need / (DWORD)sizeof(HMODULE), 1024u);
        for (DWORD i = 0; i < n; ++i) {
            if (mods[i] == g_self || !done.insert(mods[i]).second) continue;
            wchar_t path[MAX_PATH];
            if (!GetModuleFileNameW(mods[i], path, MAX_PATH)) continue;
            if (_wcsnicmp(path, win, wl) == 0) continue;  // leave Windows' own DLLs alone
            PatchModule(mods[i]);
        }
    }
    ReleaseSRWLockExclusive(&lock);
}

// ---- Keep the window where it is while we tell it that it is focused -------
// Apps answer "you are active" by calling SetFocus, which would really activate
// and raise them. Refuse that during the wake-up and briefly after it.
static thread_local HHOOK t_guard;
static thread_local bool t_waking;
static LRESULT CALLBACK GuardProc(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_ACTIVATE || code == HCBT_SETFOCUS || code == HCBT_MINMAX) {
        HWND fg = GetForegroundWindow();
        // No foreground window means a real switch is in progress: let that through.
        if (t_waking || (fg && !Ours(fg))) return 1;
    }
    return CallNextHookEx(nullptr, code, w, l);
}
static void CALLBACK GuardEnd(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    if (t_guard) { UnhookWindowsHookEx(t_guard); t_guard = nullptr; }
}

// ---- Message filtering ----------------------------------------------------
static void ReleaseHeldKeys(HWND top) {
    // The app will never get the key-ups (e.g. Alt from Alt+Tab), so supply them.
    BYTE ks[256];
    if (!GetKeyboardState(ks)) return;
    HWND target = IsWindow(t_focus) ? t_focus : top;
    for (int vk = 8; vk < 255; ++vk) {
        if (!(ks[vk] & 0x80)) continue;
        ks[vk] &= 0x7F;
        if (vk >= VK_LSHIFT && vk <= VK_RMENU) continue;  // covered by the generic keys
        PostMessageW(target, WM_KEYUP, vk, (LPARAM)(0xC0000001u | (MapVirtualKeyW(vk, 0) << 16)));
    }
    SetKeyboardState(ks);
}

static LRESULT CALLBACK SubProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (m == g_msgQuery) return g_on ? 0xF0C5 : 0;
    if (m == g_msgWake) {           // was already in the background when switched on
        if (!Away()) return 0;
        if (!t_guard) {
            t_guard = SetWindowsHookExW(WH_CBT, GuardProc, nullptr, GetCurrentThreadId());
            if (!t_guard) return 0;     // without the guard the window could pop up
            SetTimer(nullptr, 0, 500, GuardEnd);
        }
        t_waking = true;
        DefSubclassProc(h, WM_ACTIVATEAPP, TRUE, 0);
        DefSubclassProc(h, WM_NCACTIVATE, TRUE, 0);
        DefSubclassProc(h, WM_ACTIVATE, WA_ACTIVE, 0);
        HWND f = GetFocus();
        t_active = h;
        t_focus = f ? f : h;
        SendMessageW(t_focus, WM_SETFOCUS, 0, 0);
        t_waking = false;
        return 0;
    }
    if (m == g_msgBack) {           // really in front again: make sure the keyboard has a home
        if (On() && GetForegroundWindow() == h && !GetFocus() && IsWindow(t_focus)) SetFocus(t_focus);
        return 0;
    }
    if (m == g_msgSleep) {          // switched off: tell the app the truth again
        if (Ours(GetForegroundWindow())) return 0;
        if (IsWindow(t_focus)) SendMessageW(t_focus, WM_KILLFOCUS, 0, 0);
        DefSubclassProc(h, WM_NCACTIVATE, FALSE, 0);
        DefSubclassProc(h, WM_ACTIVATE, WA_INACTIVE, 0);
        DefSubclassProc(h, WM_ACTIVATEAPP, FALSE, 0);
        return 0;
    }
    switch (m) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(h, SubProc, id);
        break;
    case WM_ACTIVATE:
        if (LOWORD(w) != WA_INACTIVE) { g_active = t_active = h; break; }
        if (!(l && Ours((HWND)l)) && Away()) {
            t_active = h;
            if (!g_usesMouse || !GetCursorPos(&g_frozen)) GetCursorPos(&g_frozen);
            ClipCursor(nullptr);
            ReleaseHeldKeys(h);
            return 0;
        }
        break;
    case WM_ACTIVATEAPP:
        if (!w && Away()) return 0;
        break;
    case WM_NCACTIVATE:
        if (!w && Away()) return DefSubclassProc(h, m, TRUE, l);
        // Windows may think we were active all along and skip WM_ACTIVATE, so check afterwards.
        if (w && On()) PostMessageW(h, g_msgBack, 0, 0);
        break;
    case WM_SETFOCUS:
        t_focus = h;
        break;
    case WM_KILLFOCUS:
        if (!(w && Ours((HWND)w)) && Away()) return 0;
        break;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == SC_KEYMENU && Away()) return 0;
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

static void Adopt(HWND h) {
    if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId())
        SetWindowSubclass(h, SubProc, kSubId, 0);
}
static BOOL CALLBACK AdoptChild(HWND h, LPARAM) { Adopt(h); return TRUE; }
static BOOL CALLBACK AdoptTop(HWND h, LPARAM) {
    Adopt(h);
    EnumChildWindows(h, AdoptChild, 0);
    return TRUE;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK FkHookProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        auto c = (CWPSTRUCT*)l;
        if (c->message == g_msgSet) {
            if (c->wParam) {
                static bool pinned;
                if (!pinned) {  // subclasses and patches point here: never unload
                    HMODULE x;
                    pinned = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN |
                        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&FkHookProc, &x) != 0;
                }
                if (pinned) {
                    g_ctrl = (HWND)c->lParam;
                    EnumThreadWindows(GetCurrentThreadId(), AdoptTop, 0);
                    PatchNewModules();
                    g_on = true;
                    if (!IsWindow(g_active)) {
                        g_active = c->hwnd;
                        PostMessageW(c->hwnd, g_msgWake, 0, 0);
                    }
                }
            } else if (g_on) {
                g_on = false;
                if (IsWindow(g_active)) PostMessageW(g_active, g_msgSleep, 0, 0);
                g_active = nullptr;
            }
        } else if (g_on && (c->message == WM_SETFOCUS || c->message == WM_ACTIVATE ||
                            c->message == WM_NCACTIVATE)) {
            Adopt(c->hwnd);     // windows created since the last sweep
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) {
        g_self = inst;
        g_msgSet = RegisterWindowMessageW(L"FocusKeeper.Set.1");
        g_msgQuery = RegisterWindowMessageW(L"FocusKeeper.Query.1");
        g_msgWake = RegisterWindowMessageW(L"FocusKeeper.Wake.1");
        g_msgSleep = RegisterWindowMessageW(L"FocusKeeper.Sleep.1");
        g_msgBack = RegisterWindowMessageW(L"FocusKeeper.Back.1");
    }
    return TRUE;
}
