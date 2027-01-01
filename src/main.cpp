// FocusKeeper: tick apps in the list and they keep believing they are focused.
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using std::wstring;
struct App { wstring title; std::vector<HWND> wins; };          // wins in z-order
struct Hooked { HHOOK local; bool is32; HWND win; wstring exe; };

static HWND g_wnd, g_list, g_note, g_helper;
static UINT g_msgSet, g_msgQuery;
static HMODULE g_dll; static HOOKPROC g_proc;
static wstring g_ini, g_dll32, g_helperExe;
static std::set<wstring> g_picked;                               // lower-case exe names
static std::map<DWORD, Hooked> g_hooks;                          // by thread id
static std::map<wstring, wstring> g_status;
static bool g_filling;

// Games whose anti-cheat treats a loaded DLL as cheating. Never touch these.
static const wchar_t* kBlocked[] = {
    L"valorant.exe", L"valorant-win64-shipping.exe", L"leagueclient.exe", L"league of legends.exe",
    L"robloxplayerbeta.exe", L"fortniteclient-win64-shipping.exe", L"cs2.exe", L"csgo.exe",
    L"r5apex.exe", L"r5apex_dx12.exe", L"cod.exe", L"overwatch.exe", L"rainbowsix.exe",
    L"rustclient.exe", L"escapefromtarkov.exe", L"tslgame.exe", L"destiny2.exe",
    L"genshinimpact.exe", L"gta5.exe", L"gta5_enhanced.exe", L"eldenring.exe", L"dota2.exe",
    L"faceitclient.exe", L"deadbydaylight-win64-shipping.exe" };

static bool Blocked(const wstring& e) {
    for (auto b : kBlocked) if (e == b) return true;
    return false;
}

static wstring ExeOf(HWND h, bool* is32 = nullptr) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (!pid || pid == GetCurrentProcessId()) return L"";
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return L"";
    wchar_t path[MAX_PATH * 2]; DWORD n = MAX_PATH * 2; wstring r;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        r = path; r = r.substr(r.find_last_of(L'\\') + 1);
        CharLowerW(r.data());
    }
    if (is32) { BOOL w = FALSE; IsWow64Process(p, &w); *is32 = w; }
    CloseHandle(p);
    return r;
}

static BOOL CALLBACK Collect(HWND h, LPARAM l) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    wchar_t t[256]; if (!GetWindowTextW(h, t, 256)) return TRUE;
    wstring e = ExeOf(h);
    // The Windows shell itself, and Store-app frames whose content lives elsewhere.
    if (e.empty() || e == L"explorer.exe" || e == L"applicationframehost.exe" ||
        e == L"textinputhost.exe" || e == L"systemsettings.exe") return TRUE;
    auto& a = (*(std::map<wstring, App>*)l)[e];
    if (a.wins.empty()) a.title = t;
    a.wins.push_back(h);
    return TRUE;
}

static bool Tell(HWND h, UINT msg, WPARAM w, LPARAM l, DWORD_PTR* res) {
    return SendMessageTimeoutW(h, msg, w, l, SMTO_ABORTIFHUNG, 500, res) != 0;
}

static void Unhook(DWORD tid) {
    auto it = g_hooks.find(tid);
    if (it == g_hooks.end()) return;
    DWORD_PTR r;
    if (IsWindow(it->second.win)) Tell(it->second.win, g_msgSet, 0, 0, &r);
    if (it->second.is32) { if (g_helper) Tell(g_helper, WM_APP + 2, tid, 0, &r); }
    else UnhookWindowsHookEx(it->second.local);
    g_hooks.erase(it);
}

static DWORD Hook(HWND h, DWORD tid, const wstring& exe) {
    auto it = g_hooks.find(tid);
    if (it != g_hooks.end()) { it->second.win = h; return 0; }
    Hooked k = { nullptr, false, h, exe };
    ExeOf(h, &k.is32);
    if (k.is32) {
        if (!IsWindow(g_helper)) return ERROR_NOT_READY;
        DWORD_PTR r = 0;
        if (!Tell(g_helper, WM_APP + 1, tid, 0, &r)) return ERROR_TIMEOUT;
        if (r) return (DWORD)r;
    } else {
        k.local = SetWindowsHookExW(WH_CALLWNDPROC, g_proc, g_dll, tid);
        if (!k.local) return GetLastError();
    }
    g_hooks[tid] = k;
    return 0;
}

static wstring Keep(const wstring& exe, const App& a) {
    std::set<DWORD> seen; bool any = false; DWORD err = 0;
    for (HWND h : a.wins) {
        DWORD tid = GetWindowThreadProcessId(h, nullptr);
        if (!tid || !seen.insert(tid).second) continue;
        DWORD e = Hook(h, tid, exe);
        if (e) { err = e; continue; }
        DWORD_PTR r = 0;
        if (Tell(h, g_msgSet, 1, (LPARAM)g_wnd, &r) && Tell(h, g_msgQuery, 0, 0, &r) && r == 0xF0C5) any = true;
    }
    if (any) return L"Kept focused";
    if (err == ERROR_ACCESS_DENIED) return L"Needs admin: run FocusKeeper as administrator";
    if (err == ERROR_NOT_READY) return L"Starting...";
    return L"Couldn't attach (protected or not responding)";
}

