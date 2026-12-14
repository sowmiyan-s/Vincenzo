#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <shlwapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr int IDC_NAV_HOME      = 101;
constexpr int IDC_NAV_SHORTCUTS = 102;
constexpr int IDC_NAV_ABOUT     = 103;
constexpr int IDC_BTN_START     = 106;
constexpr int IDC_BTN_STOP      = 107;
constexpr int IDC_BTN_RESTART   = 108;
constexpr int IDC_CHK_STARTUP   = 110;
constexpr int IDC_CHK_TRAY      = 111;
constexpr int IDC_LIST_KEYS     = 114;
constexpr int IDC_BTN_WEBSITE   = 117;

constexpr int IDM_TRAY_SHOW     = 201;
constexpr int IDM_TRAY_TOGGLE   = 202;
constexpr int IDM_TRAY_RESTART  = 203;
constexpr int IDM_TRAY_EXIT     = 204;

constexpr UINT WM_TRAYICON      = WM_APP + 1;
constexpr UINT IDT_POLL_STATUS  = 1;

constexpr int BASE_W     = 720;
constexpr int BASE_H     = 450;
constexpr int BASE_NAV_W = 168;

const wchar_t* kMutexName  = L"VincenzoControlPanelMutex";
const wchar_t* kClassName  = L"VincenzoControlPanelClass";
const wchar_t* kRunRegPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValName = L"Vincenzo";

enum class Tab { Home, Shortcuts, About };

HWND g_hMain         = nullptr;
HWND g_hNavHome      = nullptr;
HWND g_hNavShortcuts = nullptr;
HWND g_hNavAbout     = nullptr;
HWND g_hBtnStart     = nullptr;
HWND g_hBtnStop      = nullptr;
HWND g_hBtnRestart   = nullptr;
HWND g_hChkStartup   = nullptr;
HWND g_hChkTray      = nullptr;
HWND g_hListKeys     = nullptr;
HWND g_hBtnWebsite   = nullptr;

HFONT g_fUi          = nullptr;
HFONT g_fBold        = nullptr;
HFONT g_fTitle       = nullptr;
HFONT g_fSub         = nullptr;
HICON g_hIcon        = nullptr;
HBRUSH g_hBrDark     = nullptr;
Tab g_activeTab      = Tab::Home;
bool g_isRunning     = false;
bool g_startupOn     = false;
bool g_minimizeTray  = true;
bool g_trayAdded     = false;
int g_dpi            = 96;
ULONG_PTR g_gdipToken = 0;
Gdiplus::Bitmap* g_pLogo = nullptr;
Gdiplus::Bitmap* g_pBg   = nullptr;

int S(int px) {
    return MulDiv(px, g_dpi, 96);
}

void EnableDarkTitleBar(HWND hwnd) {
    HMODULE hDwm = LoadLibraryW(L"dwmapi.dll");
    if (!hDwm) return;
    using FnDwmSet = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto fn = reinterpret_cast<FnDwmSet>(GetProcAddress(hDwm, "DwmSetWindowAttribute"));
    if (fn) {
        BOOL dark = TRUE;
        fn(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    }
    FreeLibrary(hDwm);
}

std::wstring GetExePath() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return buf;
}

std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    PathRemoveFileSpecW(buf);
    return buf;
}

bool IsOverlayRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"quicksearch.exe") == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

BOOL CALLBACK CloseProcWindowsEnum(HWND hwnd, LPARAM lParam) {
    DWORD targetPid = (DWORD)lParam;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == targetPid) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

void StopExeGracefullyOrKill(const wchar_t* exeName, DWORD waitMs) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{ sizeof(pe) };
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    if (waitMs > 0) {
                        EnumWindows(CloseProcWindowsEnum, (LPARAM)pe.th32ProcessID);
                        if (WaitForSingleObject(hProc, waitMs) == WAIT_TIMEOUT) {
                            TerminateProcess(hProc, 0);
                        }
                    } else {
                        TerminateProcess(hProc, 0);
                    }
                    CloseHandle(hProc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

bool IsStartupEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return false;
    DWORD type = 0, cb = 0;
    LONG res = RegQueryValueExW(hKey, kRunValName, nullptr, &type, nullptr, &cb);
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ);
}

void SetStartupEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS)
        return;
    if (enable) {
        std::wstring cmd = L"\"" + GetExePath() + L"\"";
        RegSetValueExW(hKey, kRunValName, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(cmd.c_str()),
                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(hKey, kRunValName);
    }
    RegCloseKey(hKey);
}

void InvalidateContentArea() {
    if (!g_hMain) return;
    RECT rc{ S(BASE_NAV_W), 0, S(BASE_W), S(BASE_H) };
    InvalidateRect(g_hMain, &rc, TRUE);
}

void UpdateStatusUI(bool force = false) {
    bool nowRunning = IsOverlayRunning();
    if (force || nowRunning != g_isRunning) {
        g_isRunning = nowRunning;
        EnableWindow(g_hBtnStart, !g_isRunning);
        EnableWindow(g_hBtnStop, g_isRunning);
        EnableWindow(g_hBtnRestart, g_isRunning);
        InvalidateRect(g_hBtnStart, nullptr, FALSE);
        InvalidateRect(g_hBtnStop, nullptr, FALSE);
        InvalidateRect(g_hBtnRestart, nullptr, FALSE);
        RECT rcStat{ S(BASE_NAV_W + 24), S(70), S(BASE_W - 24), S(120) };
        InvalidateRect(g_hMain, &rcStat, FALSE);
    }
}

void SwitchTab(Tab tab) {
    g_activeTab = tab;
    int homeShow = (tab == Tab::Home) ? SW_SHOW : SW_HIDE;
    int scShow   = (tab == Tab::Shortcuts) ? SW_SHOW : SW_HIDE;
    int abtShow  = (tab == Tab::About) ? SW_SHOW : SW_HIDE;

    ShowWindow(g_hBtnStart, homeShow);
    ShowWindow(g_hBtnStop, homeShow);
    ShowWindow(g_hBtnRestart, homeShow);
    ShowWindow(g_hChkStartup, homeShow);
    ShowWindow(g_hChkTray, homeShow);

    ShowWindow(g_hListKeys, scShow);
    ShowWindow(g_hBtnWebsite, abtShow);

    InvalidateRect(g_hNavHome, nullptr, FALSE);
    InvalidateRect(g_hNavShortcuts, nullptr, FALSE);
    InvalidateRect(g_hNavAbout, nullptr, FALSE);
    InvalidateRect(g_hMain, nullptr, TRUE);
    UpdateWindow(g_hMain);
}

void StartOverlay() {
    if (IsOverlayRunning()) {
        UpdateStatusUI(true);
        return;
    }
    std::wstring dir = GetExeDir();
    std::wstring exePath = dir + L"\\quicksearch.exe";

    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exePath.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(g_hMain, L"Could not start Vincenzo overlay.\nPlease reinstall or check the application folder.",
                    L"Vincenzo", MB_ICONERROR | MB_OK);
    }
    UpdateStatusUI(true);
}

void StopOverlay() {
    StopExeGracefullyOrKill(L"quicksearch.exe", 1200);
    StopExeGracefullyOrKill(L"qshelper.exe", 0);
    UpdateStatusUI(true);
}

void RestartOverlay() {
    StopOverlay();
    Sleep(200);
    StartOverlay();
}

Gdiplus::Bitmap* LoadEmbeddedBitmap(HINSTANCE hInst, const wchar_t* resName) {
    HRSRC hRes = FindResourceW(hInst, resName, RT_RCDATA);
    if (!hRes) return nullptr;
    DWORD sz = SizeofResource(hInst, hRes);
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem || sz == 0) return nullptr;
    void* pData = LockResource(hMem);
    if (!pData) return nullptr;

    HGLOBAL hBuf = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (!hBuf) return nullptr;
    void* pBuf = GlobalLock(hBuf);
    Gdiplus::Bitmap* bmp = nullptr;
    if (pBuf) {
        memcpy(pBuf, pData, sz);
        GlobalUnlock(hBuf);
        IStream* pStream = nullptr;
        if (SUCCEEDED(CreateStreamOnHGlobal(hBuf, TRUE, &pStream))) {
            bmp = Gdiplus::Bitmap::FromStream(pStream);
            pStream->Release();
        } else {
            GlobalFree(hBuf);
        }
    } else {
        GlobalFree(hBuf);
    }
    return bmp;
}

