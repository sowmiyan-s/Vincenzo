#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <shlwapi.h>
#include <string>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shlwapi.lib")

namespace {

constexpr int IDC_BTN_START  = 101;
constexpr int IDC_HOTKEY_BOX = 102;
constexpr int IDC_BTN_APPLY  = 103;
constexpr int IDC_BTN_END    = 104;
constexpr int IDC_LBL_STATUS = 105;
constexpr int HOTKEY_ID      = 1;

HWND g_hMain      = nullptr;
HWND g_hBtnStart  = nullptr;
HWND g_hHotkey    = nullptr;
HWND g_hBtnApply  = nullptr;
HWND g_hBtnEnd    = nullptr;
HWND g_hStatus    = nullptr;
HFONT g_hFont     = nullptr;
HFONT g_hFontBold = nullptr;

// Default hotkey: Ctrl + Shift + Space
UINT g_hkMod = MOD_CONTROL | MOD_SHIFT;
UINT g_hkVk  = VK_SPACE;

std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    PathRemoveFileSpecW(buf);
    return buf;
}

bool IsProcessRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

void KillProcessByName(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{ sizeof(pe) };
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    TerminateProcess(hProc, 0);
                    CloseHandle(hProc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

void UpdateStatusUI() {
    bool running = IsProcessRunning(L"quicksearch.exe");
    SetWindowTextW(g_hStatus, running ? L"Status: Running" : L"Status: Stopped");
    EnableWindow(g_hBtnStart, !running);
    EnableWindow(g_hBtnEnd, running);
}

void StartQuickSearch() {
    if (IsProcessRunning(L"quicksearch.exe")) {
        UpdateStatusUI();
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
        MessageBoxW(g_hMain, L"Could not launch quicksearch.exe.\nMake sure it is in the same folder.", L"Vincenzo", MB_ICONERROR | MB_OK);
    }
    UpdateStatusUI();
}

void StopQuickSearch() {
    KillProcessByName(L"quicksearch.exe");
    KillProcessByName(L"qshelper.exe");
    UpdateStatusUI();
}

void ApplyHotkeyFromControl() {
    LRESULT res = SendMessageW(g_hHotkey, HKM_GETHOTKEY, 0, 0);
    BYTE vk = LOBYTE(LOWORD(res));
    BYTE hkFlags = HIBYTE(LOWORD(res));
    if (vk == 0) {
        MessageBoxW(g_hMain, L"Please press a valid hotkey combination.", L"Vincenzo", MB_ICONWARNING | MB_OK);
        return;
    }

    UINT mods = 0;
    if (hkFlags & HOTKEYF_SHIFT)   mods |= MOD_SHIFT;
    if (hkFlags & HOTKEYF_CONTROL) mods |= MOD_CONTROL;
    if (hkFlags & HOTKEYF_ALT)     mods |= MOD_ALT;

    UnregisterHotKey(g_hMain, HOTKEY_ID);
    if (RegisterHotKey(g_hMain, HOTKEY_ID, mods | MOD_NOREPEAT, vk)) {
        g_hkMod = mods;
        g_hkVk  = vk;
    } else {
        // Restore previous hotkey if registration fails
        RegisterHotKey(g_hMain, HOTKEY_ID, g_hkMod | MOD_NOREPEAT, g_hkVk);
        MessageBoxW(g_hMain, L"Failed to register hotkey. It may be in use by another app.", L"Vincenzo", MB_ICONERROR | MB_OK);
    }
}

void SetInitialHotkeyControl() {
    BYTE hkFlags = 0;
    if (g_hkMod & MOD_SHIFT)   hkFlags |= HOTKEYF_SHIFT;
    if (g_hkMod & MOD_CONTROL) hkFlags |= HOTKEYF_CONTROL;
    if (g_hkMod & MOD_ALT)     hkFlags |= HOTKEYF_ALT;
    SendMessageW(g_hHotkey, HKM_SETHOTKEY, MAKEWORD(g_hkVk, hkFlags), 0);
    RegisterHotKey(g_hMain, HOTKEY_ID, g_hkMod | MOD_NOREPEAT, g_hkVk);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hMain = hwnd;
        g_hFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_hFontBold = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        g_hStatus = CreateWindowW(L"STATIC", L"Status: Stopped",
                                  WS_CHILD | WS_VISIBLE | SS_LEFT,
                                  20, 16, 260, 22, hwnd, (HMENU)IDC_LBL_STATUS, nullptr, nullptr);
        SendMessageW(g_hStatus, WM_SETFONT, (WPARAM)g_hFontBold, TRUE);

        g_hBtnStart = CreateWindowW(L"BUTTON", L"Start",
                                    WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                    20, 48, 125, 34, hwnd, (HMENU)IDC_BTN_START, nullptr, nullptr);
        SendMessageW(g_hBtnStart, WM_SETFONT, (WPARAM)g_hFont, TRUE);

        g_hBtnEnd = CreateWindowW(L"BUTTON", L"End",
                                  WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                  155, 48, 125, 34, hwnd, (HMENU)IDC_BTN_END, nullptr, nullptr);
        SendMessageW(g_hBtnEnd, WM_SETFONT, (WPARAM)g_hFont, TRUE);

        HWND hLblHk = CreateWindowW(L"STATIC", L"Hotkey (Start):",
                                    WS_CHILD | WS_VISIBLE | SS_LEFT,
                                    20, 96, 110, 20, hwnd, nullptr, nullptr, nullptr);
        SendMessageW(hLblHk, WM_SETFONT, (WPARAM)g_hFont, TRUE);

        g_hHotkey = CreateWindowExW(0, HOTKEY_CLASSW, L"",
                                    WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP,
                                    20, 118, 180, 26, hwnd, (HMENU)IDC_HOTKEY_BOX, nullptr, nullptr);
        SendMessageW(g_hHotkey, WM_SETFONT, (WPARAM)g_hFont, TRUE);

        g_hBtnApply = CreateWindowW(L"BUTTON", L"Set",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    208, 118, 72, 26, hwnd, (HMENU)IDC_BTN_APPLY, nullptr, nullptr);
        SendMessageW(g_hBtnApply, WM_SETFONT, (WPARAM)g_hFont, TRUE);

        SetInitialHotkeyControl();
        UpdateStatusUI();
        SetTimer(hwnd, 1, 1000, nullptr);
        return 0;
    }
    case WM_TIMER:
        UpdateStatusUI();
        return 0;
    case WM_HOTKEY:
        if (wParam == HOTKEY_ID) {
            StartQuickSearch();
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == IDC_BTN_START) {
            StartQuickSearch();
        } else if (id == IDC_BTN_END) {
            StopQuickSearch();
        } else if (id == IDC_BTN_APPLY) {
            ApplyHotkeyFromControl();
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        UnregisterHotKey(hwnd, HOTKEY_ID);
        if (g_hFont) DeleteObject(g_hFont);
        if (g_hFontBold) DeleteObject(g_hFontBold);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_HOTKEY_CLASS };
    InitCommonControlsEx(&icc);

    const wchar_t* clsName = L"VincenzoControlPanelClass";
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = clsName;
    wc.hIcon         = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    RECT rc{ 0, 0, 300, 165 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(
        0, clsName, L"Vincenzo Control Panel", style,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) return 1;
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}