static void Save() {
    wstring s;
    for (auto& e : g_picked) s += (s.empty() ? L"" : L"|") + e;
    WritePrivateProfileStringW(L"FocusKeeper", L"Apps", s.c_str(), g_ini.c_str());
}

static void Tick() {
    std::map<wstring, App> apps;
    EnumWindows(Collect, (LPARAM)&apps);

    std::vector<DWORD> drop;
    for (auto& k : g_hooks)
        if (!g_picked.count(k.second.exe) || !IsWindow(k.second.win)) drop.push_back(k.first);
    for (DWORD t : drop) Unhook(t);

    for (auto& e : g_picked) if (!apps.count(e)) apps[e];        // still shown while closed
    g_status.clear();
    for (auto& a : apps) {
        if (Blocked(a.first)) g_status[a.first] = L"Not allowed: anti-cheat could ban you";
        else if (!g_picked.count(a.first)) g_status[a.first] = L"";
        else g_status[a.first] = a.second.wins.empty() ? L"Waiting for it to open" : Keep(a.first, a.second);
    }

    // Update rows in place so the list never flickers.
    g_filling = true;
    int row = 0;
    for (auto& a : apps) {
        const wchar_t* cols[3] = { a.first.c_str(), a.second.title.c_str(), g_status[a.first].c_str() };
        if (row >= ListView_GetItemCount(g_list)) {
            LVITEMW it = {}; it.mask = LVIF_TEXT; it.iItem = row; it.pszText = (LPWSTR)L"";
            ListView_InsertItem(g_list, &it);
        }
        for (int c = 0; c < 3; ++c) {
            wchar_t cur[300]; ListView_GetItemText(g_list, row, c, cur, 300);
            if (wcscmp(cur, cols[c])) ListView_SetItemText(g_list, row, c, (LPWSTR)cols[c]);
        }
        BOOL want = g_picked.count(a.first) != 0;
        if ((BOOL)ListView_GetCheckState(g_list, row) != want) ListView_SetCheckState(g_list, row, want);
        ++row;
    }
    while (ListView_GetItemCount(g_list) > row) ListView_DeleteItem(g_list, row);
    g_filling = false;
}