void AddTrayIcon(HWND hwnd) {
    if (g_trayAdded) return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = g_hIcon;
    lstrcpynW(nid.szTip, L"Vincenzo Control Panel", ARRAYSIZE(nid.szTip));
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        g_trayAdded = true;
    }
}

void RemoveTrayIcon(HWND hwnd) {
    if (!g_trayAdded) return;
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_trayAdded = false;
}

void RestoreFromTray(HWND hwnd) {
    ShowWindow(hwnd, SW_RESTORE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
}

void ShowTrayMenu(HWND hwnd) {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;
    bool running = IsOverlayRunning();
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_SHOW, L"Open Control Panel");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_TOGGLE, running ? L"Stop" : L"Start");
    if (running) {
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_RESTART, L"Restart");
    }
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_EXIT, L"Exit");

    SetMenuDefaultItem(hMenu, IDM_TRAY_SHOW, FALSE);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

void PopulateShortcutsTable() {
    ListView_SetExtendedListViewStyle(g_hListKeys, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(g_hListKeys, RGB(18, 20, 23));
    ListView_SetTextBkColor(g_hListKeys, RGB(18, 20, 23));
    ListView_SetTextColor(g_hListKeys, RGB(234, 230, 220));

    LVCOLUMNW col{};
    col.mask = LVCF_TEXT | LVCF_WIDTH;

    col.pszText = const_cast<wchar_t*>(L"Keys");
    col.cx = S(130);
    ListView_InsertColumn(g_hListKeys, 0, &col);

    col.pszText = const_cast<wchar_t*>(L"Action");
    col.cx = S(248);
    ListView_InsertColumn(g_hListKeys, 1, &col);

    col.pszText = const_cast<wchar_t*>(L"Scope");
    col.cx = S(106);
    ListView_InsertColumn(g_hListKeys, 2, &col);

    struct Row { const wchar_t* keys; const wchar_t* action; const wchar_t* works; };
    const Row rows[] = {
        { L"Alt + `",         L"Hide or show the overlay",       L"Anywhere" },
        { L"Alt + S",         L"Capture screenshot to sidebar",  L"Anywhere" },
        { L"Alt + R",         L"Restart the overlay",            L"Anywhere" },
        { L"Alt + Q",         L"Quit overlay",                   L"Anywhere" },
        { L"Ctrl + Alt + T",  L"Toggle typing mode",             L"Anywhere" },
        { L"Ctrl + Alt + K",  L"Toggle Shift mode",              L"Anywhere" },
        { L"Ctrl + V",        L"Paste into active chat box",     L"Overlay" },
        { L"Ctrl + Tab",      L"Next AI tool",                   L"Overlay" },
        { L"Ctrl + 1..7",     L"Switch to tools 1 through 7",    L"Overlay" }
    };

    for (int i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); ++i) {
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = const_cast<wchar_t*>(rows[i].keys);
        ListView_InsertItem(g_hListKeys, &item);
        ListView_SetItemText(g_hListKeys, i, 1, const_cast<wchar_t*>(rows[i].action));
        ListView_SetItemText(g_hListKeys, i, 2, const_cast<wchar_t*>(rows[i].works));
    }
}

