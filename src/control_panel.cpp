#include <windows.h>
#include <commctrl.h>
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

namespace {

constexpr int IDC_NAV_HOME     = 101;
constexpr int IDC_NAV_CONTROLS = 102;
constexpr int IDC_GRP_HOME     = 103;
constexpr int IDC_LBL_STATUS   = 104;
constexpr int IDC_BTN_START    = 105;
constexpr int IDC_BTN_STOP     = 106;
constexpr int IDC_LBL_INFO     = 107;
constexpr int IDC_GRP_CONTROLS = 108;
constexpr int IDC_LIST_KEYS    = 109;

constexpr int WIN_W = 640;
constexpr int WIN_H = 400;
constexpr int NAV_W = 140;

enum class Tab { Home, Controls };

HWND g_hMain        = nullptr;
HWND g_hNavHome     = nullptr;
HWND g_hNavControls = nullptr;
HWND g_hGrpHome     = nullptr;
HWND g_hLblStatus   = nullptr;
HWND g_hBtnStart    = nullptr;
HWND g_hBtnStop     = nullptr;
HWND g_hLblInfo     = nullptr;
HWND g_hGrpControls = nullptr;
HWND g_hListKeys    = nullptr;

HFONT g_fUi         = nullptr;
HFONT g_fBold       = nullptr;
Tab g_activeTab     = Tab::Home;
bool g_isRunning    = false;
ULONG_PTR g_gdipToken = 0;
Gdiplus::Bitmap* g_pLogo = nullptr;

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
    bool nowRunning = IsProcessRunning(L"quicksearch.exe");
    if (nowRunning != g_isRunning) {
        g_isRunning = nowRunning;
        SetWindowTextW(g_hLblStatus, g_isRunning ? L"Status: Running" : L"Status: Stopped");
        EnableWindow(g_hBtnStart, !g_isRunning);
        EnableWindow(g_hBtnStop, g_isRunning);
    }
}

void SwitchTab(Tab tab) {
    g_activeTab = tab;
    int homeShow = (tab == Tab::Home) ? SW_SHOW : SW_HIDE;
    int ctrlShow = (tab == Tab::Controls) ? SW_SHOW : SW_HIDE;

    ShowWindow(g_hGrpHome, homeShow);
    ShowWindow(g_hLblStatus, homeShow);
    ShowWindow(g_hBtnStart, homeShow);
    ShowWindow(g_hBtnStop, homeShow);
    ShowWindow(g_hLblInfo, homeShow);

    ShowWindow(g_hGrpControls, ctrlShow);
    ShowWindow(g_hListKeys, ctrlShow);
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

void LoadEmbeddedLogo(HINSTANCE hInst) {
    HRSRC hRes = FindResourceW(hInst, L"IDR_LOGO_PNG", RT_RCDATA);
    if (!hRes) return;
    DWORD sz = SizeofResource(hInst, hRes);
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem || sz == 0) return;
    void* pData = LockResource(hMem);
    if (!pData) return;

    HGLOBAL hBuf = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (!hBuf) return;
    void* pBuf = GlobalLock(hBuf);
    if (pBuf) {
        memcpy(pBuf, pData, sz);
        GlobalUnlock(hBuf);
        IStream* pStream = nullptr;
        if (SUCCEEDED(CreateStreamOnHGlobal(hBuf, TRUE, &pStream))) {
            g_pLogo = Gdiplus::Bitmap::FromStream(pStream);
            pStream->Release();
        } else {
            GlobalFree(hBuf);
        }
    } else {
        GlobalFree(hBuf);
    }
}