static void Layout() {
    RECT r; GetClientRect(g_wnd, &r);
    int d = GetDpiForWindow(g_wnd), pad = MulDiv(10, d, 96), nh = MulDiv(40, d, 96);
    MoveWindow(g_note, pad, pad, r.right - 2 * pad, nh, TRUE);
    int w = r.right - 2 * pad;
    MoveWindow(g_list, pad, pad + nh, w, r.bottom - nh - 2 * pad, TRUE);
    int inner = w - MulDiv(24, d, 96);
    ListView_SetColumnWidth(g_list, 0, inner * 26 / 100);
    ListView_SetColumnWidth(g_list, 1, inner * 36 / 100);
    ListView_SetColumnWidth(g_list, 2, inner * 38 / 100);
}

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: if (g_list && w != SIZE_MINIMIZED) Layout(); return 0;
    case WM_TIMER: Tick(); return 0;
    case WM_NOTIFY: {
        auto n = (NMLISTVIEW*)l;
        if (n->hdr.hwndFrom == g_list && n->hdr.code == LVN_ITEMCHANGED && !g_filling &&
            (n->uChanged & LVIF_STATE) && ((n->uNewState ^ n->uOldState) & LVIS_STATEIMAGEMASK)) {
            wchar_t e[300]; ListView_GetItemText(g_list, n->iItem, 0, e, 300);
            if (ListView_GetCheckState(g_list, n->iItem) && !Blocked(e)) g_picked.insert(e);
            else g_picked.erase(e);
            Save();
            PostMessageW(h, WM_TIMER, 1, 0);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: SetBkMode((HDC)w, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_DESTROY: {
        KillTimer(h, 1);
        std::vector<DWORD> t; for (auto& k : g_hooks) t.push_back(k.first);
        for (DWORD x : t) Unhook(x);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// Write an embedded file into dir. The name carries a content hash, so a copy still
// loaded by a running app is reused, not overwritten.
static wstring Unpack(int id, const wstring& dir, const wchar_t* base, const wchar_t* ext) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    if (!r) return L"";
    DWORD n = SizeofResource(nullptr, r); BYTE* p = (BYTE*)LockResource(LoadResource(nullptr, r));
    unsigned long long x = 1469598103934665603ull;
    for (DWORD i = 0; i < n; ++i) x = (x ^ p[i]) * 1099511628211ull;
    wchar_t name[80]; wsprintfW(name, L"%s-%08x%08x%s", base, (UINT)(x >> 32), (UINT)x, ext);
    wstring path = dir + L"\\" + name;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        std::vector<BYTE> b(n + 1); DWORD got = 0;
        ReadFile(f, b.data(), n + 1, &got, nullptr); CloseHandle(f);
        if (got == n && !memcmp(b.data(), p, n)) return path;
    }
    f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    DWORD wr = 0; BOOL ok = WriteFile(f, p, n, &wr, nullptr); CloseHandle(f);
    return ok && wr == n ? path : L"";
}

static void StartHelper() {
    wchar_t pid[16]; wsprintfW(pid, L"%u", GetCurrentProcessId());
    wstring cmd = L"\"" + g_helperExe + L"\" " + pid + L" \"" + g_dll32 + L"\"";
    STARTUPINFOW si = { sizeof si }; PROCESS_INFORMATION pi;
    if (!CreateProcessW(g_helperExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
    for (int i = 0; i < 40 && !g_helper; ++i) {
        g_helper = FindWindowExW(HWND_MESSAGE, nullptr, L"FocusKeeperHelper32", pid);
        if (!g_helper && WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) break;
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    CreateMutexW(nullptr, FALSE, L"FocusKeeper.Single");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND o = FindWindowW(L"FocusKeeperMain", nullptr);
        if (o) { ShowWindow(o, SW_RESTORE); SetForegroundWindow(o); }
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    wchar_t me[MAX_PATH * 2]; GetModuleFileNameW(nullptr, me, MAX_PATH * 2);
    g_ini = me; g_ini = g_ini.substr(0, g_ini.find_last_of(L'\\') + 1) + L"FocusKeeper.ini";
    wchar_t buf[8192]; GetPrivateProfileStringW(L"FocusKeeper", L"Apps", L"", buf, 8192, g_ini.c_str());
    for (wchar_t *c = nullptr, *t = wcstok_s(buf, L"|", &c); t; t = wcstok_s(nullptr, L"|", &c))
        if (!Blocked(t)) g_picked.insert(t);

    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    wstring dir = wstring(tmp) + L"FocusKeeper"; CreateDirectoryW(dir.c_str(), nullptr);
    wstring d64 = Unpack(101, dir, L"hook64", L".dll");
    g_dll32 = Unpack(102, dir, L"hook32", L".dll");
    g_helperExe = Unpack(103, dir, L"helper32", L".exe");
    g_dll = d64.empty() ? nullptr : LoadLibraryW(d64.c_str());
    g_proc = g_dll ? (HOOKPROC)GetProcAddress(g_dll, "FkHookProc") : nullptr;
    if (!g_proc) {
        MessageBoxW(nullptr, L"FocusKeeper couldn't unpack its parts. Antivirus may have blocked them.", L"FocusKeeper", MB_ICONERROR);
        return 1;
    }
    g_msgSet = RegisterWindowMessageW(L"FocusKeeper.Set.1");
    g_msgQuery = RegisterWindowMessageW(L"FocusKeeper.Query.1");
    if (!g_dll32.empty() && !g_helperExe.empty()) StartHelper();

    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_LISTVIEW_CLASSES }; InitCommonControlsEx(&ic);
    WNDCLASSW wc = {}; wc.lpfnWndProc = Proc; wc.hInstance = inst; wc.lpszClassName = L"FocusKeeperMain";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    RegisterClassW(&wc);
    int d = GetDpiForSystem();
    g_wnd = CreateWindowW(wc.lpszClassName, L"FocusKeeper", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
        MulDiv(760, d, 96), MulDiv(440, d, 96), nullptr, nullptr, inst, nullptr);
    NONCLIENTMETRICSW nm = { sizeof nm };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0, GetDpiForWindow(g_wnd));
    HFONT font = CreateFontIndirectW(&nm.lfMessageFont);
    g_note = CreateWindowW(L"STATIC", L"Tick the apps that should stay focused when you switch away. "
        L"Leave this window open or minimized; closing it turns everything off.",
        WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, g_wnd, nullptr, inst, nullptr);
    g_list = CreateWindowW(WC_LISTVIEWW, L"Apps", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        0, 0, 0, 0, g_wnd, nullptr, inst, nullptr);
    SendMessageW(g_note, WM_SETFONT, (WPARAM)font, 0); SendMessageW(g_list, WM_SETFONT, (WPARAM)font, 0);
    ListView_SetExtendedListViewStyle(g_list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t* heads[3] = { L"App", L"Window", L"Status" };
    for (int i = 0; i < 3; ++i) {
        LVCOLUMNW c = {}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.cx = 100; c.pszText = (LPWSTR)heads[i];
        ListView_InsertColumn(g_list, i, &c);
    }
    Layout();
    ShowWindow(g_wnd, show);
    Tick();
    SetTimer(g_wnd, 1, 1000, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(g_wnd, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    return 0;
}