void DrawOwnerButton(const DRAWITEMSTRUCT* dis) {
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    int id = (int)dis->CtlID;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    bool pressed  = (dis->itemState & ODS_SELECTED) != 0;
    bool focused  = (dis->itemState & ODS_FOCUS) != 0;

    if (id == IDC_CHK_STARTUP || id == IDC_CHK_TRAY) {
        bool checked = (id == IDC_CHK_STARTUP) ? g_startupOn : g_minimizeTray;
        HBRUSH hBg = CreateSolidBrush(RGB(18, 20, 23));
        FillRect(hdc, &rc, hBg);
        DeleteObject(hBg);

        int box = S(16);
        int bx = rc.left + S(2);
        int by = (rc.top + rc.bottom - box) / 2;
        HBRUSH hBox = CreateSolidBrush(checked ? RGB(180, 26, 38) : RGB(28, 32, 38));
        HPEN hBoxPen = CreatePen(PS_SOLID, 1, checked ? RGB(215, 52, 66) : RGB(88, 94, 106));
        HGDIOBJ oB = SelectObject(hdc, hBox);
        HGDIOBJ oP = SelectObject(hdc, hBoxPen);
        RoundRect(hdc, bx, by, bx + box, by + box, S(4), S(4));
        SelectObject(hdc, oB);
        SelectObject(hdc, oP);
        DeleteObject(hBox);
        DeleteObject(hBoxPen);

        if (checked) {
            HPEN hChk = CreatePen(PS_SOLID, S(2), RGB(255, 255, 255));
            HGDIOBJ oCp = SelectObject(hdc, hChk);
            MoveToEx(hdc, bx + S(4), by + S(8), nullptr);
            LineTo(hdc, bx + S(7), by + S(11));
            LineTo(hdc, bx + S(12), by + S(5));
            SelectObject(hdc, oCp);
            DeleteObject(hChk);
        }

        wchar_t label[128] = {};
        GetWindowTextW(dis->hwndItem, label, ARRAYSIZE(label));
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(236, 232, 224));
        HGDIOBJ oF = SelectObject(hdc, g_fUi);
        RECT rcLbl{ bx + box + S(10), rc.top, rc.right, rc.bottom };
        DrawTextW(hdc, label, -1, &rcLbl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oF);
        if (focused) {
            RECT rcF = rc;
            InflateRect(&rcF, -1, -1);
            DrawFocusRect(hdc, &rcF);
        }
        return;
    }

    bool isNav = (id == IDC_NAV_HOME || id == IDC_NAV_SHORTCUTS || id == IDC_NAV_ABOUT);
    bool isNavActive = (id == IDC_NAV_HOME && g_activeTab == Tab::Home) ||
                       (id == IDC_NAV_SHORTCUTS && g_activeTab == Tab::Shortcuts) ||
                       (id == IDC_NAV_ABOUT && g_activeTab == Tab::About);

    COLORREF bg = RGB(28, 31, 36);
    COLORREF border = RGB(52, 56, 64);
    COLORREF fg = RGB(236, 232, 224);

    if (isNav) {
        bg = isNavActive ? RGB(26, 29, 34) : (pressed ? RGB(22, 24, 28) : RGB(14, 16, 19));
        border = isNavActive ? RGB(52, 56, 64) : bg;
        fg = isNavActive ? RGB(255, 255, 255) : RGB(164, 168, 176);
    } else if (id == IDC_BTN_START || id == IDC_BTN_WEBSITE) {
        if (disabled) {
            bg = RGB(45, 22, 25);
            border = RGB(65, 32, 36);
            fg = RGB(120, 100, 102);
        } else {
            bg = pressed ? RGB(145, 18, 28) : RGB(180, 26, 38);
            border = RGB(210, 46, 58);
            fg = RGB(255, 255, 255);
        }
    } else {
        if (disabled) {
            bg = RGB(22, 24, 28);
            border = RGB(38, 41, 47);
            fg = RGB(96, 100, 108);
        } else {
            bg = pressed ? RGB(42, 46, 54) : RGB(32, 36, 42);
            border = RGB(68, 74, 84);
            fg = RGB(236, 232, 224);
        }
    }

    HBRUSH hBr = CreateSolidBrush(bg);
    HPEN hPen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBr = SelectObject(hdc, hBr);
    HGDIOBJ oldPen = SelectObject(hdc, hPen);

    if (isNav) {
        FillRect(hdc, &rc, hBr);
        if (isNavActive) {
            RECT bar{ rc.left, rc.top + S(6), rc.left + S(3), rc.bottom - S(6) };
            HBRUSH hAcc = CreateSolidBrush(RGB(196, 28, 40));
            FillRect(hdc, &bar, hAcc);
            DeleteObject(hAcc);
        }
    } else {
        // Fill parent corner background first so RoundRect corners look crisp
        HBRUSH hCorner = CreateSolidBrush(RGB(18, 20, 23));
        FillRect(hdc, &rc, hCorner);
        DeleteObject(hCorner);
        RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, S(6), S(6));
    }

    SelectObject(hdc, oldBr);
    SelectObject(hdc, oldPen);
    DeleteObject(hBr);
    DeleteObject(hPen);

    wchar_t text[128] = {};
    GetWindowTextW(dis->hwndItem, text, ARRAYSIZE(text));
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, fg);
    HGDIOBJ oldFont = SelectObject(hdc, isNav && isNavActive ? g_fBold : g_fUi);

    RECT rcTxt = rc;
    if (isNav) {
        rcTxt.left += S(18);
        DrawTextW(hdc, text, -1, &rcTxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        DrawTextW(hdc, text, -1, &rcTxt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(hdc, oldFont);

    if (focused && !isNav) {
        RECT rcFoc = rc;
        InflateRect(&rcFoc, -S(3), -S(3));
        DrawFocusRect(hdc, &rcFoc);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hMain = hwnd;
        EnableDarkTitleBar(hwnd);
        g_hBrDark = CreateSolidBrush(RGB(18, 20, 23));

        HDC hdcScreen = GetDC(hwnd);
        if (hdcScreen) {
            g_dpi = GetDeviceCaps(hdcScreen, LOGPIXELSX);
            ReleaseDC(hwnd, hdcScreen);
        }

        g_fUi    = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fBold  = CreateFontW(-S(14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fTitle = CreateFontW(-S(22), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fSub   = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        int navW = S(BASE_NAV_W);
        int winW = S(BASE_W);
        int winH = S(BASE_H);

        // Left navigation (owner-drawn)
        g_hNavHome = CreateWindowW(L"BUTTON", L"Home",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                   S(12), S(142), navW - S(24), S(36), hwnd, (HMENU)(INT_PTR)IDC_NAV_HOME, nullptr, nullptr);
        g_hNavShortcuts = CreateWindowW(L"BUTTON", L"Shortcuts",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                        S(12), S(184), navW - S(24), S(36), hwnd, (HMENU)(INT_PTR)IDC_NAV_SHORTCUTS, nullptr, nullptr);
        g_hNavAbout = CreateWindowW(L"BUTTON", L"About",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                    S(12), S(226), navW - S(24), S(36), hwnd, (HMENU)(INT_PTR)IDC_NAV_ABOUT, nullptr, nullptr);

        // Home controls (inside dark card)
        int cx = navW + S(44);
        g_hBtnStart = CreateWindowW(L"BUTTON", L"Start",
                                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                    cx, S(142), S(124), S(38), hwnd, (HMENU)(INT_PTR)IDC_BTN_START, nullptr, nullptr);

        g_hBtnStop = CreateWindowW(L"BUTTON", L"Stop",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                   cx + S(136), S(142), S(124), S(38), hwnd, (HMENU)(INT_PTR)IDC_BTN_STOP, nullptr, nullptr);

        g_hBtnRestart = CreateWindowW(L"BUTTON", L"Restart",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                      cx + S(272), S(142), S(124), S(38), hwnd, (HMENU)(INT_PTR)IDC_BTN_RESTART, nullptr, nullptr);

        g_hChkStartup = CreateWindowW(L"BUTTON", L"Launch when Windows starts",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                      cx, S(214), S(320), S(26), hwnd, (HMENU)(INT_PTR)IDC_CHK_STARTUP, nullptr, nullptr);

        g_hChkTray = CreateWindowW(L"BUTTON", L"Minimize to system tray on close",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                   cx, S(248), S(320), S(26), hwnd, (HMENU)(INT_PTR)IDC_CHK_TRAY, nullptr, nullptr);

        // Shortcuts controls
        g_hListKeys = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                      WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL,
                                      navW + S(28), S(74), winW - navW - S(56), winH - S(104),
                                      hwnd, (HMENU)(INT_PTR)IDC_LIST_KEYS, nullptr, nullptr);

        // About controls
        g_hBtnWebsite = CreateWindowW(L"BUTTON", L"Open Website",
                                      WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
                                      cx, S(204), S(160), S(36), hwnd, (HMENU)(INT_PTR)IDC_BTN_WEBSITE, nullptr, nullptr);

        for (HWND h : { g_hChkStartup, g_hChkTray, g_hListKeys }) {
            SendMessageW(h, WM_SETFONT, (WPARAM)g_fUi, TRUE);
        }

        g_startupOn = IsStartupEnabled();

        PopulateShortcutsTable();
        SwitchTab(Tab::Home);
        UpdateStatusUI(true);
        AddTrayIcon(hwnd);
        SetTimer(hwnd, IDT_POLL_STATUS, 1000, nullptr);
        return 0;
    }
    case WM_DRAWITEM: {
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (dis && dis->CtlType == ODT_BUTTON) {
            DrawOwnerButton(dis);
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetBkMode(hdc, OPAQUE);
        SetBkColor(hdc, RGB(18, 20, 23));
        SetTextColor(hdc, RGB(224, 220, 212));
        return reinterpret_cast<LRESULT>(g_hBrDark);
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);

        int navW = S(BASE_NAV_W);
        int winW = S(BASE_W);
        int winH = S(BASE_H);

        // 1. Sidebar background
        RECT rcNav{ 0, 0, navW, winH };
        HBRUSH hNavBr = CreateSolidBrush(RGB(14, 16, 19));
        FillRect(hdc, &rcNav, hNavBr);
        DeleteObject(hNavBr);

        // 2. Right content area with visible panel_bg.jpg + moody dark overlay
        RECT rcBody{ navW, 0, winW, winH };
        HBRUSH hBodyBr = CreateSolidBrush(RGB(10, 12, 14));
        FillRect(hdc, &rcBody, hBodyBr);
        DeleteObject(hBodyBr);

        {
            Gdiplus::Graphics g(hdc);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

            if (g_pBg && g_pBg->GetLastStatus() == Gdiplus::Ok) {
                g.DrawImage(g_pBg, (Gdiplus::REAL)navW, 0.0f, (Gdiplus::REAL)(winW - navW), (Gdiplus::REAL)winH);
                Gdiplus::SolidBrush veil(Gdiplus::Color(90, 8, 10, 12));
                g.FillRectangle(&veil, navW, 0, winW - navW, winH);
            }

            if (g_pLogo && g_pLogo->GetLastStatus() == Gdiplus::Ok) {
                g.DrawImage(g_pLogo, (Gdiplus::REAL)((navW - S(64)) / 2), (Gdiplus::REAL)S(20), (Gdiplus::REAL)S(64), (Gdiplus::REAL)S(64));
            }

            // Clean dark glass card on Home & About
            if (g_activeTab == Tab::Home || g_activeTab == Tab::About) {
                Gdiplus::SolidBrush cardBr(Gdiplus::Color(178, 16, 18, 22));
                Gdiplus::Pen cardPen(Gdiplus::Color(255, 42, 46, 54), 1.0f);
                Gdiplus::RectF cardRc((Gdiplus::REAL)(navW + S(24)), (Gdiplus::REAL)S(24),
                                      (Gdiplus::REAL)(winW - navW - S(48)), (Gdiplus::REAL)(winH - S(48)));
                g.FillRectangle(&cardBr, cardRc);
                g.DrawRectangle(&cardPen, cardRc);
            }
        }

        // Sidebar divider
        RECT rcSep{ navW - 1, 0, navW, winH };
        HBRUSH hSep = CreateSolidBrush(RGB(36, 40, 46));
        FillRect(hdc, &rcSep, hSep);
        DeleteObject(hSep);

        // Sidebar title & version
        SetBkMode(hdc, TRANSPARENT);
        HGDIOBJ oldF = SelectObject(hdc, g_fBold);
        SetTextColor(hdc, RGB(240, 236, 228));
        RECT rcSideTitle{ 0, S(90), navW, S(112) };
        DrawTextW(hdc, L"VINCENZO", -1, &rcSideTitle, DT_CENTER | DT_SINGLELINE);

        SelectObject(hdc, g_fSub);
        SetTextColor(hdc, RGB(128, 134, 144));
        RECT rcSideVer{ 0, S(112), navW, S(130) };
        DrawTextW(hdc, L"v2.0.0", -1, &rcSideVer, DT_CENTER | DT_SINGLELINE);

        // Tab-specific crisp text (zero overlapping static controls)
        int cx = navW + S(44);
        if (g_activeTab == Tab::Home) {
            SelectObject(hdc, g_fTitle);
            SetTextColor(hdc, RGB(245, 242, 235));
            RECT rcH{ cx, S(42), winW - S(44), S(74) };
            DrawTextW(hdc, L"Control Panel", -1, &rcH, DT_LEFT | DT_SINGLELINE);

            // Status pill
            HBRUSH hDot = CreateSolidBrush(g_isRunning ? RGB(52, 211, 153) : RGB(156, 163, 175));
            HGDIOBJ oldB = SelectObject(hdc, hDot);
            HPEN hNoPen = CreatePen(PS_NULL, 0, 0);
            HGDIOBJ oldP = SelectObject(hdc, hNoPen);
            Ellipse(hdc, cx, S(93), cx + S(10), S(103));
            SelectObject(hdc, oldB);
            SelectObject(hdc, oldP);
            DeleteObject(hDot);
            DeleteObject(hNoPen);

            SelectObject(hdc, g_fBold);
            SetTextColor(hdc, g_isRunning ? RGB(110, 231, 183) : RGB(176, 180, 188));
            RECT rcSt{ cx + S(18), S(88), winW - S(44), S(112) };
            DrawTextW(hdc, g_isRunning ? L"Running" : L"Stopped", -1, &rcSt, DT_LEFT | DT_SINGLELINE);

            SelectObject(hdc, g_fSub);
            SetTextColor(hdc, RGB(126, 132, 142));
            RECT rcFoot{ cx, winH - S(72), winW - S(44), winH - S(44) };
            DrawTextW(hdc, L"Use Start, Stop, or Restart to manage the overlay.", -1, &rcFoot, DT_LEFT | DT_SINGLELINE);
        } else if (g_activeTab == Tab::Shortcuts) {
            SelectObject(hdc, g_fTitle);
            SetTextColor(hdc, RGB(245, 242, 235));
            RECT rcH{ navW + S(28), S(28), winW - S(28), S(62) };
            DrawTextW(hdc, L"Keyboard Shortcuts", -1, &rcH, DT_LEFT | DT_SINGLELINE);
        } else if (g_activeTab == Tab::About) {
            SelectObject(hdc, g_fTitle);
            SetTextColor(hdc, RGB(245, 242, 235));
            RECT rcH{ cx, S(42), winW - S(44), S(74) };
            DrawTextW(hdc, L"About Vincenzo", -1, &rcH, DT_LEFT | DT_SINGLELINE);

            SelectObject(hdc, g_fUi);
            SetTextColor(hdc, RGB(204, 200, 192));
            RECT rcDesc{ cx, S(92), winW - S(48), S(186) };
            DrawTextW(hdc,
                      L"A lightweight AI overlay for Windows.\r\n"
                      L"Keep your tools one shortcut away without leaving your screen.\r\n\r\n"
                      L"Version 2.0.0  ·  Windows x64",
                      -1, &rcDesc, DT_LEFT | DT_WORDBREAK);
        }

        SelectObject(hdc, oldF);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wParam == IDT_POLL_STATUS) UpdateStatusUI(false);
        return 0;
    case WM_TRAYICON:
        if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == WM_LBUTTONDBLCLK) {
            RestoreFromTray(hwnd);
        } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            ShowTrayMenu(hwnd);
        }
        return 0;
    case WM_CLOSE:
        if (g_minimizeTray && g_trayAdded) {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == IDC_NAV_HOME) {
            SwitchTab(Tab::Home);
        } else if (id == IDC_NAV_SHORTCUTS) {
            SwitchTab(Tab::Shortcuts);
        } else if (id == IDC_NAV_ABOUT) {
            SwitchTab(Tab::About);
        } else if (id == IDC_BTN_START) {
            StartOverlay();
        } else if (id == IDC_BTN_STOP) {
            StopOverlay();
        } else if (id == IDC_BTN_RESTART) {
            RestartOverlay();
        } else if (id == IDC_CHK_STARTUP) {
            g_startupOn = !g_startupOn;
            SetStartupEnabled(g_startupOn);
            InvalidateRect(g_hChkStartup, nullptr, FALSE);
        } else if (id == IDC_CHK_TRAY) {
            g_minimizeTray = !g_minimizeTray;
            InvalidateRect(g_hChkTray, nullptr, FALSE);
        } else if (id == IDC_BTN_WEBSITE) {
            ShellExecuteW(hwnd, L"open", L"https://vincenzo-tool.vercel.app", nullptr, nullptr, SW_SHOWNORMAL);
        } else if (id == IDM_TRAY_SHOW) {
            RestoreFromTray(hwnd);
        } else if (id == IDM_TRAY_TOGGLE) {
            if (IsOverlayRunning()) StopOverlay();
            else StartOverlay();
        } else if (id == IDM_TRAY_RESTART) {
            RestartOverlay();
        } else if (id == IDM_TRAY_EXIT) {
            g_minimizeTray = false;
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, IDT_POLL_STATUS);
        RemoveTrayIcon(hwnd);
        if (g_hBrDark) DeleteObject(g_hBrDark);
        if (g_fUi)     DeleteObject(g_fUi);
        if (g_fBold)   DeleteObject(g_fBold);
        if (g_fTitle)  DeleteObject(g_fTitle);
        if (g_fSub)    DeleteObject(g_fSub);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND hExisting = FindWindowW(kClassName, nullptr);
        if (hExisting) {
            ShowWindow(hExisting, SW_RESTORE);
            ShowWindow(hExisting, SW_SHOW);
            SetForegroundWindow(hExisting);
        }
        CloseHandle(hMutex);
        return 0;
    }

    Gdiplus::GdiplusStartupInput gdipIn;
    Gdiplus::GdiplusStartup(&g_gdipToken, &gdipIn, nullptr);
    g_pLogo = LoadEmbeddedBitmap(hInst, L"IDR_LOGO_PNG");
    g_pBg   = LoadEmbeddedBitmap(hInst, L"IDR_BG_JPG");

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    g_hIcon = LoadIconW(hInst, L"IDI_APPICON");
    if (!g_hIcon) g_hIcon = LoadIconW(nullptr, IDI_APPLICATION);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(14, 16, 19));
    wc.lpszClassName = kClassName;
    wc.hIcon         = g_hIcon;
    wc.hIconSm       = g_hIcon;
    RegisterClassExW(&wc);

    HDC hdcScreen = GetDC(nullptr);
    if (hdcScreen) {
        g_dpi = GetDeviceCaps(hdcScreen, LOGPIXELSX);
        ReleaseDC(nullptr, hdcScreen);
    }

    RECT rc{ 0, 0, S(BASE_W), S(BASE_H) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(
        WS_EX_CONTROLPARENT, kClassName, L"Vincenzo Control Panel", style,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) {
        if (g_pLogo) delete g_pLogo;
        if (g_pBg)   delete g_pBg;
        Gdiplus::GdiplusShutdown(g_gdipToken);
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_pLogo) { delete g_pLogo; g_pLogo = nullptr; }
    if (g_pBg)   { delete g_pBg;   g_pBg   = nullptr; }
    Gdiplus::GdiplusShutdown(g_gdipToken);
    if (hMutex) CloseHandle(hMutex);
    return (int)msg.wParam;
}