void PopulateShortcutsTable() {
    ListView_SetExtendedListViewStyle(g_hListKeys, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

    LVCOLUMNW col{};
    col.mask = LVCF_TEXT | LVCF_WIDTH;

    col.pszText = const_cast<wchar_t*>(L"Keys");
    col.cx = 125;
    ListView_InsertColumn(g_hListKeys, 0, &col);

    col.pszText = const_cast<wchar_t*>(L"Action");
    col.cx = 205;
    ListView_InsertColumn(g_hListKeys, 1, &col);

    col.pszText = const_cast<wchar_t*>(L"Works");
    col.cx = 130;
    ListView_InsertColumn(g_hListKeys, 2, &col);

    struct Row { const wchar_t* keys; const wchar_t* action; const wchar_t* works; };
    const Row rows[] = {
        { L"Alt + `",         L"Hide or show the overlay",               L"Anywhere" },
        { L"Alt + S",         L"Capture screenshot to sidebar",          L"Anywhere" },
        { L"Alt + R",         L"Restart the app",                        L"Anywhere" },
        { L"Alt + Q",         L"Quit cleanly",                           L"Anywhere" },
        { L"Ctrl + Alt + T",  L"Toggle typing mode",                     L"Anywhere" },
        { L"Ctrl + Alt + K",  L"Toggle Shift mode",                      L"Anywhere" },
        { L"Ctrl + V",        L"Paste into active chat box",             L"Over overlay" },
        { L"Ctrl + Tab",      L"Next AI tool",                           L"Over overlay" },
        { L"Ctrl + 1..7",     L"Switch to tools 1 through 7",            L"Over overlay" }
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

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g_hMain = hwnd;
        g_fUi = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, L"MS Shell Dlg 2");
        g_fBold = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, L"MS Shell Dlg 2");

        // Left navigation buttons
        g_hNavHome = CreateWindowW(L"BUTTON", L"Home",
                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   16, 112, 108, 28, hwnd, (HMENU)(INT_PTR)IDC_NAV_HOME, nullptr, nullptr);
        g_hNavControls = CreateWindowW(L"BUTTON", L"Controls",
                                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       16, 148, 108, 28, hwnd, (HMENU)(INT_PTR)IDC_NAV_CONTROLS, nullptr, nullptr);

        // Home view
        g_hGrpHome = CreateWindowW(L"BUTTON", L"Vincenzo Control Panel",
                                   WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
                                   NAV_W + 12, 14, WIN_W - NAV_W - 26, WIN_H - 28,
                                   hwnd, (HMENU)(INT_PTR)IDC_GRP_HOME, nullptr, nullptr);

        g_hLblStatus = CreateWindowW(L"STATIC", L"Status: Stopped",
                                     WS_CHILD | WS_VISIBLE | SS_LEFT,
                                     NAV_W + 30, 44, 300, 20, hwnd, (HMENU)(INT_PTR)IDC_LBL_STATUS, nullptr, nullptr);

        g_hBtnStart = CreateWindowW(L"BUTTON", L"Start",
                                    WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                    NAV_W + 30, 76, 110, 28, hwnd, (HMENU)(INT_PTR)IDC_BTN_START, nullptr, nullptr);

        g_hBtnStop = CreateWindowW(L"BUTTON", L"Stop",
                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   NAV_W + 150, 76, 110, 28, hwnd, (HMENU)(INT_PTR)IDC_BTN_STOP, nullptr, nullptr);

        g_hLblInfo = CreateWindowW(L"STATIC",
                                   L"Click Start to launch Vincenzo (quicksearch.exe).\r\n"
                                   L"Click Stop to close the application immediately.\r\n\r\n"
                                   L"Open Controls on the left to view all keyboard shortcuts.",
                                   WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   NAV_W + 30, 122, 430, 80, hwnd, (HMENU)(INT_PTR)IDC_LBL_INFO, nullptr, nullptr);

        // Controls view
        g_hGrpControls = CreateWindowW(L"BUTTON", L"Keyboard Shortcuts",
                                       WS_CHILD | BS_GROUPBOX,
                                       NAV_W + 12, 14, WIN_W - NAV_W - 26, WIN_H - 28,
                                       hwnd, (HMENU)(INT_PTR)IDC_GRP_CONTROLS, nullptr, nullptr);

        g_hListKeys = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                      WS_CHILD | LVS_REPORT | LVS_SINGLESEL,
                                      NAV_W + 24, 38, WIN_W - NAV_W - 50, WIN_H - 66,
                                      hwnd, (HMENU)(INT_PTR)IDC_LIST_KEYS, nullptr, nullptr);

        for (HWND h : { g_hNavHome, g_hNavControls, g_hGrpHome, g_hBtnStart, g_hBtnStop, g_hLblInfo, g_hGrpControls, g_hListKeys }) {
            SendMessageW(h, WM_SETFONT, (WPARAM)g_fUi, TRUE);
        }
        SendMessageW(g_hLblStatus, WM_SETFONT, (WPARAM)g_fBold, TRUE);

        PopulateShortcutsTable();

        g_isRunning = IsProcessRunning(L"quicksearch.exe");
        SetWindowTextW(g_hLblStatus, g_isRunning ? L"Status: Running" : L"Status: Stopped");
        EnableWindow(g_hBtnStart, !g_isRunning);
        EnableWindow(g_hBtnStop, g_isRunning);
        SetTimer(hwnd, 1, 1000, nullptr);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);

        // Draw classic sunken vertical separator between nav and content
        RECT rcSep{ NAV_W, 12, NAV_W + 2, WIN_H - 12 };
        DrawEdge(hdc, &rcSep, EDGE_ETCHED, BF_LEFT);

        // Draw logo in top-left of nav
        if (g_pLogo && g_pLogo->GetLastStatus() == Gdiplus::Ok) {
            Gdiplus::Graphics g(hdc);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.DrawImage(g_pLogo, 30.0f, 16.0f, 80.0f, 80.0f);
        }

        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        UpdateStatusUI();
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == IDC_NAV_HOME) {
            SwitchTab(Tab::Home);
        } else if (id == IDC_NAV_CONTROLS) {
            SwitchTab(Tab::Controls);
        } else if (id == IDC_BTN_START) {
            StartQuickSearch();
        } else if (id == IDC_BTN_STOP) {
            StopQuickSearch();
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        if (g_fUi)   DeleteObject(g_fUi);
        if (g_fBold) DeleteObject(g_fBold);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    Gdiplus::GdiplusStartupInput gdipIn;
    Gdiplus::GdiplusStartup(&g_gdipToken, &gdipIn, nullptr);
    LoadEmbeddedLogo(hInst);

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    const wchar_t* clsName = L"VincenzoControlPanelClass";
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = clsName;
    wc.hIcon         = LoadIconW(hInst, L"IDI_APPICON");
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    RECT rc{ 0, 0, WIN_W, WIN_H };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(
        0, clsName, L"Vincenzo Control Panel", style,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) {
        if (g_pLogo) delete g_pLogo;
        Gdiplus::GdiplusShutdown(g_gdipToken);
        return 1;
    }
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_pLogo) { delete g_pLogo; g_pLogo = nullptr; }
    Gdiplus::GdiplusShutdown(g_gdipToken);
    return (int)msg.wParam;
}
