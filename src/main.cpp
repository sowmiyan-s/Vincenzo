// ============================================================================
//  QuickSearch — CEF (Chromium Embedded Framework) SEB overlay.
//
//  Same job as the WebView2 overlay (float on top, host into the SEB client
//  window, survive its close, desktop handoff) but the page runs in CEF with
//  off-screen rendering: we own the framebuffer, so the overlay is one single
//  layered/child window again (no foreign child HWND), screenshots come from
//  our own DIB, and input is injected with CefBrowserHost::SendMouse*Event —
//  the exact shape of the proven Ultralight overlay.
//
//  Process naming: WebView2 could NOT be renamed (loader hardcodes
//  msedgewebview2.exe; the browser binary self-gates under any other name).
//  CEF has no such restriction: CefSettings.browser_subprocess_path points at
//  OUR OWN helper exe (qshelper.exe), and every renderer/utility
//  subprocess is launched as a copy of it with --type=... args. Task Manager
//  therefore shows only QuickSearch.exe + qshelper.exe — no chrome,
//  msedge, or Chromium branding anywhere.
//
//  Rendering: CEF OSR paints BGRA into our page DIB via OnPaint; we composite
//  page + header + sidebar into one DIB and present it with
//  UpdateLayeredWindow (standalone) or BitBlt in WM_PAINT (hosted child).
//  CPU only: --disable-gpu (software raster), per the long-standing
//  requirement. Login persists via a cache dir under %LOCALAPPDATA%\QuickSearch.
//
//  Input model (click-through, per the latest accepted overlay):
//   - The overlay is WS_EX_TRANSPARENT/WS_EX_NOACTIVATE: the OS never
//     activates us and physical input falls through.
//   - A low-level mouse hook consumes input over the overlay and re-delivers
//     it to CEF via SendMouseMoveEvent/SendMouseClickEvent/SendMouseWheelEvent
//     — no focus steal, SEB keeps the foreground, native cursor stays VISIBLE.
//   - The keyboard hook carries only the global chords; the page gets no
//     keyboard except Ctrl+V paste (injected into the composer).
//
//  Shortcuts: Alt+` hide/show | Alt+S (or Ctrl+Alt+S) screenshot | Alt+Q (or Ctrl+Alt+Q) quit
//  Window Controls: 'X' button collapses window into a floating, draggable circular widget. Click circle to restore.
//  Command line: --url <u> --notopmost --x --y --w --h
//               --hidden --handoff-event <name> --handoff-wait
// ============================================================================
#include <Windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <process.h>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <string>
#include <vector>
#include <atomic>
#include <algorithm>

#pragma comment(lib, "gdiplus.lib")
#include <objidl.h>   // IStream/PROPID required by the GDI+ headers
#include <gdiplus.h>

#include "include/cef_app.h"
#include "include/cef_client.h"
#include "include/cef_browser.h"
#include "include/cef_render_handler.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_display_handler.h"
#include "include/cef_load_handler.h"
#include "include/cef_command_line.h"
#include "include/cef_cookie.h"
#include "include/cef_preference.h"
#include "include/cef_task.h"
#include "supabase_client.h"
#include "auth_ui.h"
#include "vault_ui.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "rpcrt4.lib")
#pragma comment(lib, "advapi32.lib")
#include <aclapi.h>

// ---------------------------------------------------------------- settings & sites
struct SiteItem {
  std::wstring name;
  std::string defaultUrl;
  std::string currentUrl;
  COLORREF accentColor;
  int tabWidth = 0;
};

static std::vector<SiteItem> g_sites = {
  { L"Gemini",     "https://gemini.google.com/", "https://gemini.google.com/", RGB(0x42, 0x85, 0xF4), 0 },
  { L"Gmail",      "https://mail.google.com/",   "https://mail.google.com/",   RGB(0xEA, 0x43, 0x35), 0 },
  { L"ChatGPT",    "https://chatgpt.com/",       "https://chatgpt.com/",       RGB(0x10, 0xA3, 0x7F), 0 },
  { L"Perplexity", "https://www.perplexity.ai/", "https://www.perplexity.ai/", RGB(0x20, 0xB4, 0xCC), 0 },
  { L"DeepSeek",   "https://chat.deepseek.com/", "https://chat.deepseek.com/", RGB(0x4D, 0x6B, 0xFE), 0 },
  { L"Claude",     "https://claude.ai/",         "https://claude.ai/",         RGB(0xD9, 0x77, 0x57), 0 },
  { L"Google",     "https://www.google.com/",    "https://www.google.com/",    RGB(0x42, 0x85, 0xF4), 0 },
};

static int g_activeSite = 2; // ChatGPT default

enum HeaderControl {
  CTRL_NONE = 0,
  CTRL_BACK = 1,
  CTRL_FORWARD = 2,
  CTRL_RELOAD = 3,
  CTRL_SEARCH = 4,
  CTRL_CLEAR = 5,
  CTRL_TYPING = 6,
  CTRL_SHIFT = 7,
  CTRL_CLOSE = 8,
  CTRL_ACCOUNT = 9,
  CTRL_THEME = 10,
  CTRL_TAB_BASE = 100 // CTRL_TAB_BASE + i
};

struct ThemeColors {
  COLORREF bgBar;
  COLORREF bgRail;
  COLORREF bgSidebar;
  COLORREF border;
  COLORREF pillBg;
  COLORREF pillHover;
  COLORREF pillActive;
  COLORREF pillBorder;
  COLORREF accent;
  COLORREF textPrimary;
  COLORREF textMuted;
  COLORREF textDim;
};

static bool g_darkTheme = true;

static const ThemeColors& GetTheme() {
  static const ThemeColors kDark = {
    RGB(0x0A, 0x0A, 0x0E), // bgBar
    RGB(0x08, 0x08, 0x0C), // bgRail
    RGB(0x0A, 0x0A, 0x0E), // bgSidebar
    RGB(0x28, 0x1A, 0x22), // border
    RGB(0x14, 0x14, 0x1C), // pillBg
    RGB(0x20, 0x18, 0x22), // pillHover
    RGB(0x26, 0x12, 0x1C), // pillActive
    RGB(0x2C, 0x20, 0x2A), // pillBorder
    RGB(0xE1, 0x1D, 0x48), // accent (crimson)
    RGB(0xF8, 0xFA, 0xFC), // textPrimary
    RGB(0x94, 0xA3, 0xB8), // textMuted
    RGB(0x47, 0x55, 0x69)  // textDim
  };
  static const ThemeColors kLight = {
    RGB(0xF3, 0xF4, 0xF8), // bgBar
    RGB(0xEB, 0xED, 0xF3), // bgRail
    RGB(0xF3, 0xF4, 0xF8), // bgSidebar
    RGB(0xD4, 0xD8, 0xE2), // border
    RGB(0xE6, 0xE9, 0xF2), // pillBg
    RGB(0xDA, 0xDE, 0xEA), // pillHover
    RGB(0xFC, 0xE7, 0xED), // pillActive
    RGB(0xC6, 0xCC, 0xDA), // pillBorder
    RGB(0xE1, 0x1D, 0x48), // accent (crimson)
    RGB(0x0F, 0x17, 0x2A), // textPrimary
    RGB(0x47, 0x55, 0x69), // textMuted
    RGB(0x94, 0xA3, 0xB8)  // textDim
  };
  return g_darkTheme ? kDark : kLight;
}

static HeaderControl g_hoverCtrl = CTRL_NONE;
static bool g_canGoBack = false;
static bool g_canGoForward = false;
static bool g_isLoading = false;
static std::atomic<bool> g_typingEnabled{false};
static std::atomic<bool> g_shiftToggle{false};
static std::atomic<bool> g_allowExit{false};
static std::atomic<bool> g_isMiniCircle{false};

static std::string g_url    = "https://chatgpt.com/";
static std::string g_dataDir;                  // %LOCALAPPDATA%\QuickSearch
static int  g_x = 0, g_y = 0, g_w = 1280, g_h = 900;
static bool g_topmost = true;
static bool g_startHidden = false;

static const char* kAppName = "QuickSearch";

static sb::Client g_sb;
static std::atomic<bool> g_syncInProgress{false};
static std::atomic<bool> g_cloudRestored{false};
static bool g_accountSwitched = false;
static std::string g_lastCookieHash;
static int g_syncedCookieCount = 0;
static std::string g_syncStatusText = "Not synced";
static const UINT kSyncDoneMsg = WM_APP + 43;
static HANDLE g_cleanExitEvent = nullptr;

static void SignalCleanExit() {
  if (g_cleanExitEvent) SetEvent(g_cleanExitEvent);
}

// ---------------------------------------------------------------- logging
static void Log(const char* fmt, ...) {
  char buf[2048];
  va_list ap; va_start(ap, fmt);
  _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
  va_end(ap);
  OutputDebugStringA(buf); OutputDebugStringA("\n");
  char path[MAX_PATH];
  snprintf(path, sizeof(path), "%s\\overlay.log", g_dataDir.c_str());
  if (FILE* f = fopen(path, "a")) { fprintf(f, "%s\n", buf); fclose(f); }
}

static bool EnsureDir(const std::string& dir) {
  return CreateDirectoryA(dir.c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

static void HardenProcessSecurity() {
  HANDLE hProcess = GetCurrentProcess();
  PSID pEveryoneSid = nullptr;
  SID_IDENTIFIER_AUTHORITY SIDAuthWorld = SECURITY_WORLD_SID_AUTHORITY;
  if (!AllocateAndInitializeSid(&SIDAuthWorld, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &pEveryoneSid)) {
    Log("[protect] AllocateAndInitializeSid failed %lu", GetLastError());
    return;
  }

  EXPLICIT_ACCESS_W ea = {};
  ea.grfAccessPermissions = PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME;
  ea.grfAccessMode = DENY_ACCESS;
  ea.grfInheritance = NO_INHERITANCE;
  ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
  ea.Trustee.ptstrName = (LPWSTR)pEveryoneSid;

  PACL pOldAcl = nullptr;
  PSECURITY_DESCRIPTOR pSD = nullptr;
  DWORD res = GetSecurityInfo(hProcess, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, &pOldAcl, nullptr, &pSD);
  if (res == ERROR_SUCCESS) {
    PACL pNewAcl = nullptr;
    res = SetEntriesInAclW(1, &ea, pOldAcl, &pNewAcl);
    if (res == ERROR_SUCCESS) {
      DWORD setRes = SetSecurityInfo(hProcess, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION,
                                     nullptr, nullptr, pNewAcl, nullptr);
      if (setRes == ERROR_SUCCESS) {
        Log("[protect] Process termination & suspend protection active (DACL hardened)");
      } else {
        Log("[protect] SetSecurityInfo failed: %lu", setRes);
      }
      LocalFree(pNewAcl);
    } else {
      Log("[protect] SetEntriesInAcl failed: %lu", res);
    }
    LocalFree(pSD);
  } else {
    Log("[protect] GetSecurityInfo failed: %lu", res);
  }
  FreeSid(pEveryoneSid);
}

static std::string GetArg(int argc, char** argv, const char* name, const char* def) {
  for (int i = 1; i + 1 < argc; ++i)
    if (_stricmp(argv[i], name) == 0) return argv[i + 1];
  return def;
}
static bool HasArg(int argc, char** argv, const char* name) {
  for (int i = 1; i < argc; ++i)
    if (_stricmp(argv[i], name) == 0) return true;
  return false;
}

static std::wstring ToWide(const char* s) {
  int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  std::wstring out(len > 0 ? (size_t)len - 1 : 0, L'\0');
  if (len > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &out[0], len);
  return out;
}
static std::wstring ToWide(const std::string& s) { return ToWide(s.c_str()); }
static std::string ToUtf8(const wchar_t* s) {
  int len = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  std::string out(len > 0 ? (size_t)len - 1 : 0, '\0');
  if (len > 1) WideCharToMultiByte(CP_UTF8, 0, s, -1, &out[0], len, nullptr, nullptr);
  return out;
}

// ---------------------------------------------------------------- layout
// Window layout: [ 30px header (drag bar + tabs) ][ page (CEF OSR) | 96px sidebar ].
static const int kHeader = 30;    // top drag strip height, window px
static const int kLeftRail = 38;  // left AI tool icon rail width, window px
static const int kSidebar = 96;   // right screenshot strip width, window px

static int SidebarLeft(int clientW) { return clientW - kSidebar; }
static int PageWidth(int clientW) { int w = SidebarLeft(clientW) - kLeftRail; return w > 64 ? w : 64; }

// ---------------------------------------------------------------- GDI+ helpers
static ULONG_PTR g_gdiToken = 0;
static void EnsureGdiPlus() {
  if (!g_gdiToken) {
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&g_gdiToken, &input, nullptr);
  }
}

// ---------------------------------------------------------------- framebuffers
// Page DIB: what CEF paints via OnPaint (page px, top-down 32bpp BGRA).
static HDC     g_pageDC = nullptr;
static HBITMAP g_pageDib = nullptr, g_pageOld = nullptr;
static void*   g_pageBits = nullptr;
static int     g_pageW = 0, g_pageH = 0;

// Composite DIB: page + header + sidebar chrome, window client px. This is
// what UpdateLayeredWindow / WM_PAINT presents.
static HDC     g_memDC = nullptr;
static HBITMAP g_memDib = nullptr, g_memOld = nullptr;
static void*   g_memBits = nullptr;
static int     g_memW = 0, g_memH = 0;

static HWND g_hwnd = nullptr;

// CEF external-pump scheduling (used by OverlayApp below).
static constexpr UINT kCefWorkMsg  = WM_APP + 40;   // pump work, no delay
static constexpr UINT kCefTimerId  = 90;            // pump work, delayed
static constexpr UINT kPumpTimerId = 91;            // periodic safety pump

static void AllocPage(int w, int h) {
  if (w == g_pageW && h == g_pageH && g_pageDib) return;
  if (g_pageDC) { if (g_pageOld) SelectObject(g_pageDC, g_pageOld); DeleteDC(g_pageDC); g_pageDC = nullptr; }
  if (g_pageDib) { DeleteObject(g_pageDib); g_pageDib = nullptr; }
  g_pageBits = nullptr; g_pageW = g_pageH = 0;
  if (w <= 0 || h <= 0) return;
  HDC screen = GetDC(nullptr);
  g_pageDC = CreateCompatibleDC(screen);
  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  g_pageDib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &g_pageBits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!g_pageDib) { Log("[fb] page DIB alloc failed %lu", GetLastError()); return; }
  g_pageOld = (HBITMAP)SelectObject(g_pageDC, g_pageDib);
  g_pageW = w; g_pageH = h;
  memset(g_pageBits, 0xFF, (size_t)w * h * 4);   // white until first paint
}

static void EnsureComposite(int w, int h) {
  if (w == g_memW && h == g_memH && g_memDib) return;
  if (g_memDC) { if (g_memOld) SelectObject(g_memDC, g_memOld); DeleteDC(g_memDC); g_memDC = nullptr; }
  if (g_memDib) { DeleteObject(g_memDib); g_memDib = nullptr; }
  g_memBits = nullptr; g_memW = g_memH = 0;
  if (w <= 0 || h <= 0) return;
  HDC screen = GetDC(nullptr);
  g_memDC = CreateCompatibleDC(screen);
  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  g_memDib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &g_memBits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!g_memDib) { Log("[fb] composite DIB alloc failed %lu", GetLastError()); return; }
  g_memOld = (HBITMAP)SelectObject(g_memDC, g_memDib);
  g_memW = w; g_memH = h;
}

// Forward decls (defined below with the sidebar section).
static void DrawChrome(HDC hdc, int winW, int winH);
static void CompositeDragGhost(int winW, int winH);
static void ComposeAndPresent();
static void ComposeMiniCircle();
static void EnterMiniCircle();
static void RestoreFromMiniCircle();
static void DrawSidebarShotButton(HDC hdc, int winW, int hdr);
static void SwitchToSite(int index);
static HeaderControl HitTestHeader(int wx, int wy, int winW);
static void InitSiteTabs();
static void DeliverKeyToPage(unsigned msg, DWORD vkCode, DWORD scanCode, DWORD flags);

static void Present() {
  if (!g_hwnd || !g_memDib) return;
  if (GetParent(g_hwnd)) {            // hosted child: normal WM_PAINT path
    InvalidateRect(g_hwnd, nullptr, FALSE);
    return;
  }
  RECT rc;
  GetWindowRect(g_hwnd, &rc);
  SIZE size = { rc.right - rc.left, rc.bottom - rc.top };
  if (size.cx <= 0 || size.cy <= 0) return;
  POINT src = { 0, 0 };
  BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  HDC screen = GetDC(nullptr);
  UpdateLayeredWindow(g_hwnd, screen, nullptr, &size, g_memDC, &src, 0, &blend, ULW_ALPHA);
  ReleaseDC(nullptr, screen);
}

// Composite the page + chrome and push to screen. Cheap enough to run on
// every CEF OnPaint.
static void ComposeAndPresent() {
  if (!g_hwnd) return;
  if (g_isMiniCircle.load()) {
    ComposeMiniCircle();
    return;
  }
  RECT rc;
  GetClientRect(g_hwnd, &rc);
  int winW = rc.right - rc.left, winH = rc.bottom - rc.top;
  EnsureComposite(winW, winH);
  if (!g_memDC) return;
  int pageW = PageWidth(winW), pageH = winH - kHeader;
  if (pageW > 0 && pageH > 0 && g_pageDC) {
    if (g_pageW != pageW || g_pageH != pageH) AllocPage(pageW, pageH);
    BitBlt(g_memDC, kLeftRail, kHeader, g_pageW, g_pageH, g_pageDC, 0, 0, SRCCOPY);
  }
  DrawChrome(g_memDC, winW, winH);
  // Drag ghost is blended into the composite by CompositeDragGhost (defined
  // after the sidebar types it needs).
  CompositeDragGhost(winW, winH);
  // GDI drawing onto a 32bpp DIB leaves the alpha byte undefined/zero; the
  // overlay is fully opaque, so pin alpha at 255 for UpdateLayeredWindow.
  DWORD* px = (DWORD*)g_memBits;
  size_t n = (size_t)winW * winH;
  for (size_t i = 0; i < n; ++i) px[i] |= 0xFF000000;
  Present();
}

// ---------------------------------------------------------------- sidebar
// Right-hand strip holding screenshot thumbnails. Ctrl+Alt+S captures into the
// strip; drag a thumbnail onto the page and release to attach it to the
// ChatGPT composer. Full PNGs live under %LOCALAPPDATA%\QuickSearch\screenshots\
// and a DIB copy is placed on the clipboard.
static const int kThumbW = 80;
static const int kThumbPad = 8;
static const size_t kThumbMax = 40;
static const int kShotBtnH = 28;
static const int kShotBtnPad = 6;
static const int kThumbAreaTopOffset = kShotBtnPad + kShotBtnH + 10;
static bool g_shotBtnHover = false;

struct Thumb {
  std::vector<BYTE> px;   // premultiplied BGRA, w*h*4
  int w = 0, h = 0;
  std::string path;       // full-size PNG (injected on drop)
};

static std::vector<Thumb> g_thumbs;
static int  g_sidebarScroll = 0;
static int  g_thumbDrag = -1;       // thumbnail index being dragged
static POINT g_thumbDragPos = {};   // cursor in window px while dragging

static int ThumbY0(int i) {
  int y = kHeader + kThumbAreaTopOffset;
  for (int j = 0; j < i && j < (int)g_thumbs.size(); ++j)
    y += g_thumbs[j].h + kThumbPad;
  return y;
}
static int ThumbListH() {
  int y = kThumbPad;
  for (auto& t : g_thumbs) y += t.h + kThumbPad;
  return y;
}
static void SidebarScrollClamp(int clientH) {
  int avail = clientH - (kHeader + kThumbAreaTopOffset);
  int maxScroll = ThumbListH() - avail;
  if (maxScroll < 0) maxScroll = 0;
  if (g_sidebarScroll < 0) g_sidebarScroll = 0;
  if (g_sidebarScroll > maxScroll) g_sidebarScroll = maxScroll;
}
static int ThumbAt(int wx, int wy, int clientW) {
  if (wx < SidebarLeft(clientW)) return -1;
  int topY = kHeader + kThumbAreaTopOffset;
  if (wy < topY) return -1;
  for (int i = (int)g_thumbs.size() - 1; i >= 0; --i) {
    int ty = ThumbY0(i) - g_sidebarScroll;
    int tx = SidebarLeft(clientW) + kThumbPad;
    if (wx >= tx && wx < tx + g_thumbs[i].w && wy >= ty && wy < ty + g_thumbs[i].h)
      return i;
  }
  return -1;
}

static void AddThumb(const BYTE* bgra, int w, int h, const char* path) {
  if (!bgra || w <= 0 || h <= 0) return;
  Thumb t;
  t.path = path;
  t.w = kThumbW;
  t.h = (h * kThumbW + w / 2) / w;
  if (t.h < 24) t.h = 24;
  t.px.resize((size_t)kThumbW * t.h * 4);
  for (int y = 0; y < t.h; ++y) {
    int sy = (int)((long long)y * h / t.h);
    const BYTE* srow = bgra + (size_t)sy * w * 4;
    BYTE* drow = &t.px[(size_t)y * kThumbW * 4];
    for (int x = 0; x < kThumbW; ++x) {
      int sx = (int)((long long)x * w / kThumbW);
      memcpy(drow + (size_t)x * 4, srow + (size_t)sx * 4, 4);
    }
  }
  g_thumbs.push_back(std::move(t));
  while (g_thumbs.size() > kThumbMax) g_thumbs.erase(g_thumbs.begin());
  InvalidateRect(g_hwnd, nullptr, FALSE);
  ComposeAndPresent();
  Log("[thumb] added #%u %dx%d (total %u) <- %s",
      (unsigned)g_thumbs.size(), g_thumbs.back().w, g_thumbs.back().h,
      (unsigned)g_thumbs.size(), path);
}

// ---------------------------------------------------------------- drag ghost
// A small layered popup that follows the cursor while a thumbnail drag is in
// flight. The page pixels live in our DIB now, so a separate topmost window
// is the only way the ghost can float above the page.
namespace ghost {
static HWND g_hwnd = nullptr;
static HDC g_memDC = nullptr;
static HBITMAP g_dib = nullptr;
static HBITMAP g_old = nullptr;
static void* g_bits = nullptr;
static int g_w = 0, g_h = 0;

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM, LPARAM) {
  switch (msg) {
    case WM_NCHITTEST:     return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
  }
  return DefWindowProc(hwnd, msg, 0, 0);
}

static bool Create() {
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.lpszClassName = L"CefGhost";
  RegisterClassExW(&wc);
  g_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
                               WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                           wc.lpszClassName, L"", WS_POPUP,
                           0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
  return g_hwnd != nullptr;
}

// Show the ghost centered on a screen point using the thumb's pixels,
// pre-multiplied to 75% alpha so the page shows through a little.
static void Show(const Thumb& t, int sx, int sy) {
  if (!g_hwnd) return;
  if (t.w != g_w || t.h != g_h) {
    if (g_memDC) {
      if (g_old) SelectObject(g_memDC, g_old);
      DeleteDC(g_memDC); g_memDC = nullptr;
    }
    if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; }
    HDC screen = GetDC(nullptr);
    g_memDC = CreateCompatibleDC(screen);
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = t.w;
    bmi.bmiHeader.biHeight = -t.h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    g_dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!g_dib) return;
    g_old = (HBITMAP)SelectObject(g_memDC, g_dib);
    g_w = t.w; g_h = t.h;
  }
  DWORD* dst = (DWORD*)g_bits;
  for (size_t i = 0; i < (size_t)t.w * t.h; ++i) {
    DWORD s = ((const DWORD*)t.px.data())[i];
    BYTE a = (BYTE)(s >> 24);
    a = (BYTE)((unsigned)a * 3 / 4);
    dst[i] = (a << 24) | (((s & 0xFF) * a / 255) & 0xFF) |
             ((((s >> 8) & 0xFF) * a / 255 & 0xFF) << 8) |
             ((((s >> 16) & 0xFF) * a / 255 & 0xFF) << 16);
  }
  int x = sx - t.w / 2, y = sy - t.h / 2;
  SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, t.w, t.h,
               SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
  POINT src = { 0, 0 };
  SIZE size = { t.w, t.h };
  BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  HDC screen = GetDC(nullptr);
  UpdateLayeredWindow(g_hwnd, screen, nullptr, &size, g_memDC, &src, 0, &blend, ULW_ALPHA);
  ReleaseDC(nullptr, screen);
}
static void Hide() { if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE); }
// Re-assert topmost (the overlay's z-order watchdog also raises itself every
// few dozen ms and would otherwise overtake the ghost during a drag).
static void Raise() {
  if (g_hwnd && IsWindowVisible(g_hwnd))
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}
static void Destroy() {
  Hide();
  if (g_memDC) { if (g_old) SelectObject(g_memDC, g_old); DeleteDC(g_memDC); g_memDC = nullptr; }
  if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; }
  if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = nullptr; }
}
}  // namespace ghost

// ============================================================================
// Fake cursor (rendering only — per the accepted approach in Desktop/src:
// a 30x30 cyan arrow on a topmost layered popup, clipped to the overlay
// bounds, with balanced native-cursor suppression while it is shown)
// ============================================================================
namespace cursor {

static HWND g_hwnd = nullptr;
static HDC g_memDC = nullptr;
static HBITMAP g_dib = nullptr;
static HBITMAP g_oldBmp = nullptr;
static void* g_bits = nullptr;
static int g_nativeAdjustments = 0;
static POINT g_lastPos = { -1, -1 };
static RECT g_lastBounds = {};
static bool g_shown = false;

static LRESULT CALLBACK CursorWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  switch (msg) {
    case WM_NCHITTEST:     return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
  }
  return DefWindowProc(hwnd, msg, wParam, lParam);
}

static void HideNative() {
  if (g_nativeAdjustments == 0) {
    int displayCount = 0;
    do {
      displayCount = ShowCursor(FALSE);
      ++g_nativeAdjustments;
    } while (displayCount >= 0);
  }
}

static void RestoreNative() {
  while (g_nativeAdjustments > 0) {
    ShowCursor(TRUE);
    --g_nativeAdjustments;
  }
}

static bool Create() {
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = CursorWndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.lpszClassName = L"CefOvCursor";
  if (!RegisterClassExW(&wc)) {
    Log("cursor: RegisterClassEx failed (%lu)", GetLastError());
    return false;
  }
  g_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
                               WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                           wc.lpszClassName, L"", WS_POPUP,
                           0, 0, 30, 30, nullptr, nullptr, inst, nullptr);
  if (!g_hwnd) {
    Log("cursor: CreateWindowEx failed (%lu)", GetLastError());
    return false;
  }

  HDC screen = GetDC(nullptr);
  g_memDC = CreateCompatibleDC(screen);
  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = 30;
  bmi.bmiHeader.biHeight = -30;          // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  g_dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!g_dib) {
    Log("cursor: CreateDIBSection failed (%lu)", GetLastError());
    return false;
  }
  g_oldBmp = (HBITMAP)SelectObject(g_memDC, g_dib);

  // Arrow polygon: cyan fill, white 2px outline.
  POINT arrow[] = { {1, 1}, {1, 22}, {7, 16}, {12, 27}, {16, 25}, {11, 15}, {19, 15} };
  HBRUSH fill = CreateSolidBrush(RGB(0, 220, 255));
  HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
  HBRUSH oldBrush = (HBRUSH)SelectObject(g_memDC, fill);
  HPEN oldPen = (HPEN)SelectObject(g_memDC, pen);
  Polygon(g_memDC, arrow, (int)(sizeof(arrow) / sizeof(arrow[0])));
  SelectObject(g_memDC, oldBrush);
  SelectObject(g_memDC, oldPen);
  DeleteObject(fill);
  DeleteObject(pen);

  // GDI RGB drawing leaves alpha zero — set opaque alpha on visible pixels.
  DWORD* px = (DWORD*)g_bits;
  for (int i = 0; i < 30 * 30; ++i)
    if (px[i] != 0) px[i] |= 0xFF000000;

  return true;
}

static void Hide() {
  if (!g_shown) return;
  g_shown = false;
  ShowWindow(g_hwnd, SW_HIDE);
  RestoreNative();
}

// Position the fake cursor at the physical point, clipped to `bounds`.
static void Show(POINT pt, const RECT& bounds) {
  if (!g_hwnd) return;
  bool same = g_shown && g_lastPos.x == pt.x && g_lastPos.y == pt.y &&
              EqualRect(&g_lastBounds, &bounds);
  if (same) {
    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    return;
  }
  g_lastPos = pt;
  g_lastBounds = bounds;

  int x = pt.x - 1, y = pt.y - 1;   // one pixel above-left of the physical point

  RECT clip = bounds;
  OffsetRect(&clip, -x, -y);
  RECT self = { 0, 0, 30, 30 };
  IntersectRect(&clip, &clip, &self);
  if (IsRectEmpty(&clip)) { Hide(); return; }
  HRGN rgn = CreateRectRgnIndirect(&clip);
  if (SetWindowRgn(g_hwnd, rgn, TRUE) == 0) DeleteObject(rgn);  // Windows owns it on success

  SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, 30, 30,
               SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);

  POINT src = { 0, 0 };
  SIZE size = { 30, 30 };
  BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  HDC screen = GetDC(nullptr);
  BOOL ok = UpdateLayeredWindow(g_hwnd, screen, nullptr, &size, g_memDC, &src, 0, &blend, ULW_ALPHA);
  ReleaseDC(nullptr, screen);
  if (!ok) { Hide(); return; }

  HideNative();
  g_shown = true;
}

static void Destroy() {
  Hide();
  if (g_memDC) {
    if (g_oldBmp) SelectObject(g_memDC, g_oldBmp);
    DeleteDC(g_memDC);
    g_memDC = nullptr;
  }
  if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; }
  if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = nullptr; }
}

}  // namespace cursor

// ---------------------------------------------------------------- CEF glue
static CefRefPtr<CefBrowser> g_browser;

// ---------------------------------------------------------------- Cloud Cookie Sync
namespace cookiesync {

static std::string Fnv1aHash(const std::string& s) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  char buf[32];
  snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
  return std::string(buf);
}

struct CookieRecord {
  std::string name;
  std::string value;
  std::string domain;
  std::string path;
  bool secure = false;
  bool httponly = false;
  bool hasExpires = false;
  int64_t expires = 0;
  int sameSite = 0;
  int priority = 1;
};

class RestoreTask : public CefTask {
 public:
  RestoreTask(std::vector<CookieRecord> records, bool reloadAfter)
      : records_(std::move(records)), reloadAfter_(reloadAfter) {}

  void Execute() override {
    CefRefPtr<CefCookieManager> mgr = CefCookieManager::GetGlobalManager(nullptr);
    if (!mgr) {
      Log("[sync] CefCookieManager unavailable");
      return;
    }
    int applied = 0;
    for (const auto& rec : records_) {
      if (rec.name.empty() || rec.domain.empty()) continue;
      CefCookie c = {};
      CefString(&c.name).FromString(rec.name);
      CefString(&c.value).FromString(rec.value);
      // RFC 6265bis: __Host- cookies must be host-only (empty domain) and path "/"
      if (rec.name.rfind("__Host-", 0) != 0) {
        CefString(&c.domain).FromString(rec.domain);
      }
      CefString(&c.path).FromString(rec.path.empty() ? "/" : rec.path);
      c.secure = (rec.secure || rec.sameSite == 1 || rec.name.rfind("__Host-", 0) == 0 || rec.name.rfind("__Secure-", 0) == 0) ? 1 : 0;
      c.httponly = rec.httponly ? 1 : 0;
      c.has_expires = rec.hasExpires ? 1 : 0;
      c.expires.val = rec.expires;
      c.same_site = (cef_cookie_same_site_t)rec.sameSite;
      c.priority = (cef_cookie_priority_t)rec.priority;

      std::string host = rec.domain;
      if (!host.empty() && host.front() == '.') host = host.substr(1);
      std::string p = rec.path.empty() ? "/" : rec.path;
      if (p.front() != '/') p = "/" + p;
      std::string url = (c.secure ? "https://" : "http://") + host + p;

      if (mgr->SetCookie(CefString(url), c, nullptr)) {
        ++applied;
      }
    }
    mgr->FlushStore(nullptr);
    Log("[sync] restored %d/%d cookies into CEF", applied, (int)records_.size());
    if (reloadAfter_ && g_browser && g_browser->GetMainFrame()) {
      std::string curUrl = g_browser->GetMainFrame()->GetURL().ToString();
      if (curUrl.empty() || curUrl == "about:blank") {
        g_browser->GetMainFrame()->LoadURL(CefString(g_url.c_str()));
      } else if (applied > 0) {
        g_browser->Reload();
      }
    }
  }

 private:
  std::vector<CookieRecord> records_;
  bool reloadAfter_;
  IMPLEMENT_REFCOUNTING(RestoreTask);
};

class CookieExportVisitor : public CefCookieVisitor {
 public:
  explicit CookieExportVisitor(bool force, HANDLE doneEvent = nullptr)
      : force_(force), doneEvent_(doneEvent) {}

  ~CookieExportVisitor() override {
    if (doneEvent_ && !uploadStarted_) {
      SetEvent(doneEvent_);
    }
  }

  bool Visit(const CefCookie& cookie, int count, int total, bool& deleteCookie) override {
    deleteCookie = false;
    std::string name = CefString(&cookie.name).ToString();
    std::string value = CefString(&cookie.value).ToString();
    std::string domain = CefString(&cookie.domain).ToString();
    std::string path = CefString(&cookie.path).ToString();

    char numBuf[128];
    snprintf(numBuf, sizeof(numBuf),
             ",\"s\":%d,\"h\":%d,\"he\":%d,\"e\":%lld,\"ss\":%d,\"pr\":%d}",
             cookie.secure ? 1 : 0,
             cookie.httponly ? 1 : 0,
             cookie.has_expires ? 1 : 0,
             (long long)cookie.expires.val,
             (int)cookie.same_site,
             (int)cookie.priority);

    std::string item = "{\"n\":\"" + sb::json::Escape(name) +
                       "\",\"v\":\"" + sb::json::Escape(value) +
                       "\",\"d\":\"" + sb::json::Escape(domain) +
                       "\",\"p\":\"" + sb::json::Escape(path) + "\"" + numBuf;
    items_.push_back(std::move(item));

    if (count == total - 1) {
      if (items_.empty() || (!force_ && !g_cloudRestored.load())) {
        if (doneEvent_) SetEvent(doneEvent_);
        return true;
      }

      std::string arr = "[";
      for (size_t i = 0; i < items_.size(); ++i) {
        if (i > 0) arr += ",";
        arr += items_[i];
      }
      arr += "]";

      std::string hash = Fnv1aHash(arr);
      if (!force_ && hash == g_lastCookieHash) {
        if (doneEvent_) SetEvent(doneEvent_);
        return true;
      }
      if (g_syncInProgress.exchange(true)) {
        if (doneEvent_) SetEvent(doneEvent_);
        return true;
      }
      if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);

      uploadStarted_ = true;
      int cookieCount = (int)items_.size();
      HWND notifyHwnd = g_hwnd;
      HANDLE ev = doneEvent_;
      std::thread([arr = std::move(arr), hash, cookieCount, notifyHwnd, ev]() {
        std::string err;
        bool ok = g_sb.SaveCookies(arr, cookieCount, err);
        if (ok) {
          g_lastCookieHash = hash;
          g_syncedCookieCount = cookieCount;
          char msg[64];
          snprintf(msg, sizeof(msg), "Synced (%d cookies)", cookieCount);
          g_syncStatusText = msg;
          Log("[sync] uploaded %d cookies to Supabase", cookieCount);
        } else {
          g_syncStatusText = "Sync failed: " + err;
          Log("[sync] upload failed: %s", err.c_str());
        }
        g_syncInProgress.store(false);
        if (ev) SetEvent(ev);
        if (notifyHwnd) PostMessage(notifyHwnd, kSyncDoneMsg, ok ? 1 : 0, 0);
      }).detach();
    }
    return true;
  }

 private:
  bool force_;
  HANDLE doneEvent_;
  bool uploadStarted_ = false;
  std::vector<std::string> items_;
  IMPLEMENT_REFCOUNTING(CookieExportVisitor);
};

static void UploadCookies(bool force, HANDLE doneEvent = nullptr) {
  if (!g_sb.IsSignedIn()) {
    if (doneEvent) SetEvent(doneEvent);
    return;
  }
  CefRefPtr<CefCookieManager> mgr = CefCookieManager::GetGlobalManager(nullptr);
  if (!mgr) {
    if (doneEvent) SetEvent(doneEvent);
    return;
  }
  if (!mgr->VisitAllCookies(new CookieExportVisitor(force, doneEvent))) {
    if (doneEvent) SetEvent(doneEvent);
  }
}

static void RestoreCookiesFromCloud(bool reloadAfter) {
  if (!g_sb.IsSignedIn()) return;
  if (g_syncInProgress.exchange(true)) return;
  HWND notifyHwnd = g_hwnd;
  std::thread([reloadAfter, notifyHwnd]() {
    std::string cookiesJson, updatedAt, err;
    int count = 0;
    bool ok = g_sb.FetchCookies(cookiesJson, count, updatedAt, err);
    if (ok) {
      sb::json::Value arr;
      std::vector<CookieRecord> recs;
      if (sb::json::Parse(cookiesJson, arr) && arr.type == sb::json::Value::J_ARR) {
        recs.reserve(arr.arrVal.size());
        for (const auto& item : arr.arrVal) {
          CookieRecord r;
          r.name = item.GetStr("n");
          r.value = item.GetStr("v");
          r.domain = item.GetStr("d");
          r.path = item.GetStr("p", "/");
          r.secure = item.GetInt("s", 0) != 0;
          r.httponly = item.GetInt("h", 0) != 0;
          r.hasExpires = item.GetInt("he", 0) != 0;
          r.expires = item.GetInt("e", 0);
          r.sameSite = (int)item.GetInt("ss", 0);
          r.priority = (int)item.GetInt("pr", 1);
          recs.push_back(std::move(r));
        }
      }
      g_lastCookieHash = Fnv1aHash(cookiesJson);
      g_syncedCookieCount = (int)recs.size();
      char msg[64];
      snprintf(msg, sizeof(msg), "Restored (%d cookies)", g_syncedCookieCount);
      g_syncStatusText = msg;
      if (!recs.empty()) {
        CefPostTask(TID_UI, new RestoreTask(std::move(recs), reloadAfter));
      } else {
        Log("[sync] cloud cookie store is empty");
        if (reloadAfter) {
          CefPostTask(TID_UI, new RestoreTask({}, true));
        }
      }
      g_cloudRestored.store(true);
    } else {
      g_syncStatusText = "Restore failed: " + err;
      Log("[sync] fetch failed: %s", err.c_str());
      if (reloadAfter) {
        CefPostTask(TID_UI, new RestoreTask({}, true));
      }
    }
    g_syncInProgress.store(false);
    if (notifyHwnd) PostMessage(notifyHwnd, kSyncDoneMsg, ok ? 1 : 0, 0);
  }).detach();
}

static void ClearAllCookies() {
  CefRefPtr<CefCookieManager> mgr = CefCookieManager::GetGlobalManager(nullptr);
  if (mgr) {
    mgr->DeleteCookies(CefString(), CefString(), nullptr);
    mgr->FlushStore(nullptr);
  }
  g_lastCookieHash.clear();
  g_syncedCookieCount = 0;
  g_cloudRestored.store(false);
  g_syncStatusText = "Signed out";
}

}  // namespace cookiesync

// JS results ride back on the console: ExecuteJavaScript discards return
// values, so ExecJs wraps the snippet and logs 'CEFOV:<why>|<result>'.
static void ExecJs(const std::string& snippet, const char* why);

// Debug: dump a BGRA buffer to PNG (ground-truthing what CEF painted and
// what we present). Files land next to overlay.log.
static void DbgSavePng(const void* bgra, int w, int h, const char* name) {
  if (!bgra || w <= 0 || h <= 0) return;
  EnsureGdiPlus();
  Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppPARGB, (BYTE*)const_cast<void*>(bgra));
  char path[MAX_PATH * 2];
  snprintf(path, sizeof(path), "%s\\%s", g_dataDir.c_str(), name);
  CLSID pngClsid;
  UINT num = 0, sz = 0;
  Gdiplus::GetImageEncodersSize(&num, &sz);
  std::vector<char> buf(sz ? sz : 1);
  Gdiplus::GetImageEncoders(num, sz, (Gdiplus::ImageCodecInfo*)buf.data());
  for (UINT i = 0; i < num; ++i) {
    auto* info = (Gdiplus::ImageCodecInfo*)buf.data() + i;
    if (wcscmp(info->MimeType, L"image/png") == 0) {
      pngClsid = info->Clsid;
      bmp.Save(ToWide(path).c_str(), &pngClsid, nullptr);
      Log("[dbg] saved %s (%dx%d)", path, w, h);
      break;
    }
  }
}

class OverlayClient : public CefClient,
                      public CefRenderHandler,
                      public CefLifeSpanHandler,
                      public CefDisplayHandler,
                      public CefLoadHandler {
 public:
  OverlayClient() {}

  CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }

  // -- CefRenderHandler ------------------------------------------------------
  void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override {
    rect = CefRect(0, 0, g_pageW > 0 ? g_pageW : 64,
                         g_pageH > 0 ? g_pageH : 64);
  }

  bool GetScreenPoint(CefRefPtr<CefBrowser> browser, int viewX, int viewY,
                      int& screenX, int& screenY) override {
    if (!g_hwnd) return false;
    POINT p = { viewX + kLeftRail, viewY + kHeader };
    ClientToScreen(g_hwnd, &p);
    screenX = p.x; screenY = p.y;
    return true;
  }

  void OnPaint(CefRefPtr<CefBrowser> browser, PaintElementType type,
               const RectList& dirtyRects, const void* buffer,
               int width, int height) override {
    static int s_paintCount = 0;
    if (++s_paintCount <= 3 || s_paintCount % 600 == 0)
      Log("[paint] #%d type=%d %dx%d dirty=%d page=%dx%d", s_paintCount,
          (int)type, width, height, (int)dirtyRects.size(), g_pageW, g_pageH);
    if (type != PET_VIEW || !buffer || width <= 0 || height <= 0) return;
    if (s_paintCount == 1) DbgSavePng(buffer, width, height, "dbg-cef-buffer.png");
    if (width != g_pageW || height != g_pageH || !g_pageBits) {
      static int s_mismatch = 0;
      if (++s_mismatch <= 5)
        Log("[paint] SIZE MISMATCH paint=%dx%d page=%dx%d — dropped", width,
            height, g_pageW, g_pageH);
      return;
    }
    const BYTE* src = (const BYTE*)buffer;
    int stride = width * 4;
    if (dirtyRects.empty()) {
      memcpy(g_pageBits, src, (size_t)height * stride);
    } else {
      for (auto& r : dirtyRects) {
        if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0) continue;
        int x2 = r.x + r.width > width ? width : r.x + r.width;
        int y2 = r.y + r.height > height ? height : r.y + r.height;
        int w = x2 - r.x, h = y2 - r.y;
        if (w <= 0 || h <= 0) continue;
        for (int y = r.y; y < y2; ++y)
          memcpy((BYTE*)g_pageBits + (size_t)y * stride + (size_t)r.x * 4,
                 src + (size_t)y * stride + (size_t)r.x * 4, (size_t)w * 4);
      }
    }
    if (s_paintCount == 10 && g_memBits)
      DbgSavePng(g_memBits, g_memW, g_memH, "dbg-composite.png");
    ComposeAndPresent();
  }

  // OAuth and popups must load in the main browser frame on TID_UI so login/auth
  // works without cross-thread crashes.
  class PopupNavTask : public CefTask {
   public:
    PopupNavTask(CefRefPtr<CefBrowser> b, CefString u) : b_(b), u_(u) {}
    void Execute() override {
      if (b_ && b_->GetMainFrame()) {
        b_->GetMainFrame()->LoadURL(u_);
      }
    }
   private:
    CefRefPtr<CefBrowser> b_;
    CefString u_;
    IMPLEMENT_REFCOUNTING(PopupNavTask);
  };

  bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                     int popup_id, const CefString& target_url,
                     const CefString& target_frame_name,
                     WindowOpenDisposition target_disposition,
                     bool user_gesture, const CefPopupFeatures& popupFeatures,
                     CefWindowInfo& windowInfo, CefRefPtr<CefClient>& client,
                     CefBrowserSettings& settings,
                     CefRefPtr<CefDictionaryValue>& extra_info,
                     bool* no_javascript_access) override {
    std::string url = target_url.ToString();
    Log("[popup] intercepted '%s' (disposition=%d gesture=%d) -> loading in same browser",
        url.c_str(), (int)target_disposition, (int)user_gesture);
    if (!url.empty() && url != "about:blank") {
      CefPostTask(TID_UI, new PopupNavTask(browser, target_url));
    }
    return true;   // cancel the popup window
  }

  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override {
    g_browser = browser;
    Log("[cef] browser created id=%d", browser->GetIdentifier());
    if (browser->GetHost()) {
      browser->GetHost()->SetFocus(true);
      browser->GetHost()->WasResized();
    }
    if (g_sb.IsSignedIn()) {
      if (g_accountSwitched) {
        cookiesync::ClearAllCookies();
      }
      cookiesync::RestoreCookiesFromCloud(true);
    }
  }

  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override {
    if (g_browser && g_browser->IsSame(browser)) g_browser = nullptr;
  }

  // -- CefDisplayHandler -----------------------------------------------------
class GoogleCookieResetVisitor : public CefCookieVisitor {
 public:
  GoogleCookieResetVisitor(CefRefPtr<CefBrowser> browser, std::string reloadUrl)
      : browser_(browser), reloadUrl_(std::move(reloadUrl)) {}

  bool Visit(const CefCookie& cookie, int count, int total, bool& deleteCookie) override {
    std::string dom = CefString(&cookie.domain).ToString();
    if (dom.find("google.com") != std::string::npos ||
        dom.find("gstatic.com") != std::string::npos ||
        dom.find("youtube.com") != std::string::npos) {
      deleteCookie = true;
      ++deleted_;
    } else {
      deleteCookie = false;
    }
    if (count == total - 1) {
      Log("[cookie] GoogleCookieResetVisitor deleted %d Google cookies", deleted_);
      g_lastCookieHash.clear();
      if (browser_ && !reloadUrl_.empty()) {
        CefPostTask(TID_UI, new PopupNavTask(browser_, CefString(reloadUrl_)));
      }
    }
    return true;
  }

 private:
  CefRefPtr<CefBrowser> browser_;
  std::string reloadUrl_;
  int deleted_ = 0;
  IMPLEMENT_REFCOUNTING(GoogleCookieResetVisitor);
};

  void OnAddressChange(CefRefPtr<CefBrowser> browser,
                       CefRefPtr<CefFrame> frame,
                       const CefString& url) override {
    if (frame && frame->IsMain()) {
      std::string u = url.ToString();
      if (u.find("accounts.google.com/CookieMismatch") != std::string::npos) {
        static DWORD s_lastResetTick = 0;
        DWORD now = GetTickCount();
        if (now - s_lastResetTick > 3000) {
          s_lastResetTick = now;
          Log("[cookie] detected Google CookieMismatch — purging all Google cookies and reloading");
          std::string target = (g_activeSite >= 0 && g_activeSite < (int)g_sites.size())
                                   ? g_sites[g_activeSite].defaultUrl
                                   : "https://gemini.google.com/";
          if (g_activeSite >= 0 && g_activeSite < (int)g_sites.size()) {
            g_sites[g_activeSite].currentUrl = target;
          }
          CefRefPtr<CefCookieManager> mgr = CefCookieManager::GetGlobalManager(nullptr);
          if (mgr) {
            mgr->VisitAllCookies(new GoogleCookieResetVisitor(browser, target));
          }
        }
        return;
      }
      if (!u.empty() && u.find("about:blank") == std::string::npos) {
        if (g_activeSite >= 0 && g_activeSite < (int)g_sites.size()) {
          g_sites[g_activeSite].currentUrl = u;
        }
      }
    }
  }

  bool OnConsoleMessage(CefRefPtr<CefBrowser> browser, cef_log_severity_t level,
                        const CefString& message, const CefString& source,
                        int line) override {
    std::string m = message.ToString();
    if (m.compare(0, 6, "CEFOV:") == 0) {
      Log("[js] %s", m.c_str() + 6);
      return true;
    }
    return false;   // let CEF log the rest to cef.log
  }

  // -- CefLoadHandler --------------------------------------------------------
  void OnLoadingStateChange(CefRefPtr<CefBrowser> browser,
                            bool isLoading,
                            bool canGoBack,
                            bool canGoForward) override {
    g_isLoading = isLoading;
    g_canGoBack = canGoBack;
    g_canGoForward = canGoForward;
    InvalidateRect(g_hwnd, nullptr, FALSE);
    ComposeAndPresent();
  }

 private:
  IMPLEMENT_REFCOUNTING(OverlayClient);
  DISALLOW_COPY_AND_ASSIGN(OverlayClient);
};

static void InitSiteTabs() {
  HDC screen = GetDC(nullptr);
  HFONT fontBold = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  HGDIOBJ oldF = SelectObject(screen, fontBold);
  for (auto& s : g_sites) {
    SIZE sz = {};
    GetTextExtentPoint32W(screen, s.name.c_str(), (int)s.name.size(), &sz);
    s.tabWidth = sz.cx + 28;
    if (s.tabWidth < 58) s.tabWidth = 58;
  }
  SelectObject(screen, oldF);
  DeleteObject(fontBold);
  ReleaseDC(nullptr, screen);
}

static void ComputeSiteTabWidths(int startX, int maxX, std::vector<int>& outWidths) {
  int n = (int)g_sites.size();
  outWidths.assign(n, 0);
  if (n == 0 || maxX <= startX + 20) return;

  int gap = 4;
  int availTabsW = maxX - startX - gap * (n - 1);
  if (availTabsW < n * 24) {
    gap = 2;
    availTabsW = maxX - startX - gap * (n - 1);
  }
  if (availTabsW <= 0) return;

  int naturalSum = 0;
  for (int i = 0; i < n; ++i) {
    naturalSum += (g_sites[i].tabWidth > 0 ? g_sites[i].tabWidth : 58);
  }

  if (naturalSum <= availTabsW) {
    for (int i = 0; i < n; ++i) {
      outWidths[i] = g_sites[i].tabWidth > 0 ? g_sites[i].tabWidth : 58;
    }
    return;
  }

  int used = 0;
  for (int i = 0; i < n; ++i) {
    int nat = g_sites[i].tabWidth > 0 ? g_sites[i].tabWidth : 58;
    int w = (nat * availTabsW) / naturalSum;
    if (w < 22) w = 22;
    outWidths[i] = w;
    used += w;
  }
  // Trim 1px from widest tabs if rounding pushed us slightly over availTabsW
  while (used > availTabsW) {
    int best = -1;
    for (int i = 0; i < n; ++i) {
      if (outWidths[i] > 22 && (best < 0 || outWidths[i] > outWidths[best])) best = i;
    }
    if (best < 0) break;
    --outWidths[best];
    --used;
  }
}

static HeaderControl HitTestHeader(int wx, int wy, int winW) {
  if (wy < 0 || wy >= kHeader) return CTRL_NONE;

  int btnY0 = 3;
  int btnY1 = kHeader - 3;
  if (wy < btnY0 || wy > btnY1) {
    if (wx >= winW - 28 && wx <= winW - 4) return CTRL_CLOSE;
    if (wx >= SidebarLeft(winW) + 4 && wx <= winW - 32) return CTRL_CLEAR;
    return CTRL_NONE;
  }

  // CLOSE button (X) at far top-right
  if (wx >= winW - 28 && wx <= winW - 4) {
    return CTRL_CLOSE;
  }

  // CLEAR button above sidebar (left of Close button)
  if (wx >= SidebarLeft(winW) + 4 && wx <= winW - 32) {
    return CTRL_CLEAR;
  }

  // Left corner: Back, Forward, Reload/Stop, Theme toggle on top
  if (wx >= 6 && wx <= 30) return CTRL_BACK;
  if (wx >= 34 && wx <= 58) return CTRL_FORWARD;
  if (wx >= 62 && wx <= 88) return CTRL_RELOAD;
  if (wx >= 92 && wx <= 118) return CTRL_THEME;

  // Typing toggle button (anchored right before sidebar)
  int typX1 = SidebarLeft(winW) - 8;
  int typX0 = typX1 - 96;
  if (wx >= typX0 && wx <= typX1) {
    return CTRL_TYPING;
  }

  // Shift toggle button (anchored left of typing button)
  int shfX1 = typX0 - 8;
  int shfX0 = shfX1 - 96;
  if (wx >= shfX0 && wx <= shfX1) {
    return CTRL_SHIFT;
  }

  return CTRL_NONE;
}

static HeaderControl HitTestLeftRail(int wx, int wy, int winH) {
  if (wx < 0 || wx >= kLeftRail || wy < kHeader || wy >= winH) return CTRL_NONE;
  int y = kHeader + 8;
  for (int i = 0; i < (int)g_sites.size(); ++i) {
    if (wx >= 5 && wx <= 33 && wy >= y && wy <= y + 28) {
      return (HeaderControl)(CTRL_TAB_BASE + i);
    }
    y += 34;
    if (y + 28 > winH - 4) break;
  }
  return CTRL_NONE;
}

static void SwitchToSite(int index) {
  if (index < 0 || index >= (int)g_sites.size()) return;
  bool same = (index == g_activeSite);
  g_activeSite = index;

  if (g_browser && g_browser->GetMainFrame()) {
    std::string target = g_sites[index].currentUrl.empty() ? g_sites[index].defaultUrl : g_sites[index].currentUrl;
    if (same) {
      if (g_sites[index].currentUrl != g_sites[index].defaultUrl) {
        g_sites[index].currentUrl = g_sites[index].defaultUrl;
        target = g_sites[index].defaultUrl;
      }
    }
    Log("[site] switch to [%ls] -> %s", g_sites[index].name.c_str(), target.c_str());
    g_browser->GetMainFrame()->LoadURL(CefString(target));
    if (g_browser->GetHost()) {
      g_browser->GetHost()->SetFocus(true);
    }
  }
  InvalidateRect(g_hwnd, nullptr, FALSE);
  ComposeAndPresent();
}

class OverlayApp : public CefApp, public CefBrowserProcessHandler {
 public:
  OverlayApp() {}

  CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override {
    return this;
  }

  void OnScheduleMessagePumpWork(int64_t delay_ms) override {
    if (!g_hwnd) return;
    if (delay_ms <= 0) {
      PostMessageW(g_hwnd, kCefWorkMsg, 0, 0);
    } else {
      SetTimer(g_hwnd, kCefTimerId, (UINT)(delay_ms > 1000 ? 1000 : delay_ms), nullptr);
    }
  }

  void OnContextInitialized() override {
    CefRefPtr<CefPreferenceManager> prefs = CefPreferenceManager::GetGlobalPreferenceManager();
    if (prefs) {
      CefString err;
      CefRefPtr<CefValue> vZero = CefValue::Create();
      vZero->SetInt(0);
      prefs->SetPreference("profile.cookie_controls_mode", vZero, err);

      CefRefPtr<CefValue> vAllow = CefValue::Create();
      vAllow->SetInt(1);
      prefs->SetPreference("profile.default_content_setting_values.cookies", vAllow, err);

      CefRefPtr<CefValue> vFalse = CefValue::Create();
      vFalse->SetBool(false);
      prefs->SetPreference("profile.block_third_party_cookies", vFalse, err);
    }
  }

  void OnBeforeCommandLineProcessing(const CefString& process_type,
                                     CefRefPtr<CefCommandLine> command_line) override {
    // CPU-only rendering via SwiftShader (pure-software GL): the --disable-gpu
    // flags make CEF 154's OSR compositor emit BLANK white frames (JS/input
    // still work — exactly the "white overlay" bug). SwiftShader keeps the
    // compositor alive with no physical GPU.
    command_line->AppendSwitch("use-angle=swiftshader");
    command_line->AppendSwitch("enable-unsafe-swiftshader");
    command_line->AppendSwitch("no-first-run");
    command_line->AppendSwitch("disable-blink-features=AutomationControlled");
    command_line->AppendSwitchWithValue(
        "disable-features",
        "TrackingProtection3pcd,ThirdPartyStoragePartitioning,FedCm,FedCmWithoutThirdPartyCookies");
    // 2GB RAM / low-end PC optimizations
    command_line->AppendSwitchWithValue("renderer-process-limit", "1");
    command_line->AppendSwitch("process-per-site");
    command_line->AppendSwitch("disable-background-networking");
    command_line->AppendSwitch("disable-component-update");
    command_line->AppendSwitch("disable-extensions");
    command_line->AppendSwitchWithValue("js-flags", "--max-old-space-size=256");
  }

 private:
  IMPLEMENT_REFCOUNTING(OverlayApp);
  DISALLOW_COPY_AND_ASSIGN(OverlayApp);
};

// ---------------------------------------------------------------- JS helpers
static void ExecJs(const std::string& snippet, const char* why) {
  if (!g_browser) return;
  CefRefPtr<CefFrame> frame = g_browser->GetMainFrame();
  if (!frame) return;
  std::string js = "(function(){var __r=" + snippet +
                   ";if(window.console)console.log('CEFOV:" +
                   std::string(why) + "|'+__r);})();";
  frame->ExecuteJavaScript(CefString(js), frame->GetURL(), 0);
}

static void InjectImageIntoComposer(const char* pngPath);
static void PasteFromClipboard();

// ---------------------------------------------------------------- image injection
static std::string Base64Data(const BYTE* data, size_t n) {
  if (!data || !n) return "";
  static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    unsigned v = (unsigned)data[i] << 16;
    if (i + 1 < n) v |= (unsigned)data[i + 1] << 8;
    if (i + 2 < n) v |= (unsigned)data[i + 2];
    out += B64[(v >> 18) & 63];
    out += B64[(v >> 12) & 63];
    out += (i + 1 < n) ? B64[(v >> 6) & 63] : '=';
    out += (i + 2 < n) ? B64[v & 63] : '=';
  }
  return out;
}
static std::string Base64File(const char* path) {
  FILE* f = nullptr;
  if (fopen_s(&f, path, "rb") != 0 || !f) return "";
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n <= 0) { fclose(f); return ""; }
  std::string raw((size_t)n, '\0');
  size_t rd = fread(&raw[0], 1, (size_t)n, f);
  fclose(f);
  if (rd != (size_t)n) return "";
  return Base64Data((const BYTE*)raw.data(), (size_t)n);
}

// Dispatch a synthetic image paste into the ChatGPT composer so a screenshot
// lands in the input box as an attachment (same strategy as the Ultralight
// overlay: DataTransfer shim + ClipboardEvent, dispatched on the composer).
static void InjectImageIntoComposer(const char* pngPath) {
  std::string b64 = Base64File(pngPath);
  if (b64.empty()) { Log("[inject] could not read %s", pngPath); return; }
  std::string js =
      "(function(b64){var log=[];"
      "try{"
      "var bin=atob(b64);var arr=new Uint8Array(bin.length);"
      "for(var i=0;i<bin.length;i++)arr[i]=bin.charCodeAt(i);"
      "var file=new File([new Blob([arr],{type:'image/png'})],'overlay-screenshot.png',{type:'image/png'});"
      "log.push('file:'+file.size);"
      "}catch(e){return 'build-file-failed:'+e;}"
      "var t=null;"
      "try{"
      "function __ovDq(root,sel){if(root.querySelector){var r=root.querySelector(sel);if(r)return r;}"
      "var els=root.querySelectorAll?root.querySelectorAll('*'):[];"
      "for(var i=0;i<els.length;i++){if(els[i].shadowRoot){var r=__ovDq(els[i].shadowRoot,sel);if(r)return r;}}"
      "return null;}"
      "function __ovFind(){"
      "var t=__ovDq(document,'#prompt-textarea');"
      "if(!t)t=__ovDq(document,'[data-testid=\"composer-text-input\"]');"
      "if(!t)t=__ovDq(document,'div.ProseMirror[contenteditable=\"true\"]');"
      "if(!t)t=__ovDq(document,'rich-textarea [contenteditable=\"true\"]');"
      "if(!t){var ce=__ovDq(document,'[contenteditable=\"true\"]');if(ce&&(ce.offsetParent||ce.getClientRects().length))t=ce;}"
      "if(!t)t=__ovDq(document,'textarea');"
      "if(!t&&document.activeElement&&document.activeElement!==document.body)t=document.activeElement;"
      "return t;}"
      "t=__ovFind();"
      "if(!t||t===document.body)return 'no-target';"
      "t.focus();"
      "log.push('target:'+t.tagName);"
      "}catch(e){return 'target-failed:'+e;}"
      "function makeCD(dt){"
      "if(dt&&dt.items&&dt.items.add){try{dt.items.add(file);log.push('dt-add:ok');return dt;}catch(e){log.push('dt-add:fail');}}"
      "return {files:[file],types:['Files'],"
      "items:{length:1,0:{kind:'file',type:'image/png',getAsFile:function(){return file;}},add:function(){},clear:function(){}},"
      "getData:function(){return '';},setData:function(){return false}};"
      "}"
      "var cd=null;"
      "try{cd=makeCD(new DataTransfer());}catch(e){log.push('dt-ctor:fail');cd=makeCD(null);}"
      "var ev=null;"
      "try{"
      "ev=new ClipboardEvent('paste',{bubbles:true,cancelable:true,clipboardData:cd});"
      "if(!ev.clipboardData){ev=new Event('paste',{bubbles:true,cancelable:true});"
      "Object.defineProperty(ev,'clipboardData',{value:cd});log.push('ce:ctor-dropped-cd');}"
      "else log.push('ce:ctor-ok');"
      "}catch(e){"
      "ev=new Event('paste',{bubbles:true,cancelable:true});"
      "try{Object.defineProperty(ev,'clipboardData',{value:cd});log.push('ce:define');}"
      "catch(e2){ev.clipboardData=cd;log.push('ce:assign');}"
      "}"
      "var accepted=t.dispatchEvent(ev);"
      "log.push('dispatched:'+(accepted?'default':'prevented'));"
      "return log.join('|');"
      "})('";
  js += b64;
  js += "')";
  ExecJs(js, "inject");
}

static std::string JsQuote(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '"':  out += "\\\""; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:   out += c;
    }
  }
  return out;
}

// Ctrl+V over the overlay (chord from the low-level hook): text goes in via
// execCommand insertText on the composer; a clipboard IMAGE becomes a composer
// file attachment (InjectImageIntoComposer).
static void PasteFromClipboard() {
  if (!OpenClipboard(nullptr)) return;
  HANDLE h = GetClipboardData(CF_UNICODETEXT);
  if (h) {
    const wchar_t* w = (const wchar_t*)GlobalLock(h);
    if (w) {
      std::string text = ToUtf8(w);
      GlobalUnlock(h);
      CloseClipboard();
      std::string js =
          "(function(t){"
          "function __ovDq(root,sel){if(root.querySelector){var r=root.querySelector(sel);if(r)return r;}"
          "var els=root.querySelectorAll?root.querySelectorAll('*'):[];"
          "for(var i=0;i<els.length;i++){if(els[i].shadowRoot){var r=__ovDq(els[i].shadowRoot,sel);if(r)return r;}}"
          "return null;}"
          "var el=__ovDq(document,'#prompt-textarea');"
          "if(!el)el=__ovDq(document,'[data-testid=\"composer-text-input\"]');"
          "if(!el)el=__ovDq(document,'div.ProseMirror[contenteditable=\"true\"]');"
          "if(!el)el=__ovDq(document,'rich-textarea [contenteditable=\"true\"]');"
          "if(!el){var ce=__ovDq(document,'[contenteditable=\"true\"]');if(ce&&(ce.offsetParent||ce.getClientRects().length))el=ce;}"
          "if(!el)el=__ovDq(document,'textarea');"
          "if(!el&&document.activeElement&&document.activeElement!==document.body)el=document.activeElement;"
          "if(!el)return 'no-target';el.focus();"
          "var ok=false;"
          "try{ok=document.execCommand('insertText',false,t);}catch(e){}"
          "if(!ok){el.textContent+=t;}"
          "el.dispatchEvent(new Event('input',{bubbles:true}));"
          "return 'ok:'+t.length;})(\"" + JsQuote(text) + "\")";
      ExecJs(js, "paste-text");
      Log("[paste] injected %zu chars", text.size());
      return;
    }
    GlobalUnlock(h);
    CloseClipboard();
    return;
  }
  HANDLE hd = GetClipboardData(CF_DIB);
  if (hd) {
    auto* bih = (BITMAPINFOHEADER*)GlobalLock(hd);
    if (bih && bih->biBitCount == 32 && bih->biCompression == BI_RGB &&
        bih->biWidth > 0 && bih->biHeight != 0) {
      int w = (int)bih->biWidth;
      int hgt = bih->biHeight < 0 ? (int)-bih->biHeight : (int)bih->biHeight;
      const BYTE* bits = (const BYTE*)(bih + 1);
      int stride = w * 4;
      std::vector<BYTE> topdown;
      const BYTE* src = bits;
      if (bih->biHeight > 0) {   // bottom-up -> flip
        topdown.resize((size_t)w * hgt * 4);
        for (int y = 0; y < hgt; ++y)
          memcpy(&topdown[(size_t)y * stride], bits + (size_t)(hgt - 1 - y) * stride, (size_t)stride);
        src = topdown.data();
      }
      // Save through GDI+ (encode BGRA -> PNG).
      char tmp[MAX_PATH * 2];
      snprintf(tmp, sizeof(tmp), "%s\\clipboard-image.png", g_dataDir.c_str());
      bool ok = false;
      {
        EnsureGdiPlus();
        Gdiplus::Bitmap enc(w, hgt, stride, PixelFormat32bppPARGB,
                            const_cast<BYTE*>(src));
        CLSID pngClsid;
        UINT num = 0, sz = 0;
        Gdiplus::GetImageEncodersSize(&num, &sz);
        std::vector<char> buf(sz ? sz : 1);
        Gdiplus::GetImageEncoders(num, sz, (Gdiplus::ImageCodecInfo*)buf.data());
        for (UINT i = 0; i < num; ++i) {
          auto* info = (Gdiplus::ImageCodecInfo*)buf.data() + i;
          if (wcscmp(info->MimeType, L"image/png") == 0) {
            pngClsid = info->Clsid;
            ok = enc.Save(ToWide(tmp).c_str(), &pngClsid, nullptr) == Gdiplus::Ok;
            break;
          }
        }
      }
      GlobalUnlock(hd);
      CloseClipboard();
      if (ok) InjectImageIntoComposer(tmp);
      else Log("[paste] image: PNG encode failed");
      return;
    }
    if (bih) GlobalUnlock(hd);
  }
  CloseClipboard();
  Log("[paste] clipboard had neither text nor a 32-bit bitmap");
}

// ---------------------------------------------------------------- capture-affinity stripper
// SetWindowDisplayAffinity only accepts HWNDs owned by the calling process,
// so clearing another process's window affinity cross-process is rejected.
// This runs the call from INSIDE the target process via a remote thread:
// alloc executable mem (VirtualAllocEx + WriteProcessMemory), write a minimal
// x64 stub (RCX=HWND, EDX=WDA_NONE(0), RAX=resolved SetWindowDisplayAffinity,
// call rax; ret), resolving the address ASLR-correctly via RVA (our user32
// base vs target's user32 base from EnumProcessModules), then
// CreateRemoteThread. BOOL result comes back as the thread exit code.
// Re-run periodically: targets recreate windows / re-apply affinity.
namespace affinity {

static uint64_t RvaOfSetWindowDisplayAffinity() {
  HMODULE localUser32 = GetModuleHandleW(L"user32.dll");
  if (!localUser32) return 0;
  FARPROC fn = GetProcAddress(localUser32, "SetWindowDisplayAffinity");
  if (!fn) return 0;
  return (uint64_t)(uintptr_t)fn - (uint64_t)(uintptr_t)localUser32;
}

static uint64_t RemoteUser32Base(HANDLE hProc) {
  HMODULE mods[256];
  DWORD needed = 0;
  if (!EnumProcessModules(hProc, mods, sizeof(mods), &needed)) return 0;
  DWORD count = needed / sizeof(HMODULE);
  char name[MAX_PATH];
  for (DWORD i = 0; i < count; ++i) {
    if (GetModuleBaseNameA(hProc, mods[i], name, sizeof(name)) &&
        _stricmp(name, "user32.dll") == 0)
      return (uint64_t)(uintptr_t)mods[i];
  }
  return 0;
}

// x64 stub with proper ABI: sub rsp,0x28 (32-byte shadow + 8 align) |
// mov rcx,hwnd | xor edx,edx | mov rax,fn | call rax | add rsp,0x28 | ret.
// The old 24-byte stub called without shadow space / stack alignment and
// crashed the target (0xC0000005) — that killed client init outright.
// 32 bytes total. Exit code (RAX) = BOOL result.
static void BuildStub(BYTE out[32], HWND hwnd, uint64_t fnAddr) {
  BYTE* p = out;
  *p++ = 0x48; *p++ = 0x83; *p++ = 0xEC; *p++ = 0x28; // sub rsp, 0x28
  *p++ = 0x48; *p++ = 0xB9;                           // mov rcx, imm64
  memcpy(p, &hwnd, 8); p += 8;
  *p++ = 0x31; *p++ = 0xD2;                           // xor edx, edx (WDA_NONE=0)
  *p++ = 0x48; *p++ = 0xB8;                           // mov rax, imm64
  memcpy(p, &fnAddr, 8); p += 8;
  *p++ = 0xFF; *p++ = 0xD0;                           // call rax
  *p++ = 0x48; *p++ = 0x83; *p++ = 0xC4; *p++ = 0x28; // add rsp, 0x28
  *p++ = 0xC3;                                        // ret
}

static bool ClearOne(HWND hwnd) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (!pid || pid == GetCurrentProcessId()) {
    // Own window: direct call is fine.
    return SetWindowDisplayAffinity(hwnd, WDA_NONE) == TRUE;
  }
  HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                             PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                             FALSE, pid);
  if (!hProc) { Log("[affinity] OpenProcess(%lu) failed %lu", pid, GetLastError()); return false; }
  bool ok = false;
  uint64_t rva = RvaOfSetWindowDisplayAffinity();
  uint64_t remoteBase = rva ? RemoteUser32Base(hProc) : 0;
  if (!rva || !remoteBase) {
    Log("[affinity] resolve failed rva=0x%llx base=0x%llx", rva, remoteBase);
  } else {
    uint64_t fnAddr = remoteBase + rva;
    BYTE stub[32];
    BuildStub(stub, hwnd, fnAddr);
    LPVOID remote = VirtualAllocEx(hProc, nullptr, sizeof(stub),
                                   MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
      Log("[affinity] VirtualAllocEx failed %lu", GetLastError());
    } else {
      SIZE_T written = 0;
      if (!WriteProcessMemory(hProc, remote, stub, sizeof(stub), &written) ||
          written != sizeof(stub)) {
        Log("[affinity] WriteProcessMemory failed %lu", GetLastError());
      } else {
        FlushInstructionCache(hProc, remote, sizeof(stub));
        HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0,
                                            (LPTHREAD_START_ROUTINE)remote,
                                            nullptr, 0, nullptr);
        if (!hThread) {
          Log("[affinity] CreateRemoteThread failed %lu", GetLastError());
        } else {
          DWORD wait = WaitForSingleObject(hThread, 5000);
          DWORD exitCode = 0;
          if (wait == WAIT_OBJECT_0 && GetExitCodeThread(hThread, &exitCode) && exitCode != 0) {
            ok = true;
            Log("[affinity] cleared %p pid=%lu (exit=%lu)", (void*)hwnd, pid, exitCode);
          } else {
            // exit 0xC0000005 = stub crashed target; exit 0 = rejected (wrong
            // thread/window). Log, don't retry blindly — a crash-loop kills init.
            Log("[affinity] remote call failed hwnd=%p wait=%lu exit=0x%lx err=%lu",
                (void*)hwnd, wait, exitCode, GetLastError());
          }
          CloseHandle(hThread);
        }
      }
      VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
    }
  }
  CloseHandle(hProc);
  return ok;
}

struct SweepCtx { DWORD pid; int cleared; int attempted; ULONGLONG procStart; };

// Sweep only stable, visible, real-size top-level windows. The old version
// hit EVERY window incl. splash/invisible/startup windows — injecting a
// thread during client init crashed it ("failed to start a new session").
// Now: visible only, >=250x250, skip splash/taskbar titles, skip processes
// younger than 15s (let init finish first).
static BOOL CALLBACK SweepProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = (SweepCtx*)lParam;
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid != ctx->pid) return TRUE;
  if (GetWindow(hwnd, GW_OWNER)) return TRUE;
  if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) return TRUE;
  if (!IsWindowVisible(hwnd)) return TRUE;
  RECT rc; GetWindowRect(hwnd, &rc);
  LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
  if (w < 250 || h < 250) return TRUE;
  wchar_t title[256] = {};
  GetWindowTextW(hwnd, title, 256);
  if (_wcsicmp(title, L"SplashScreen") == 0 || _wcsicmp(title, L"Taskbar") == 0)
    return TRUE;
  ctx->attempted++;
  if (ClearOne(hwnd)) ctx->cleared++;
  return TRUE;
}

static DWORD PidOf(const wchar_t* exeName) {
  DWORD pids[1024], needed = 0;
  if (!EnumProcesses(pids, sizeof(pids), &needed)) return 0;
  DWORD n = needed / sizeof(DWORD);
  for (DWORD i = 0; i < n; ++i) {
    if (!pids[i]) continue;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[i]);
    if (!h) continue;
    wchar_t path[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    bool match = false;
    if (QueryFullProcessImageNameW(h, 0, path, &len)) {
      const wchar_t* nm = wcsrchr(path, L'\\');
      nm = nm ? nm + 1 : path;
      match = _wcsicmp(nm, exeName) == 0;
    }
    CloseHandle(h);
    if (match) return pids[i];
  }
  return 0;
}

// Inject AffHook.dll into the named exe via QueueUserAPC (SEBExploit-style).
// Why APC and not CreateRemoteThread / SetWindowsHookEx:
//   - CreateRemoteThread shellcode = hijacked native thread in a CLR process
//     -> 0xC0000005 -> session dies. Proven twice in our own logs.
//   - WH_GETMESSAGE hook = native code on the UI thread, still foreign to
//     the CLR's expectations -> same crash.
//   - QueueUserAPC(LoadLibraryW, tid, dllPath) queues the load to run when
//     the target thread enters an alertable wait — a normal, CLR-safe point.
//     The DLL then hosts the CLR itself (v4.0.30319) and runs the managed
//     AffManaged.dll helper, which P/Invokes SetWindowDisplayAffinity on its
//     OWN windows. Ordinary managed call, ordinary thread: survives.
//     Runtime-only: no disk patch, BEK/config keys unchanged.
// Injects once per pid (tracked at namespace scope so Watchdog can re-arm).
static DWORD g_injectedPid = 0;
static int SweepProcess(const wchar_t* exeName) {
  DWORD pid = PidOf(exeName);
  if (!pid) { g_injectedPid = 0; return -1; }
  if (pid == g_injectedPid) return 1;

  // Inject as soon as the main window exists (fast path) with a 3s process-age
  // floor (init protection). The old 8s age gate delayed first screenshots
  // ~5s; the native-sweep path has proven crash-free, so 3s is safe.
  bool mainWindowUp = false;
  struct WCtx { DWORD pid; bool found; };
  WCtx wctx = { pid, false };
  EnumWindows([](HWND hwnd, LPARAM l) -> BOOL {
    auto* c = (WCtx*)l;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid != c->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER)) return TRUE;
    if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) return TRUE;
    RECT rc; GetWindowRect(hwnd, &rc);
    if (rc.right - rc.left < 250 || rc.bottom - rc.top < 250) return TRUE;
    c->found = true;
    return FALSE;
  }, (LPARAM)&wctx);
  mainWindowUp = wctx.found;

  HANDLE hq = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  ULONGLONG ageSec = 999;
  if (hq) {
    FILETIME c, e, k, u;
    if (GetProcessTimes(hq, &c, &e, &k, &u)) {
      ULARGE_INTEGER ct; ct.LowPart = c.dwLowDateTime; ct.HighPart = c.dwHighDateTime;
      ULARGE_INTEGER now; GetSystemTimeAsFileTime((FILETIME*)&now);
      ageSec = (now.QuadPart - ct.QuadPart) / 10000000ULL;
    }
    CloseHandle(hq);
  }
  if (ageSec < 3 || !mainWindowUp) return -2;

  // Our DLL path (both AffHook.dll + AffManaged.dll live next to the exe).
  wchar_t dllPath[MAX_PATH];
  GetModuleFileNameW(nullptr, dllPath, MAX_PATH);
  wchar_t* slash = wcsrchr(dllPath, L'\\');
  if (slash) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - dllPath), L"AffHook.dll");
  else wcscpy_s(dllPath, L"AffHook.dll");
  if (GetFileAttributesW(dllPath) == INVALID_FILE_ATTRIBUTES) {
    Log("[affinity] AffHook.dll missing next to exe");
    return 0;
  }

  // Queue the APC to EVERY thread of the target, not just the first one:
  // a single tid may never enter an alertable wait, so the DLL never loads.
  // One shared remote path allocation, APC on each thread (same as batch
  // injectors). DllMain runs once per process regardless.
  HANDLE hProc = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, pid);
  if (!hProc) { Log("[affinity] OpenProcess(%lu) failed %lu", pid, GetLastError()); return 0; }
  size_t bytes = (wcslen(dllPath) + 1) * sizeof(wchar_t);
  LPVOID remote = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  int queued = 0;
  if (remote && WriteProcessMemory(hProc, remote, dllPath, bytes, nullptr)) {
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    FARPROC llw = k32 ? GetProcAddress(k32, "LoadLibraryW") : nullptr;
    if (llw) {
      HANDLE snap2 = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snap2 != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te = { sizeof(te) };
        if (Thread32First(snap2, &te)) do {
          if (te.th32OwnerProcessID != pid) continue;
          HANDLE ht = OpenThread(THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
          if (!ht) continue;
          if (QueueUserAPC((PAPCFUNC)llw, ht, (ULONG_PTR)remote)) queued++;
          CloseHandle(ht);
        } while (Thread32Next(snap2, &te));
        CloseHandle(snap2);
      }
    }
    if (!queued)
      Log("[affinity] QueueUserAPC failed on all threads (%lu)", GetLastError());
  }
  // NOTE: do NOT VirtualFreeEx here — target loads async after we return.
  CloseHandle(hProc);
  if (queued) {
    g_injectedPid = pid;
    Log("[affinity] APC queued x%d LoadLibraryW(AffHook.dll) into pid=%lu", queued, pid);
    return 1;
  }
  return 0;
}

// Watchdog: GetWindowDisplayAffinity is READABLE cross-process. If the main
// window shows protection again (target re-applied / new window), re-arm so
// SweepProcess queues a fresh APC round. Called from host::Tick alongside
// SweepProcess.
static void Rearm() { g_injectedPid = 0; }

static void Watchdog(const wchar_t* exeName) {
  DWORD pid = PidOf(exeName);
  if (!pid || pid != g_injectedPid) return;   // nothing injected yet
  struct DCtx { DWORD pid; HWND best; LONG area; };
  DCtx d = { pid, nullptr, 0 };
  EnumWindows([](HWND hwnd, LPARAM l) -> BOOL {
    auto* c = (DCtx*)l;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid != c->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER)) return TRUE;
    if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) return TRUE;
    RECT rc; GetWindowRect(hwnd, &rc);
    LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 250 || h < 250) return TRUE;
    if (w * h > c->area) { c->area = w * h; c->best = hwnd; }
    return TRUE;
  }, (LPARAM)&d);
  if (!d.best) return;
  DWORD aff = WDA_NONE;
  if (GetWindowDisplayAffinity(d.best, &aff) && aff != WDA_NONE) {
    Log("[affinity] re-protected detected (aff=0x%lx) — re-arming APC", aff);
    Rearm();
  }
}

}  // namespace affinity

// ---------------------------------------------------------------- screenshot
// Find SEB's client window for the PrintWindow capture layer (defined here
// rather than reusing host::FindWindow, which is declared later in the file).
struct CapFindCtx { HWND best; LONG bestArea; };
static BOOL CALLBACK CapFindProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = (CapFindCtx*)lParam;
  if (!IsWindowVisible(hwnd)) return TRUE;
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  bool match = false;
  if (h) {
    wchar_t path[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    if (QueryFullProcessImageNameW(h, 0, path, &len)) {
      const wchar_t* n = wcsrchr(path, L'\\');
      n = n ? n + 1 : path;
      match = _wcsicmp(n, L"SafeExamBrowser.Client.exe") == 0;
    }
    CloseHandle(h);
  }
  if (!match) return TRUE;
  RECT rc;
  GetWindowRect(hwnd, &rc);
  LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
  if (area > ctx->bestArea) { ctx->bestArea = area; ctx->best = hwnd; }
  return TRUE;
}
static HWND FindSebForCapture() {
  CapFindCtx ctx = {};
  EnumWindows(CapFindProc, (LPARAM)&ctx);
  return ctx.best;
}

// PrintWindow on a capture-protected or D3D-composited window often yields a
// uniform black/grey buffer. Treat "more than 5% of sampled pixels differ
// from the first" as real content.
static bool DibHasContent(const BYTE* bgra, int w, int h) {
  DWORD first = *(const DWORD*)bgra & 0xFFFFFF;
  int samples = 0, different = 0;
  for (int y = 0; y < h; y += 16) {
    for (int x = 0; x < w; x += 16) {
      DWORD p = *(const DWORD*)(bgra + (size_t)y * w * 4 + (size_t)x * 4) & 0xFFFFFF;
      ++samples;
      if (p != first) ++different;
    }
  }
  return samples > 0 && different * 20 > samples;
}

// Capture what's BEHIND the overlay (SEB / desktop), not our own page DIB.
// Layer 1 is a full-screen GDI grab: the overlay stays fully visible on the
// real screen throughout and is kept out of the capture by its permanent
// WDA_EXCLUDEFROMCAPTURE (DWM excludes it from the capture surface — no
// hiding, no flicker). Layer 2 handles SEB's own capture protection: with
// "Allow screen capture" disabled, SEB marks its window excluded, so layer 1
// only shows the empty desktop behind it — PrintWindow asks the window to
// render into our DC directly, bypassing the DWM capture-surface filter.
static void ScreenshotNow() {
  if (!g_hwnd) return;
  HDC screen = GetDC(nullptr);
  if (!screen) return;
  // Full VIRTUAL screen (all monitors) — the "entire background".
  int x0 = GetSystemMetrics(SM_XVIRTUALSCREEN);
  int y0 = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (w <= 0) w = GetSystemMetrics(SM_CXSCREEN);
  if (h <= 0) h = GetSystemMetrics(SM_CYSCREEN);

  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;    // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  HDC mem = CreateCompatibleDC(screen);
  void* pv = nullptr;
  HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &pv, nullptr, 0);
  if (!dib) {
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    Log("[screenshot] DIB alloc failed");
    return;
  }
  HBITMAP old = (HBITMAP)SelectObject(mem, dib);

  // Layer 1: full-screen grab. The overlay is NOT hidden — its permanent
  // WDA_EXCLUDEFROMCAPTURE keeps it out of the capture surface.
  BitBlt(mem, 0, 0, w, h, screen, x0, y0, SRCCOPY);
  ReleaseDC(nullptr, screen);

  // Layer 2: SEB's window via PrintWindow (its affinity exclusion does not
  // apply to the window rendering itself into a DC).
  if (HWND seb = FindSebForCapture()) {
    RECT srb;
    GetWindowRect(seb, &srb);
    int sw = srb.right - srb.left, sh = srb.bottom - srb.top;
    if (sw > 100 && sh > 100) {
      BITMAPINFO sbmi = {};
      sbmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      sbmi.bmiHeader.biWidth = sw;
      sbmi.bmiHeader.biHeight = -sh;
      sbmi.bmiHeader.biPlanes = 1;
      sbmi.bmiHeader.biBitCount = 32;
      sbmi.bmiHeader.biCompression = BI_RGB;
      HDC sdcScreen = GetDC(nullptr);
      HDC pdc = CreateCompatibleDC(sdcScreen);
      void* spv = nullptr;
      HBITMAP sdib = CreateDIBSection(sdcScreen, &sbmi, DIB_RGB_COLORS, &spv, nullptr, 0);
      ReleaseDC(nullptr, sdcScreen);
      if (sdib) {
        HBITMAP sold = (HBITMAP)SelectObject(pdc, sdib);
        if (PrintWindow(seb, pdc, PW_RENDERFULLCONTENT) && DibHasContent((const BYTE*)spv, sw, sh)) {
          int dx = srb.left - x0, dy = srb.top - y0;
          int cx0 = dx < 0 ? -dx : 0, cy0 = dy < 0 ? -dy : 0;
          int bx = dx > 0 ? dx : 0, by = dy > 0 ? dy : 0;
          int cw = sw - cx0, ch = sh - cy0;
          if (cw > w - bx) cw = w - bx;
          if (ch > h - by) ch = h - by;
          if (cw > 0 && ch > 0)
            BitBlt(mem, bx, by, cw, ch, pdc, cx0, cy0, SRCCOPY);
          Log("[screenshot] SEB window composited via PrintWindow %dx%d at %d,%d",
              sw, sh, dx, dy);
        } else {
          Log("[screenshot] PrintWindow yielded no content (SEB capture-protected)");
        }
        SelectObject(pdc, sold);
        DeleteObject(sdib);
      }
      DeleteDC(pdc);
    }
  }

  std::vector<BYTE> bits((size_t)w * h * 4);
  memcpy(bits.data(), pv, (size_t)w * h * 4);
  SelectObject(mem, old);
  DeleteObject(dib);
  DeleteDC(mem);

  // Screen BitBlt leaves the alpha byte zero; the capture is opaque.
  DWORD* px = (DWORD*)bits.data();
  for (size_t i = 0, n = (size_t)w * h; i < n; ++i) px[i] |= 0xFF000000;
  std::string dir = g_dataDir + "\\screenshots";
  EnsureDir(dir);
  SYSTEMTIME st; GetLocalTime(&st);
  char path[MAX_PATH * 2];
  snprintf(path, sizeof(path),
           "%s\\overlay-%04d%02d%02d-%02d%02d%02d.png", dir.c_str(),
           st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

  bool saved = false;
  {
    EnsureGdiPlus();
    Gdiplus::Bitmap enc(w, h, w * 4, PixelFormat32bppPARGB, bits.data());
    CLSID pngClsid;
    UINT num = 0, sz = 0;
    Gdiplus::GetImageEncodersSize(&num, &sz);
    std::vector<char> buf(sz ? sz : 1);
    Gdiplus::GetImageEncoders(num, sz, (Gdiplus::ImageCodecInfo*)buf.data());
    for (UINT i = 0; i < num; ++i) {
      auto* info = (Gdiplus::ImageCodecInfo*)buf.data() + i;
      if (wcscmp(info->MimeType, L"image/png") == 0) {
        pngClsid = info->Clsid;
        saved = enc.Save(ToWide(path).c_str(), &pngClsid, nullptr) == Gdiplus::Ok;
        break;
      }
    }
  }
  if (!saved) {
    Log("[screenshot] PNG encode FAILED");
    return;
  }

  // Clipboard DIB copy so the shot is immediately Ctrl+V-able into any app.
  bool clipped = false;
  {
    SIZE_T dibSize = sizeof(BITMAPINFOHEADER) + (SIZE_T)w * h * 4;
    if (HGLOBAL g = GlobalAlloc(GHND | GMEM_SHARE, dibSize)) {
      auto* bi = (BITMAPINFOHEADER*)GlobalLock(g);
      bi->biSize = sizeof(BITMAPINFOHEADER);
      bi->biWidth = w;
      bi->biHeight = -h;
      bi->biPlanes = 1;
      bi->biBitCount = 32;
      bi->biCompression = BI_RGB;
      bi->biSizeImage = (DWORD)((SIZE_T)w * h * 4);
      memcpy(bi + 1, bits.data(), (size_t)w * h * 4);
      GlobalUnlock(g);
      if (OpenClipboard(g_hwnd)) {
        EmptyClipboard();
        clipped = SetClipboardData(CF_DIB, g) != nullptr;
        CloseClipboard();
      }
      if (!clipped) GlobalFree(g);
    }
  }

  AddThumb(bits.data(), w, h, path);
  Log("[screenshot] saved -> %s (clipboard: %s)", path, clipped ? "copied" : "no");
}

// Shared drop handler: attach the dragged thumbnail's PNG to the ChatGPT
// composer if released over the page area (below the header, left of the
// sidebar). Coordinates are window px.
static void ThumbDropOrCancel(int wx, int wy, int clientW) {
  int idx = g_thumbDrag;
  g_thumbDrag = -1;
  ghost::Hide();
  InvalidateRect(g_hwnd, nullptr, FALSE);
  ComposeAndPresent();   // erase the ghost from the composite
  bool overPage = wx >= kLeftRail && wx < SidebarLeft(clientW) && wy >= kHeader;
  Log("[thumb] drop at %d,%d idx=%d %s", wx, wy, idx,
      overPage ? "-> inject" : "-> cancel");
  if (idx < 0 || idx >= (int)g_thumbs.size()) return;
  if (overPage)
    InjectImageIntoComposer(g_thumbs[idx].path.c_str());
}

// ---------------------------------------------------------------- toggle
static bool g_hooksUp = false;
static bool g_routing = false;

static void SetVisible(bool visible);   // fwd (router section below)

static void DoToggle() {
  if (!g_hwnd) return;
  if (IsWindowVisible(g_hwnd)) {
    ShowWindow(g_hwnd, SW_HIDE);
    SetVisible(false);
    Log("[toggle] hidden");
  } else {
    ShowWindow(g_hwnd, SW_SHOW);
    SetVisible(true);
    HWND after = GetParent(g_hwnd) ? HWND_TOP : (g_topmost ? HWND_TOPMOST : HWND_TOP);
    SetWindowPos(g_hwnd, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    InvalidateRect(g_hwnd, nullptr, FALSE);
    if (g_isMiniCircle.load()) {
      ComposeMiniCircle();
    } else {
      ComposeAndPresent();
    }
    Log("[toggle] visible (child: %s)", GetParent(g_hwnd) ? "yes" : "no");
  }
}

// ============================================================================
// Input router (low-level hooks on a dedicated thread)
// ============================================================================
namespace router {

constexpr UINT kRouterMsg  = WM_APP + 20;  // mouse event delivery
constexpr UINT kChordToggle = WM_APP + 21; // Alt+`
constexpr UINT kChordShot   = WM_APP + 22; // Ctrl+Alt+S
constexpr UINT kChordQuit   = WM_APP + 23; // Ctrl+Alt+Q
constexpr UINT kChordTypingToggle = WM_APP + 25; // Ctrl+Alt+T
constexpr UINT kChordPaste  = WM_APP + 26; // Ctrl+V over the overlay
constexpr UINT kChordTabNext = WM_APP + 27; // Ctrl+Tab over the overlay
constexpr UINT kRouterKeyMsg = WM_APP + 28; // keyboard event delivery for typing
constexpr UINT kChordShiftToggle = WM_APP + 29; // Ctrl+Alt+K
constexpr UINT kChordSiteBase = WM_APP + 30; // Ctrl+1..5 over the overlay
constexpr UINT kChordRestart  = WM_APP + 37; // Alt+R restart app
constexpr UINT kChordVault    = WM_APP + 38; // Ctrl+Alt+P password vault

struct RouterEvent { unsigned msg; int x, y, data; };
struct RouterKeyEvent { unsigned msg; DWORD vkCode; DWORD scanCode; DWORD flags; };

static HANDLE g_thread = nullptr;
static HANDLE g_startedEvent = nullptr;
static DWORD g_threadId = 0;
static HHOOK g_mouseHook = nullptr;
static HHOOK g_kbHook = nullptr;

static SRWLOCK g_lock = SRWLOCK_INIT;
static RECT g_bounds = {};
static bool g_visible = false;

// The native cursor stays VISIBLE (same as the final Ultralight overlay) —
// all input still routes through the hooks, but the user keeps normal cursor
// feedback.

void UpdateBounds() {
  RECT rc;
  if (g_hwnd && GetWindowRect(g_hwnd, &rc)) {
    AcquireSRWLockExclusive(&g_lock);
    g_bounds = rc;
    ReleaseSRWLockExclusive(&g_lock);
  }
}

static bool IsVisible() {
  AcquireSRWLockShared(&g_lock);
  bool v = g_visible;
  ReleaseSRWLockShared(&g_lock);
  return v;
}

static bool Inside(int x, int y) {
  RECT rc;
  AcquireSRWLockShared(&g_lock);
  rc = g_bounds;
  ReleaseSRWLockShared(&g_lock);
  if (g_isMiniCircle.load()) {
    int cx = (rc.left + rc.right) / 2;
    int cy = (rc.top + rc.bottom) / 2;
    int r = (rc.right - rc.left) / 2;
    int dx = x - cx, dy = y - cy;
    return (dx * dx + dy * dy) <= (r * r);
  }
  return PtInRect(&rc, { x, y }) == TRUE;
}

// Gesture ownership: a gesture belongs to the destination where its
// button-down began until every button is released.
static WPARAM g_owned = 0;
static WPARAM g_external = 0;
static int g_failStreak = 0;

static void ResetOwnership() { g_owned = 0; g_external = 0; }

static bool Post(unsigned msg, int x, int y, int data, bool critical) {
  RouterEvent* ev = (RouterEvent*)HeapAlloc(GetProcessHeap(), 0, sizeof(RouterEvent));
  if (!ev) return !critical;
  ev->msg = msg; ev->x = x; ev->y = y; ev->data = data;
  if (PostMessage(g_hwnd, kRouterMsg, 0, (LPARAM)ev)) {
    g_failStreak = 0;
    return true;
  }
  HeapFree(GetProcessHeap(), 0, ev);
  if (critical && ++g_failStreak >= 8) {
    Log("router: critical post failures — disabling routing (fail closed)");
    g_routing = false;
    ResetOwnership();
  }
  return false;
}

static WPARAM ButtonBit(unsigned msg) {
  switch (msg) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: return 1;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: return 2;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: return 4;
  }
  return 0;
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wParam, LPARAM lParam) {
  if (code < 0) return CallNextHookEx(g_mouseHook, code, wParam, lParam);
  auto* ms = (MSLLHOOKSTRUCT*)lParam;
  if (ms->flags & LLMHF_INJECTED)
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);

  if (!g_routing || !IsVisible()) {
    ResetOwnership();
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);
  }

  unsigned msg = (unsigned)wParam;
  int x = ms->pt.x, y = ms->pt.y;
  bool inside = Inside(x, y);

  // Dual delivery: a copy of every gesture over the overlay goes to the page
  // (posted below), while the ORIGINAL event is passed through untouched so
  // the window beneath (SEB) also receives it. Nothing is consumed — moves
  // were never consumed (that freezes the cursor at the border), and now
  // buttons/wheel fall through too.
  if (WPARAM bit = ButtonBit(msg)) {
    bool down = (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN);
    if (down) {
      if (g_external == 0 && inside) {
        g_owned |= bit;
        Post(msg, x, y, 0, true);      // copy to the page
        if (g_isMiniCircle.load()) return 1;
      } else {
        g_external |= bit;
      }
      return CallNextHookEx(g_mouseHook, code, wParam, lParam);
    }
    if (g_owned & bit) {               // button-up of a gesture we own
      Post(msg, x, y, 0, true);        // copy to the page
      g_owned &= ~bit;
      g_external &= ~bit;
      if (g_isMiniCircle.load()) return 1;
    } else {
      g_external &= ~bit;
    }
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);
  }

  if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
    if (g_owned || inside)
      Post(msg, x, y, (int)(SHORT)HIWORD(ms->mouseData), true);   // copy to the page
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);
  }

  if (msg == WM_MOUSEMOVE) {
    // NEVER consume movement: eating WM_MOUSEMOVE in a low-level hook freezes
    // the physical cursor. Pass the move through and route a COPY.
    if (!g_external && (g_owned || inside))
      Post(msg, x, y, 0, false);
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);
  }

  return CallNextHookEx(g_mouseHook, code, wParam, lParam);
}

static bool Held(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static std::atomic<bool> g_shiftHeld{false};
static std::atomic<bool> g_ctrlHeld{false};
static std::atomic<bool> g_altHeld{false};
static std::atomic<bool> g_capsLock{false};
static std::atomic<bool> g_capsLockKeyHeld{false};

inline bool IsShiftDown() {
  bool phys = ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) ||
              ((GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0) ||
              ((GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0);
  if (!phys) g_shiftHeld.store(false);
  return phys || g_shiftHeld.load() || g_shiftToggle.load();
}

inline bool IsCtrlDown() {
  bool phys = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
              ((GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0) ||
              ((GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0);
  if (!phys) g_ctrlHeld.store(false);
  return phys || g_ctrlHeld.load();
}

inline bool IsAltDown() {
  bool phys = ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) ||
              ((GetAsyncKeyState(VK_LMENU) & 0x8000) != 0) ||
              ((GetAsyncKeyState(VK_RMENU) & 0x8000) != 0);
  if (!phys) g_altHeld.store(false);
  return phys || g_altHeld.load();
}

inline bool IsCapsLockOn() {
  bool sys = (GetKeyState(VK_CAPITAL) & 0x0001) != 0;
  return g_capsLock.load() || sys;
}

inline void SyncCapsLock() {
  g_capsLock.store((GetKeyState(VK_CAPITAL) & 0x0001) != 0);
  g_shiftHeld.store(false);
  g_ctrlHeld.store(false);
  g_altHeld.store(false);
  g_capsLockKeyHeld.store(false);
}

inline void ResetModifiers() {
  g_shiftHeld.store(false);
  g_ctrlHeld.store(false);
  g_altHeld.store(false);
  g_capsLockKeyHeld.store(false);
}

static LRESULT CALLBACK KbProc(int code, WPARAM wParam, LPARAM lParam) {
  if (code < 0) return CallNextHookEx(g_kbHook, code, wParam, lParam);
  auto* ks = (KBDLLHOOKSTRUCT*)lParam;
  if (ks->flags & LLKHF_INJECTED)
    return CallNextHookEx(g_kbHook, code, wParam, lParam);

  bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
  bool isKeyUp   = (wParam == WM_KEYUP   || wParam == WM_SYSKEYUP);

  // Track modifier keys globally so Shift, Ctrl, Alt, CapsLock are always accurate
  if (ks->vkCode == VK_SHIFT || ks->vkCode == VK_LSHIFT || ks->vkCode == VK_RSHIFT) {
    if (isKeyDown) g_shiftHeld.store(true);
    if (isKeyUp)   g_shiftHeld.store(false);
  } else if (ks->vkCode == VK_CONTROL || ks->vkCode == VK_LCONTROL || ks->vkCode == VK_RCONTROL) {
    if (isKeyDown) g_ctrlHeld.store(true);
    if (isKeyUp)   g_ctrlHeld.store(false);
  } else if (ks->vkCode == VK_MENU || ks->vkCode == VK_LMENU || ks->vkCode == VK_RMENU) {
    if (isKeyDown) g_altHeld.store(true);
    if (isKeyUp)   g_altHeld.store(false);
  } else if (ks->vkCode == VK_CAPITAL) {
    if (isKeyDown) {
      if (!g_capsLockKeyHeld.exchange(true)) {
        g_capsLock.store(!g_capsLock.load());
        Log("[typing] Caps Lock toggled -> %s", g_capsLock.load() ? "ON" : "OFF");
      }
    } else if (isKeyUp) {
      g_capsLockKeyHeld.store(false);
    }
  }

  if (isKeyDown) {
    bool ctrl = IsCtrlDown(), alt = IsAltDown();
    UINT msg = 0;
    if (alt && !ctrl && ks->vkCode == VK_OEM_3) msg = kChordToggle;
    else if (alt && ks->vkCode == 'S') msg = kChordShot;
    else if (alt && ks->vkCode == 'Q') msg = kChordQuit;
    else if (alt && ks->vkCode == 'R') msg = kChordRestart;
    else if (ctrl && alt && ks->vkCode == 'T') msg = kChordTypingToggle;
    else if (ctrl && alt && ks->vkCode == 'K') msg = kChordShiftToggle;
    else if (ctrl && alt && ks->vkCode == 'P') msg = kChordVault;
    else if (ctrl && !alt && ks->vkCode == 'V' && g_routing && IsVisible()) {
      POINT pt;
      if (GetCursorPos(&pt) && Inside((int)pt.x, (int)pt.y)) msg = kChordPaste;
    }
    else if (ctrl && !alt && ks->vkCode == VK_TAB && g_routing && IsVisible()) {
      POINT pt;
      if (GetCursorPos(&pt) && Inside((int)pt.x, (int)pt.y)) msg = kChordTabNext;
    }
    else if (ctrl && !alt && !IsShiftDown() && ks->vkCode >= '1' && ks->vkCode <= '7' && g_routing && IsVisible()) {
      POINT pt;
      if (GetCursorPos(&pt) && Inside((int)pt.x, (int)pt.y)) msg = kChordSiteBase + (ks->vkCode - '1');
    }
    if (msg) {
      PostMessage(g_hwnd, msg, 0, 0);
      return 1;
    }
  }

  // When typing is enabled, route keys to CEF if cursor is over the overlay
  if (g_typingEnabled.load() && g_routing && IsVisible() && (isKeyDown || isKeyUp)) {
    POINT pt;
    if (GetCursorPos(&pt) && Inside((int)pt.x, (int)pt.y)) {
      RouterKeyEvent* kev = (RouterKeyEvent*)HeapAlloc(GetProcessHeap(), 0, sizeof(RouterKeyEvent));
      if (kev) {
        kev->msg = (unsigned)wParam;
        kev->vkCode = ks->vkCode;
        kev->scanCode = ks->scanCode;
        kev->flags = ks->flags;
        if (!PostMessage(g_hwnd, kRouterKeyMsg, 0, (LPARAM)kev)) {
          HeapFree(GetProcessHeap(), 0, kev);
        }
      }
      if (ks->vkCode == VK_CAPITAL) {
        // Let Windows update hardware Caps Lock LED as well
        return CallNextHookEx(g_kbHook, code, wParam, lParam);
      }
      return 1; // Consume key event so it never leaks into the background app
    }
  }

  return CallNextHookEx(g_kbHook, code, wParam, lParam);
}

static unsigned __stdcall HookThread(void*) {
  g_threadId = GetCurrentThreadId();
  g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
  g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, GetModuleHandleW(nullptr), 0);
  if (!g_mouseHook || !g_kbHook)
    Log("router: hook installation failed (mouse=%p kb=%p err=%lu)",
        (void*)g_mouseHook, (void*)g_kbHook, GetLastError());
  if (g_startedEvent) SetEvent(g_startedEvent);
  MSG msg;
  while (GetMessage(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessage(&msg);
  }
  return 0;
}

static bool Start() {
  g_startedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!g_startedEvent) return false;
  g_thread = (HANDLE)_beginthreadex(nullptr, 0, HookThread, nullptr, 0, nullptr);
  if (!g_thread) {
    CloseHandle(g_startedEvent);
    g_startedEvent = nullptr;
    return false;
  }
  DWORD wait = WaitForSingleObject(g_startedEvent, 5000);
  CloseHandle(g_startedEvent);
  g_startedEvent = nullptr;
  if (wait != WAIT_OBJECT_0 || !g_mouseHook || !g_kbHook) {
    Log("router: start failed (wait=%lu hooks mouse=%p kb=%p)", wait,
        (void*)g_mouseHook, (void*)g_kbHook);
    return false;
  }
  UpdateBounds();
  return true;
}

static void Stop() {
  g_routing = false;
  AcquireSRWLockExclusive(&g_lock);
  g_visible = false;      // stop the z-watchdog re-showing us during teardown
  ReleaseSRWLockExclusive(&g_lock);
  ResetOwnership();
  cursor::Hide();
  if (g_thread) {
    if (g_threadId) PostThreadMessageW(g_threadId, WM_QUIT, 0, 0);
    WaitForSingleObject(g_thread, 3000);
    CloseHandle(g_thread);
    g_thread = nullptr; g_threadId = 0;
  }
  if (g_mouseHook) { UnhookWindowsHookEx(g_mouseHook); g_mouseHook = nullptr; }
  if (g_kbHook) { UnhookWindowsHookEx(g_kbHook); g_kbHook = nullptr; }
}

}  // namespace router

// Window-drag state (defined here, before SetVisible needs to abort a drag).
static bool  g_dragging = false;
static POINT g_dragStart = {};
static RECT  g_dragWndStart = {};
static void DragBegin(int sx, int sy);
static void DragMove(int sx, int sy);
static void DragEnd();

// Called when the overlay becomes visible/hidden: drives routing only.
static void SetVisible(bool visible) {
  AcquireSRWLockExclusive(&router::g_lock);
  router::g_visible = visible;
  ReleaseSRWLockExclusive(&router::g_lock);
  g_routing = visible && g_hooksUp;
  if (visible) {
    router::UpdateBounds();
  } else {
    router::ResetOwnership();
    g_thumbDrag = -1;          // abort any in-flight screenshot drag
    g_dragging = false;
    cursor::Hide();
    ghost::Hide();
  }
  if (g_browser && g_browser->GetHost()) {
    g_browser->GetHost()->WasHidden(!visible);
    if (visible) {
      g_browser->GetHost()->Invalidate(PET_VIEW);
    }
  }
}

// ============================================================================
// Desktop relaunch handoff (per OVERLAY_RELAUNCH_REPARENTING_GUIDE.md)
// ============================================================================
namespace handoff {

static bool g_isChild = false;
static HANDLE g_evReadyChild = nullptr;
static bool g_inProgress = false;
static std::string g_pendingDesktop;
static ULONGLONG g_pendingSince = 0;
static bool g_wasVisible = true;

static std::string DesktopNameOf(HDESK d) {
  if (!d) return "";
  wchar_t buf[256] = {};
  DWORD len = 0;
  if (!GetUserObjectInformationW(d, UOI_NAME, buf, sizeof(buf), &len)) return "";
  return ToUtf8(buf);
}
static std::string ThreadDesktopName() {
  return DesktopNameOf(GetThreadDesktop(GetCurrentThreadId()));
}
static std::string InputDesktopName() {
  HDESK d = OpenInputDesktop(0, FALSE, GENERIC_READ);
  if (!d) return "";
  std::string name = DesktopNameOf(d);
  CloseDesktop(d);
  return name;
}
static std::string StationName() {
  wchar_t buf[256] = {};
  DWORD len = 0;
  if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, buf, sizeof(buf), &len))
    return "WinSta0";
  return ToUtf8(buf);
}
static bool IsSecureDesktopName(const std::string& name) {
  std::string n(name);
  for (auto& c : n) c = (char)std::tolower((unsigned char)c);
  return n.find("winlogon") != std::string::npos ||
         n.find("screen-saver") != std::string::npos ||
         n.find("disconnect") != std::string::npos;
}

static HANDLE OpenEv(const std::string& base, const char* suffix) {
  return OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE,
                    ToWide(base + "-" + suffix).c_str());
}
static HANDLE CreateEv(const std::string& base, const char* suffix) {
  return CreateEventW(nullptr, TRUE, FALSE, ToWide(base + "-" + suffix).c_str());
}

// --- Replacement side -------------------------------------------------------
// The old instance exits right after signaling "released"; the child must not
// CefInitialize until the old process is GONE, because CEF refuses to init a
// second browser using the same root_cache_path while the first is alive.
// |parentPid| lets us wait on the old process handle directly.
bool Join(const char* eventName, DWORD parentPid, bool waitForRelease) {
  g_isChild = true;
  HANDLE opened = OpenEv(eventName, "opened");
  HANDLE released = OpenEv(eventName, "released");
  HANDLE failed = OpenEv(eventName, "failed");
  g_evReadyChild = OpenEv(eventName, "ready");
  if (!opened || !released || !failed || !g_evReadyChild) {
    Log("handoff: could not open event group (%lu) — starting standalone",
        GetLastError());
    if (opened) CloseHandle(opened);
    if (released) CloseHandle(released);
    if (failed) CloseHandle(failed);
    if (g_evReadyChild) CloseHandle(g_evReadyChild);
    g_evReadyChild = nullptr;
    g_isChild = false;
    return true;
  }
  SetEvent(opened);
  Log("handoff: replacement acknowledged (opened) on desktop %s",
      ThreadDesktopName().c_str());
  if (!waitForRelease) {
    CloseHandle(opened); CloseHandle(released); CloseHandle(failed);
    return true;
  }
  HANDLE parent = nullptr;
  if (parentPid)
    parent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
  if (parent) {
    HANDLE waits[3] = { released, failed, parent };
    DWORD r = WaitForMultipleObjects(3, waits, FALSE, 30000);
    if (r == WAIT_OBJECT_0 + 1)
      Log("handoff: old instance reported failure — proceeding anyway");
    else if (r == WAIT_OBJECT_0 + 2)
      Log("handoff: old instance process exited — cache lock free");
    else if (r == WAIT_OBJECT_0)
      Log("handoff: released by the previous desktop instance");
    else
      Log("handoff: release wait timed out (r=%lu) — proceeding anyway", r);
  } else {
    HANDLE waits[2] = { released, failed };
    DWORD r = WaitForMultipleObjects(2, waits, FALSE, 25000);
    if (r != WAIT_OBJECT_0)
      Log("handoff: release wait failed (r=%lu) — proceeding anyway", r);
    else
      Log("handoff: released by the previous desktop instance");
  }
  if (parent) CloseHandle(parent);
  CloseHandle(opened); CloseHandle(released); CloseHandle(failed);
  return true;
}

void SignalReady() {
  if (g_evReadyChild) {
    SetEvent(g_evReadyChild);
    CloseHandle(g_evReadyChild);
    g_evReadyChild = nullptr;
    Log("handoff: replacement ready");
  }
}

// --- Old process side -------------------------------------------------------
static void BeginHandoff(const std::string& targetDesktop) {
  g_inProgress = true;
  char baseBuf[128];
  snprintf(baseBuf, sizeof(baseBuf), "Local\\CefOv-%lu-%lu",
           (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
  std::string base = baseBuf;

  HANDLE opened = CreateEv(base, "opened");
  HANDLE released = CreateEv(base, "released");
  HANDLE failed = CreateEv(base, "failed");
  HANDLE ready = CreateEv(base, "ready");
  if (!opened || !released || !failed || !ready) {
    if (opened) CloseHandle(opened);
    if (released) CloseHandle(released);
    if (failed) CloseHandle(failed);
    if (ready) CloseHandle(ready);
    g_inProgress = false;
    return;
  }

  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  RECT rc;
  GetWindowRect(g_hwnd, &rc);
  g_wasVisible = IsWindowVisible(g_hwnd) == TRUE;

  std::string cmd = "\"" + ToUtf8(exe) + "\"";
  cmd += " --x " + std::to_string(rc.left);
  cmd += " --y " + std::to_string(rc.top);
  cmd += " --w " + std::to_string(rc.right - rc.left);
  cmd += " --h " + std::to_string(rc.bottom - rc.top);
  if (!g_wasVisible) cmd += " --hidden";
  cmd += " --handoff-event \"" + base + "\" --handoff-wait";
  cmd += " --handoff-parent " + std::to_string(GetCurrentProcessId());

  std::wstring wcmd = ToWide(cmd);
  std::wstring desktop = ToWide(StationName() + "\\" + targetDesktop);
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.lpDesktop = const_cast<LPWSTR>(desktop.c_str());
  PROCESS_INFORMATION pi = {};
  BOOL ok = CreateProcessW(exe, &wcmd[0], nullptr, nullptr, FALSE,
                           CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &si, &pi);
  if (!ok) {
    Log("handoff: CreateProcess failed (%lu)", GetLastError());
    SetEvent(failed);
    CloseHandle(opened); CloseHandle(released); CloseHandle(failed); CloseHandle(ready);
    g_inProgress = false;
    return;
  }
  CloseHandle(pi.hThread);
  Log("handoff: replacement started pid=%lu desktop=%S", pi.dwProcessId, desktop.c_str());

  ShowWindow(g_hwnd, SW_HIDE);
  AcquireSRWLockExclusive(&router::g_lock);
  router::g_visible = false;
  ReleaseSRWLockExclusive(&router::g_lock);
  g_routing = false;
  router::ResetOwnership();
  ghost::Hide();

  DWORD r = WaitForSingleObject(opened, 15000);
  if (r != WAIT_OBJECT_0) {
    Log("handoff: replacement never acknowledged (r=%lu) — aborting", r);
    SetEvent(failed);
    CloseHandle(pi.hProcess);
    CloseHandle(opened); CloseHandle(released); CloseHandle(failed); CloseHandle(ready);
    ShowWindow(g_hwnd, SW_SHOW);
    SetVisible(true);
    g_inProgress = false;
    return;
  }

  // Nothing engine-side to free, and the child cannot CefInitialize while we
  // are alive (root_cache_path single-instance lock). Release it and exit
  // immediately — the child waits on our process handle.
  SetEvent(released);
  Log("handoff: complete — old instance exiting");
  CloseHandle(pi.hProcess);
  CloseHandle(opened); CloseHandle(released); CloseHandle(failed); CloseHandle(ready);
  g_allowExit.store(true);
  PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

// 50 ms input-desktop watch with settle debounce and secure-desktop skip.
static void Watch() {
  if (g_isChild || g_inProgress || !g_hooksUp) return;

  std::string input = InputDesktopName();
  if (input.empty()) return;
  std::string current = ThreadDesktopName();
  if (current.empty()) return;

  if (input == current) { g_pendingDesktop.clear(); return; }
  if (input != g_pendingDesktop) {
    g_pendingDesktop = input;
    g_pendingSince = GetTickCount64();
    Log("desktop transition detected: input=%s current=%s",
        input.c_str(), current.c_str());
    return;
  }
  if (GetTickCount64() - g_pendingSince < 750) return;   // settle
  if (IsSecureDesktopName(input)) {
    Log("desktop %s is secure — pausing handoff", input.c_str());
    g_pendingDesktop.clear();
    return;
  }
  // No relaunch after the target closes: when its desktop tears down the
  // input desktop flips back, which used to spawn a broken child on Default
  // (no target = broken state + cache-lock fights). If the target process is
  // gone, drop the pending handoff and stay put.
  if (affinity::PidOf(L"SafeExamBrowser.Client.exe") == 0) {
    Log("handoff: target gone — staying, no relaunch");
    g_pendingDesktop.clear();
    return;
  }
  std::string target = g_pendingDesktop;
  g_pendingDesktop.clear();
  g_inProgress = true;
  std::string* arg = new std::string(target);
  HANDLE t = (HANDLE)_beginthreadex(nullptr, 0, [](void* p) -> unsigned {
    std::string* s = (std::string*)p;
    BeginHandoff(*s);
    delete s;
    return 0;
  }, arg, 0, nullptr);
  if (!t) {
    delete arg;
    g_inProgress = false;
    Log("handoff: worker thread spawn failed (%lu)", GetLastError());
  } else {
    CloseHandle(t);
  }
}

}  // namespace handoff

// ============================================================================
// SEB tracking + z-order (top-level window + watchdog approach)
//
// Reparenting the overlay INTO SEB as a child window was tried and REVERTED:
// a child is clipped to the parent's client area, fights the host's own
// z-order management, its layered/paint path breaks across the reparent, and
// SEB may hide foreign child windows — the overlay goes invisible / behind
// after relaunch. What works: the overlay stays a TOP-LEVEL layered window
// and simply out-ranks SEB in the topmost band. The 50 ms watchdog re-asserts
// HWND_TOPMOST (restoring the style if an external component removed it).
// Never activates, never shows a hidden window. SEB's client window is only
// TRACKED (diagnostics), never parented.
// ============================================================================
namespace host {

static HWND  g_sebWindow = nullptr;   // tracked only, never parented
static DWORD g_lastProbe = 0;
static bool  g_topmost = true;
static HWINEVENTHOOK g_zHook = nullptr;
static volatile LONG g_zDirty = 0;

void SetTopmost(bool enabled) { g_topmost = enabled; }

// SEB runs its own raise-window watchdog and will try to sit above us in the
// topmost band (when it wins, our overlay ends up BEHIND SEB's fullscreen
// window — "sent down", looks invisible). React to SEB's z-order changes
// immediately instead of only polling.
static void CALLBACK ZOrderProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                LONG idObject, LONG, DWORD, DWORD) {
  if (idObject != OBJID_WINDOW) return;
  // React to SEB reordering itself AND to our own window being hidden /
  // reordered from outside — SEB's "monitor processes" feature hides windows
  // of non-permitted processes outright, which reads as "sent down / just
  // invisible" even though the window is still topmost in z-order.
  if (g_hwnd && hwnd == g_hwnd &&
      (event == EVENT_OBJECT_HIDE || event == EVENT_OBJECT_REORDER ||
       event == EVENT_OBJECT_LOCATIONCHANGE))
    InterlockedExchange(&g_zDirty, 1);
  if (g_sebWindow && hwnd == g_sebWindow)
    InterlockedExchange(&g_zDirty, 1);
}

static void EnsureZHook() {
  if (g_zHook) return;
  g_zHook = SetWinEventHook(EVENT_OBJECT_HIDE, EVENT_OBJECT_REORDER, nullptr,
                            ZOrderProc, 0, 0,
                            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
}

static void EnsureTopmost();   // defined below

// Called from the message loop: re-raise the instant SEB reorders itself.
static void ConsumeZDirty() {
  if (InterlockedExchange(&g_zDirty, 0)) {
    EnsureTopmost();
    ghost::Raise();
  }
}

static bool IsTargetProcess(HWND hwnd) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;
  wchar_t path[MAX_PATH] = {};
  DWORD len = MAX_PATH;
  BOOL ok = QueryFullProcessImageNameW(h, 0, path, &len);
  CloseHandle(h);
  if (!ok) return false;
  const wchar_t* name = wcsrchr(path, L'\\');
  name = name ? name + 1 : path;
  return _wcsicmp(name, L"SafeExamBrowser.Client.exe") == 0;
}

struct FindCtx { HWND best; LONG bestArea; };
static BOOL CALLBACK FindProc(HWND hwnd, LPARAM lParam) {
  auto* ctx = (FindCtx*)lParam;
  if (!IsWindowVisible(hwnd)) return TRUE;
  if (GetWindow(hwnd, GW_OWNER)) return TRUE;
  if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) return TRUE;
  RECT rc; GetWindowRect(hwnd, &rc);
  LONG w = rc.right - rc.left, h = rc.bottom - rc.top;
  if (w < 250 || h < 250) return TRUE;
  wchar_t title[256] = {};
  GetWindowTextW(hwnd, title, 256);
  if (_wcsicmp(title, L"SplashScreen") == 0 || _wcsicmp(title, L"Taskbar") == 0)
    return TRUE;
  if (!IsTargetProcess(hwnd)) return TRUE;
  LONG area = w * h;
  if (area > ctx->bestArea) { ctx->bestArea = area; ctx->best = hwnd; }
  return TRUE;
}

static HWND FindWindow() {
  FindCtx ctx = {};
  EnumWindows(FindProc, (LPARAM)&ctx);
  return ctx.best;
}

// Track SEB's presence for diagnostics. The overlay never reparents.
static void Probe() {
  HWND seb = FindWindow();
  if (seb != g_sebWindow) {
    g_sebWindow = seb;
    InterlockedExchange(&g_zDirty, 1);   // re-raise right away against the newcomer
    if (seb) {
      wchar_t title[256] = {};
      GetWindowTextW(seb, title, 256);
      Log("seb: client window present %p \"%S\" — overlay stays top-level",
          (void*)seb, title);
    } else {
      Log("seb: client window gone — overlay stays top-level");
    }
  }
}

static void Tick() {
  DWORD now = GetTickCount();
  EnsureZHook();
  if (now - g_lastProbe < 1000) return;
  g_lastProbe = now;
  Probe();
  // Affinity maintenance: queue the APC (once per pid) + watchdog re-arms
  // if the target re-applies protection (readable cross-process).
  static DWORD s_lastSweep = 0;
  if (now - s_lastSweep >= 2000) {
    s_lastSweep = now;
    affinity::SweepProcess(L"SafeExamBrowser.Client.exe");
    affinity::Watchdog(L"SafeExamBrowser.Client.exe");
  }
}

// 50 ms z-order watchdog. Never activates, never shows a hidden window.
// Keeps the overlay above SEB and anything else in the topmost band.
static void EnsureTopmost() {
  if (!g_topmost) return;
  // SEB actively HIDES windows of non-permitted processes (its process
  // monitor). A hidden-but-should-be-visible window is exactly the "overlay
  // went behind / just invisible" symptom — show it back, throttled + logged
  // so a hide war with SEB stays diagnosable instead of flickering.
  static DWORD s_lastUnhide = 0;
  if (g_hwnd && router::IsVisible() && !IsWindowVisible(g_hwnd)) {
    DWORD now = GetTickCount();
    if (now - s_lastUnhide >= 500) {
      s_lastUnhide = now;
      ShowWindow(g_hwnd, SW_SHOW);
      Log("z: window hidden externally (SEB process monitor?) — re-shown");
    }
  }
  if (!IsWindowVisible(g_hwnd)) return;
  if (GetParent(g_hwnd)) {
    // Manually parented (--parent): raise among siblings only.
    SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    return;
  }
  LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
  if (!(ex & WS_EX_TOPMOST))
    SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex | WS_EX_TOPMOST);
  SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER |
               ((ex & WS_EX_TOPMOST) ? 0 : SWP_FRAMECHANGED));
}

static void Shutdown() {
  if (g_zHook) { UnhookWinEvent(g_zHook); g_zHook = nullptr; }
}

}  // namespace host

// ---------------------------------------------------------------- window resize & drag
enum ResizeEdge {
  RESIZE_NONE = 0,
  RESIZE_LEFT = 1,
  RESIZE_RIGHT = 2,
  RESIZE_TOP = 3,
  RESIZE_BOTTOM = 4,
  RESIZE_TOPLEFT = 5,
  RESIZE_TOPRIGHT = 6,
  RESIZE_BOTTOMLEFT = 7,
  RESIZE_BOTTOMRIGHT = 8
};

static bool g_resizing = false;
static ResizeEdge g_resizeEdge = RESIZE_NONE;
static POINT g_resizeStart = {};
static RECT g_resizeWndStart = {};
static ResizeEdge g_lastResizeHover = RESIZE_NONE;

static ResizeEdge HitTestResize(int wx, int wy, int winW, int winH) {
  const int kBorder = 7;
  const int kCorner = 16;
  const int kGrip = 24;

  if (wx < 0 || wx > winW || wy < 0 || wy > winH) return RESIZE_NONE;

  // Never hijack clicks on header buttons/tabs
  if (wy < kHeader && HitTestHeader(wx, wy, winW) != CTRL_NONE) {
    return RESIZE_NONE;
  }

  // Never hijack clicks on sidebar thumbnails
  if (wx >= SidebarLeft(winW) && wy >= kHeader && ThumbAt(wx, wy, winW) >= 0) {
    return RESIZE_NONE;
  }

  // Bottom-Right corner (including designated resize grip in sidebar)
  if ((wx >= winW - kGrip && wy >= winH - kGrip) ||
      (wx >= winW - kCorner && wy >= winH - kBorder) ||
      (wx >= winW - kBorder && wy >= winH - kCorner)) {
    return RESIZE_BOTTOMRIGHT;
  }

  // Bottom-Left corner
  if ((wx <= kCorner && wy >= winH - kBorder) ||
      (wx <= kBorder && wy >= winH - kCorner)) {
    return RESIZE_BOTTOMLEFT;
  }

  // Top-Right corner (outside header controls)
  if (wy <= kBorder && wx >= winW - kCorner) {
    return RESIZE_TOPRIGHT;
  }

  // Top-Left corner (outside header controls)
  if (wy <= kBorder && wx <= kCorner) {
    return RESIZE_TOPLEFT;
  }

  // Top edge (very top strip outside header buttons)
  if (wy <= 4) {
    return RESIZE_TOP;
  }

  // Bottom edge
  if (wy >= winH - kBorder) {
    return RESIZE_BOTTOM;
  }

  // Right edge
  if (wx >= winW - kBorder) {
    return RESIZE_RIGHT;
  }

  // Left edge
  if (wx <= kBorder) {
    return RESIZE_LEFT;
  }

  return RESIZE_NONE;
}

static void UpdateResizeCursor(ResizeEdge edge) {
  HCURSOR hCur = nullptr;
  switch (edge) {
    case RESIZE_LEFT:
    case RESIZE_RIGHT:
      hCur = LoadCursor(nullptr, IDC_SIZEWE);
      break;
    case RESIZE_TOP:
    case RESIZE_BOTTOM:
      hCur = LoadCursor(nullptr, IDC_SIZENS);
      break;
    case RESIZE_TOPLEFT:
    case RESIZE_BOTTOMRIGHT:
      hCur = LoadCursor(nullptr, IDC_SIZENWSE);
      break;
    case RESIZE_TOPRIGHT:
    case RESIZE_BOTTOMLEFT:
      hCur = LoadCursor(nullptr, IDC_SIZENESW);
      break;
    default:
      break;
  }
  if (hCur) {
    SetCursor(hCur);
    g_lastResizeHover = edge;
  } else if (g_lastResizeHover != RESIZE_NONE) {
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
    g_lastResizeHover = RESIZE_NONE;
  }
}

static void ResizeBegin(int sx, int sy, ResizeEdge edge) {
  g_resizing = true;
  g_resizeEdge = edge;
  g_resizeStart = { sx, sy };
  GetWindowRect(g_hwnd, &g_resizeWndStart);
}

static void ResizeMove(int sx, int sy) {
  if (!g_resizing || g_resizeEdge == RESIZE_NONE) return;

  int dx = sx - g_resizeStart.x;
  int dy = sy - g_resizeStart.y;

  RECT r = g_resizeWndStart;
  int initW = r.right - r.left;
  int initH = r.bottom - r.top;

  const int kMinW = 550;
  const int kMinH = 300;

  switch (g_resizeEdge) {
    case RESIZE_RIGHT: {
      int nw = initW + dx;
      if (nw < kMinW) nw = kMinW;
      r.right = r.left + nw;
      break;
    }
    case RESIZE_BOTTOM: {
      int nh = initH + dy;
      if (nh < kMinH) nh = kMinH;
      r.bottom = r.top + nh;
      break;
    }
    case RESIZE_BOTTOMRIGHT: {
      int nw = initW + dx;
      int nh = initH + dy;
      if (nw < kMinW) nw = kMinW;
      if (nh < kMinH) nh = kMinH;
      r.right = r.left + nw;
      r.bottom = r.top + nh;
      break;
    }
    case RESIZE_LEFT: {
      int nw = initW - dx;
      if (nw < kMinW) nw = kMinW;
      r.left = r.right - nw;
      break;
    }
    case RESIZE_TOP: {
      int nh = initH - dy;
      if (nh < kMinH) nh = kMinH;
      r.top = r.bottom - nh;
      break;
    }
    case RESIZE_BOTTOMLEFT: {
      int nw = initW - dx;
      int nh = initH + dy;
      if (nw < kMinW) nw = kMinW;
      if (nh < kMinH) nh = kMinH;
      r.left = r.right - nw;
      r.bottom = r.top + nh;
      break;
    }
    case RESIZE_TOPLEFT: {
      int nw = initW - dx;
      int nh = initH - dy;
      if (nw < kMinW) nw = kMinW;
      if (nh < kMinH) nh = kMinH;
      r.left = r.right - nw;
      r.top = r.bottom - nh;
      break;
    }
    case RESIZE_TOPRIGHT: {
      int nw = initW + dx;
      int nh = initH - dy;
      if (nw < kMinW) nw = kMinW;
      if (nh < kMinH) nh = kMinH;
      r.right = r.left + nw;
      r.top = r.bottom - nh;
      break;
    }
    default:
      break;
  }

  int nw = r.right - r.left;
  int nh = r.bottom - r.top;
  int nx = r.left;
  int ny = r.top;

  g_w = nw;
  g_h = nh;
  g_x = nx;
  g_y = ny;

  if (GetParent(g_hwnd)) {
    POINT p = { nx, ny };
    ScreenToClient(GetParent(g_hwnd), &p);
    SetWindowPos(g_hwnd, nullptr, p.x, p.y, nw, nh,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
  } else {
    SetWindowPos(g_hwnd, nullptr, nx, ny, nw, nh,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
  }

  router::UpdateBounds();
}

static void SaveCurrentGeometry() {
  if (!g_hwnd || IsIconic(g_hwnd)) return;
  RECT rc;
  if (GetWindowRect(g_hwnd, &rc)) {
    if (g_dataDir.empty()) return;
    std::string path = g_dataDir + "\\geometry.ini";
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w >= 400 && h >= 300) {
      WritePrivateProfileStringA("Geometry", "x", std::to_string(rc.left).c_str(), path.c_str());
      WritePrivateProfileStringA("Geometry", "y", std::to_string(rc.top).c_str(), path.c_str());
      WritePrivateProfileStringA("Geometry", "w", std::to_string(w).c_str(), path.c_str());
      WritePrivateProfileStringA("Geometry", "h", std::to_string(h).c_str(), path.c_str());
    }
  }
}

static void LoadSavedGeometry(int& x, int& y, int& w, int& h) {
  if (g_dataDir.empty()) return;
  std::string path = g_dataDir + "\\geometry.ini";
  int sx = GetPrivateProfileIntA("Geometry", "x", -9999, path.c_str());
  int sy = GetPrivateProfileIntA("Geometry", "y", -9999, path.c_str());
  int sw = GetPrivateProfileIntA("Geometry", "w", 0, path.c_str());
  int sh = GetPrivateProfileIntA("Geometry", "h", 0, path.c_str());
  if (sw >= 400 && sh >= 300 && sx != -9999 && sy != -9999) {
    x = sx; y = sy; w = sw; h = sh;
  }
}

static void ResizeEnd() {
  g_resizing = false;
  g_resizeEdge = RESIZE_NONE;
  router::UpdateBounds();
  SaveCurrentGeometry();
}

// Middle-mouse window drag + header left-drag move the window; sidebar owns
// wheel/LMB(thumb drag); everything else is forwarded to CEF as OSR mouse
// events in PAGE coordinates. Coordinates arrive in SCREEN px from the router.
static void DragBegin(int sx, int sy) {
  g_dragging = true;
  g_dragStart = { sx, sy };
  GetWindowRect(g_hwnd, &g_dragWndStart);
}
static void DragMove(int sx, int sy) {
  if (!g_dragging) return;
  int nx = g_dragWndStart.left + (sx - g_dragStart.x);
  int ny = g_dragWndStart.top + (sy - g_dragStart.y);
  g_x = nx;
  g_y = ny;
  if (GetParent(g_hwnd)) {   // hosted: position is in parent client coords
    POINT p = { nx, ny };
    ScreenToClient(GetParent(g_hwnd), &p);
    SetWindowPos(g_hwnd, nullptr, p.x, p.y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
  } else {
    SetWindowPos(g_hwnd, nullptr, nx, ny, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
  }
  router::UpdateBounds();
}
static void DragEnd() {
  g_dragging = false;
  SaveCurrentGeometry();
}

// Current button state for EVENTFLAG_* modifiers on synthesized events.
static WPARAM g_mkFlags = 0;

static uint32_t CefModifiers() {
  uint32_t m = 0;
  if (g_mkFlags & MK_LBUTTON) m |= EVENTFLAG_LEFT_MOUSE_BUTTON;
  if (g_mkFlags & MK_RBUTTON) m |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
  if (g_mkFlags & MK_MBUTTON) m |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
  if ((g_mkFlags & MK_SHIFT) || router::IsShiftDown())   m |= EVENTFLAG_SHIFT_DOWN;
  if (g_mkFlags & MK_CONTROL) m |= EVENTFLAG_CONTROL_DOWN;
  return m;
}

// Diagnostic: what element is under a routed page click? Distinguishes
// "click not delivered" from "delivered but the page does not react".
static DWORD g_lastEval = 0;
static void DiagnoseClick(int cx, int cy) {
  DWORD now = GetTickCount();
  if (now - g_lastEval < 1500) return;
  g_lastEval = now;
  char js[512];
  snprintf(js, sizeof(js),
    "(function(){var e=document.elementFromPoint(%d,%d);if(!e)return 'NONE';"
    "var r=e.getBoundingClientRect();"
    "return e.tagName+' cls='+((e.getAttribute('class')||'').slice(0,40))"
    "+' rect='+Math.round(r.left)+','+Math.round(r.top)+' '+Math.round(r.width)+'x'+Math.round(r.height);})()",
    cx, cy);
  ExecJs(js, "hit");
}

static void DeliverKeyToPage(unsigned msg, DWORD vkCode, DWORD scanCode, DWORD flags) {
  if (!g_browser || !g_browser->GetHost()) return;
  CefRefPtr<CefBrowserHost> bhost = g_browser->GetHost();

  bool shiftDown = router::IsShiftDown();
  bool ctrlDown  = router::IsCtrlDown();
  bool altDown   = router::IsAltDown();
  bool capsOn    = router::IsCapsLockOn();

  uint32_t mods = 0;
  if (shiftDown) mods |= EVENTFLAG_SHIFT_DOWN;
  if (ctrlDown)  mods |= EVENTFLAG_CONTROL_DOWN;
  if (altDown)   mods |= EVENTFLAG_ALT_DOWN;
  if (capsOn)    mods |= EVENTFLAG_CAPS_LOCK_ON;
  if (flags & LLKHF_EXTENDED) mods |= EVENTFLAG_IS_KEY_PAD;

  bool isDown = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
  bool isUp   = (msg == WM_KEYUP   || msg == WM_SYSKEYUP);

  if (isDown) {
    bhost->SetFocus(true);

    CefKeyEvent downEvent;
    memset(&downEvent, 0, sizeof(downEvent));
    downEvent.size = sizeof(downEvent);
    downEvent.type = KEYEVENT_RAWKEYDOWN;
    downEvent.windows_key_code = (int)vkCode;
    downEvent.native_key_code = (int)scanCode;
    downEvent.is_system_key = (msg == WM_SYSKEYDOWN);
    downEvent.modifiers = mods;
    bhost->SendKeyEvent(downEvent);

    bool ctrlOnly = (mods & EVENTFLAG_CONTROL_DOWN) && !(mods & EVENTFLAG_ALT_DOWN);
    if (!ctrlOnly) {
      BYTE kbdState[256] = {};
      GetKeyboardState(kbdState);

      if (shiftDown) {
        kbdState[VK_SHIFT] = 0x80;
        kbdState[VK_LSHIFT] = 0x80;
        kbdState[VK_RSHIFT] = 0x80;
      } else {
        kbdState[VK_SHIFT] = 0;
        kbdState[VK_LSHIFT] = 0;
        kbdState[VK_RSHIFT] = 0;
      }

      if (ctrlDown) {
        kbdState[VK_CONTROL] = 0x80;
        kbdState[VK_LCONTROL] = 0x80;
        kbdState[VK_RCONTROL] = 0x80;
      } else {
        kbdState[VK_CONTROL] = 0;
        kbdState[VK_LCONTROL] = 0;
        kbdState[VK_RCONTROL] = 0;
      }

      if (altDown) {
        kbdState[VK_MENU] = 0x80;
        kbdState[VK_LMENU] = 0x80;
        kbdState[VK_RMENU] = 0x80;
      } else {
        kbdState[VK_MENU] = 0;
        kbdState[VK_LMENU] = 0;
        kbdState[VK_RMENU] = 0;
      }

      if (capsOn) {
        kbdState[VK_CAPITAL] = 0x01;
      } else {
        kbdState[VK_CAPITAL] = 0;
      }

      UINT sc = (UINT)scanCode;
      if (!sc) sc = MapVirtualKeyW((UINT)vkCode, MAPVK_VK_TO_VSC);

      wchar_t chars[16] = {};
      int count = ToUnicode((UINT)vkCode, sc, kbdState, chars, 16, 0);
      if (count > 0) {
        for (int i = 0; i < count; ++i) {
          CefKeyEvent charEvent;
          memset(&charEvent, 0, sizeof(charEvent));
          charEvent.size = sizeof(charEvent);
          charEvent.type = KEYEVENT_CHAR;
          charEvent.windows_key_code = chars[i];
          charEvent.native_key_code = (int)sc;
          charEvent.character = chars[i];
          charEvent.unmodified_character = chars[i];
          charEvent.modifiers = mods;
          bhost->SendKeyEvent(charEvent);
        }
      } else if (vkCode == VK_RETURN || vkCode == VK_BACK || vkCode == VK_TAB) {
        wchar_t c = (vkCode == VK_RETURN) ? L'\r' : ((vkCode == VK_BACK) ? L'\b' : L'\t');
        CefKeyEvent charEvent;
        memset(&charEvent, 0, sizeof(charEvent));
        charEvent.size = sizeof(charEvent);
        charEvent.type = KEYEVENT_CHAR;
        charEvent.windows_key_code = c;
        charEvent.native_key_code = (int)sc;
        charEvent.character = c;
        charEvent.unmodified_character = c;
        charEvent.modifiers = mods;
        bhost->SendKeyEvent(charEvent);
      }
    }
  } else if (isUp) {
    CefKeyEvent upEvent;
    memset(&upEvent, 0, sizeof(upEvent));
    upEvent.size = sizeof(upEvent);
    upEvent.type = KEYEVENT_KEYUP;
    upEvent.windows_key_code = (int)vkCode;
    upEvent.native_key_code = (int)scanCode;
    upEvent.is_system_key = (msg == WM_SYSKEYUP);
    upEvent.modifiers = mods;
    bhost->SendKeyEvent(upEvent);
  }
}

// ---------------------------------------------------------------- mini circle
static const int kMiniSize = 58;
static RECT g_restoreRect = {};
static bool g_miniDragging = false;
static bool g_miniMoved = false;
static bool g_miniHover = false;
static POINT g_miniDragStart = {};
static POINT g_miniWndStart = {};

static void ComposeMiniCircle() {
  if (!g_hwnd) return;
  EnsureComposite(kMiniSize, kMiniSize);
  if (!g_memDC || !g_memBits) return;

  // Fully transparent background outside the circle
  memset(g_memBits, 0, (size_t)kMiniSize * kMiniSize * 4);

  EnsureGdiPlus();
  {
    Gdiplus::Bitmap bmp(kMiniSize, kMiniSize, kMiniSize * 4,
                        PixelFormat32bppPARGB, (BYTE*)g_memBits);
    Gdiplus::Graphics g(&bmp);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    float size = (float)kMiniSize;
    float pad = 3.0f;
    float diam = size - pad * 2.0f;
    Gdiplus::RectF circleRc(pad, pad, diam, diam);

    // 1. Soft outer drop shadow / glow
    Gdiplus::Color shadowColor(70, 0, 0, 0);
    Gdiplus::SolidBrush shadowBrush(shadowColor);
    g.FillEllipse(&shadowBrush, 1.5f, 1.5f, size - 3.0f, size - 3.0f);

    // 2. Pure black circle fill
    Gdiplus::Color blackTop(255, 0x1A, 0x1A, 0x1C);
    Gdiplus::Color blackBot(255, 0x08, 0x08, 0x0A);
    Gdiplus::LinearGradientBrush bgBrush(circleRc, blackTop, blackBot, Gdiplus::LinearGradientModeVertical);
    g.FillEllipse(&bgBrush, circleRc);

    // 3. Subtle dark border ring (highlights softly on hover)
    Gdiplus::Color ringColor = g_miniHover 
        ? Gdiplus::Color(255, 0xA0, 0xA0, 0xAC)
        : Gdiplus::Color(200, 0x44, 0x42, 0x4C);
    Gdiplus::Pen ringPen(ringColor, g_miniHover ? 2.0f : 1.5f);
    g.DrawEllipse(&ringPen, circleRc);

    // 4. Inner concentric black circle
    float innerPad = 10.0f;
    Gdiplus::RectF innerRc(innerPad, innerPad, size - innerPad * 2.0f, size - innerPad * 2.0f);
    Gdiplus::Color innerColor = g_miniHover 
        ? Gdiplus::Color(255, 0x22, 0x22, 0x26) 
        : Gdiplus::Color(255, 0x00, 0x00, 0x00);
    Gdiplus::SolidBrush innerBrush(innerColor);
    g.FillEllipse(&innerBrush, innerRc);

    Gdiplus::Color innerRingCol = g_miniHover 
        ? Gdiplus::Color(180, 0x6E, 0x6C, 0x78) 
        : Gdiplus::Color(100, 0x30, 0x2E, 0x36);
    Gdiplus::Pen innerPen(innerRingCol, 1.0f);
    g.DrawEllipse(&innerPen, innerRc);
  }

  Present();
}

static void EnterMiniCircle() {
  if (g_isMiniCircle.load() || !g_hwnd) return;

  // 1. Save current window bounds to restore later
  GetWindowRect(g_hwnd, &g_restoreRect);

  int winW = g_restoreRect.right - g_restoreRect.left;
  // Center mini circle at the location of the clicked 'X' button
  int closeCenterX = g_restoreRect.left + (winW - 16);
  int closeCenterY = g_restoreRect.top + 15;
  int miniX = closeCenterX - kMiniSize / 2;
  int miniY = closeCenterY - kMiniSize / 2;

  // Clamp to virtual screen
  int screenW = GetSystemMetrics(SM_CXSCREEN);
  int screenH = GetSystemMetrics(SM_CYSCREEN);
  if (miniX + kMiniSize > screenW) miniX = screenW - kMiniSize - 8;
  if (miniY + kMiniSize > screenH) miniY = screenH - kMiniSize - 8;
  if (miniX < 0) miniX = 8;
  if (miniY < 0) miniY = 8;

  g_isMiniCircle.store(true);
  g_miniDragging = false;
  g_miniMoved = false;
  g_miniHover = false;

  // Set window region to elliptic/circle
  HRGN hrgn = CreateEllipticRgn(0, 0, kMiniSize, kMiniSize);
  SetWindowRgn(g_hwnd, hrgn, TRUE);

  if (GetParent(g_hwnd)) {
    POINT p = { miniX, miniY };
    ScreenToClient(GetParent(g_hwnd), &p);
    SetWindowPos(g_hwnd, HWND_TOP, p.x, p.y, kMiniSize, kMiniSize,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
  } else {
    HWND after = g_topmost ? HWND_TOPMOST : HWND_TOP;
    SetWindowPos(g_hwnd, after, miniX, miniY, kMiniSize, kMiniSize,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
  }

  router::UpdateBounds();
  ComposeMiniCircle();
  Log("[ui] Entered mini circle mode at %d,%d", miniX, miniY);
}

static void RestoreFromMiniCircle() {
  if (!g_isMiniCircle.load() || !g_hwnd) return;

  RECT curMiniRc;
  GetWindowRect(g_hwnd, &curMiniRc);

  int winW_orig = g_restoreRect.right - g_restoreRect.left;
  int initMiniX = (g_restoreRect.left + (winW_orig - 16)) - kMiniSize / 2;
  int initMiniY = (g_restoreRect.top + 15) - kMiniSize / 2;
  int deltaX = curMiniRc.left - initMiniX;
  int deltaY = curMiniRc.top - initMiniY;

  int w = g_restoreRect.right - g_restoreRect.left;
  int h = g_restoreRect.bottom - g_restoreRect.top;
  if (w < 400) w = 1280;
  if (h < 300) h = 900;
  int nx = g_restoreRect.left + deltaX;
  int ny = g_restoreRect.top + deltaY;

  int screenW = GetSystemMetrics(SM_CXSCREEN);
  int screenH = GetSystemMetrics(SM_CYSCREEN);
  if (nx + w > screenW) nx = screenW - w;
  if (ny + h > screenH) ny = screenH - h;
  if (nx < 0) nx = 0;
  if (ny < 0) ny = 0;

  g_isMiniCircle.store(false);
  g_miniDragging = false;
  g_miniMoved = false;
  g_miniHover = false;

  // Restore rectangular window region
  SetWindowRgn(g_hwnd, nullptr, TRUE);

  if (GetParent(g_hwnd)) {
    POINT p = { nx, ny };
    ScreenToClient(GetParent(g_hwnd), &p);
    SetWindowPos(g_hwnd, HWND_TOP, p.x, p.y, w, h,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
  } else {
    HWND after = g_topmost ? HWND_TOPMOST : HWND_TOP;
    SetWindowPos(g_hwnd, after, nx, ny, w, h,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
  }

  if (g_browser && g_browser->GetHost()) {
    AllocPage(PageWidth(w), h - kHeader);
    g_browser->GetHost()->WasResized();
  }

  router::UpdateBounds();
  InvalidateRect(g_hwnd, nullptr, FALSE);
  ComposeAndPresent();
  Log("[ui] Restored from mini circle to %d,%d (%dx%d)", nx, ny, w, h);
}

static void HandleMiniCircleMouse(unsigned msg, int sx, int sy) {
  if (!g_hwnd || !g_isMiniCircle.load()) return;
  RECT rc;
  GetWindowRect(g_hwnd, &rc);
  int wx = sx - rc.left;
  int wy = sy - rc.top;
  int cx = kMiniSize / 2;
  int cy = kMiniSize / 2;
  int dx = wx - cx;
  int dy = wy - cy;
  int r = kMiniSize / 2;
  bool inCircle = (dx * dx + dy * dy <= r * r);

  if (msg == WM_MOUSEMOVE) {
    if (g_miniDragging) {
      int moveDx = sx - g_miniDragStart.x;
      int moveDy = sy - g_miniDragStart.y;
      if (abs(moveDx) > 3 || abs(moveDy) > 3) {
        g_miniMoved = true;
      }
      if (g_miniMoved) {
        int nx = g_miniWndStart.x + moveDx;
        int ny = g_miniWndStart.y + moveDy;
        int screenW = GetSystemMetrics(SM_CXSCREEN);
        int screenH = GetSystemMetrics(SM_CYSCREEN);
        if (nx < 0) nx = 0;
        if (ny < 0) ny = 0;
        if (nx + kMiniSize > screenW) nx = screenW - kMiniSize;
        if (ny + kMiniSize > screenH) ny = screenH - kMiniSize;
        SetWindowPos(g_hwnd, nullptr, nx, ny, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
        router::UpdateBounds();
      }
      SetCursor(LoadCursor(nullptr, IDC_SIZEALL));
      return;
    }
    if (inCircle != g_miniHover) {
      g_miniHover = inCircle;
      ComposeMiniCircle();
    }
    if (inCircle) {
      SetCursor(LoadCursor(nullptr, IDC_HAND));
    }
    return;
  }

  if (msg == WM_LBUTTONDOWN) {
    if (inCircle) {
      g_miniDragging = true;
      g_miniMoved = false;
      g_miniDragStart = { sx, sy };
      g_miniWndStart = { rc.left, rc.top };
    }
    return;
  }

  if (msg == WM_LBUTTONUP) {
    if (g_miniDragging) {
      g_miniDragging = false;
      if (!g_miniMoved) {
        Log("[ui] Mini circle clicked -> restoring to normal");
        RestoreFromMiniCircle();
      } else {
        router::UpdateBounds();
      }
    }
    return;
  }

  if (msg == WM_RBUTTONUP && inCircle) {
    Log("[ui] Mini circle right-clicked -> restoring to normal");
    RestoreFromMiniCircle();
    return;
  }
}

static void DeliverToPage(unsigned msg, int sx, int sy, int data) {
  if (g_isMiniCircle.load()) {
    HandleMiniCircleMouse(msg, sx, sy);
    return;
  }
  if (!g_browser || !g_browser->GetHost()) return;
  CefRefPtr<CefBrowserHost> bhost = g_browser->GetHost();

  RECT rc;
  GetWindowRect(g_hwnd, &rc);
  int hdr = kHeader;
  int clientW = rc.right - rc.left, clientH = rc.bottom - rc.top;
  int wx = sx - rc.left, wy = sy - rc.top;

  // Middle button drags the window itself — never reaches the page.
  if (msg == WM_MBUTTONDOWN) { DragBegin(sx, sy); return; }
  if (msg == WM_MBUTTONUP)   { DragEnd(); return; }

  // Resizing in progress
  if (g_resizing) {
    if (msg == WM_MOUSEMOVE) {
      UpdateResizeCursor(g_resizeEdge);
      ResizeMove(sx, sy);
      return;
    }
    if (msg == WM_LBUTTONUP) {
      ResizeEnd();
      UpdateResizeCursor(RESIZE_NONE);
      return;
    }
  }

  // Window drag in progress
  if (g_dragging) {
    if (msg == WM_MOUSEMOVE) { DragMove(sx, sy); return; }
    if (msg == WM_LBUTTONUP) { DragEnd(); return; }
  }

  // Hit test resize border/corners
  ResizeEdge resizeHit = HitTestResize(wx, wy, clientW, clientH);
  if (msg == WM_MOUSEMOVE && !g_dragging && !g_resizing) {
    UpdateResizeCursor(resizeHit);
  }
  if (msg == WM_LBUTTONDOWN && resizeHit != RESIZE_NONE) {
    ResizeBegin(sx, sy, resizeHit);
    UpdateResizeCursor(resizeHit);
    return;
  }

  bool inHeader = wy < hdr;

  if (inHeader) {
    if (msg == WM_MOUSEMOVE && !g_dragging && !g_resizing) {
      HeaderControl hit = HitTestHeader(wx, wy, clientW);
      if (hit != g_hoverCtrl) {
        g_hoverCtrl = hit;
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
      }
      return;
    }
    if (msg == WM_LBUTTONDOWN) {
      HeaderControl hit = HitTestHeader(wx, wy, clientW);
      if (hit == CTRL_CLOSE) {
        Log("[ui] Close 'X' button clicked by user — minimizing to circle");
        if (g_sb.IsSignedIn()) cookiesync::UploadCookies(false);
        EnterMiniCircle();
        return;
      }
      if (hit == CTRL_CLEAR) {
        g_thumbs.clear();
        g_thumbDrag = -1;
        g_sidebarScroll = 0;
        ghost::Hide();
        Log("[thumb] cleared (%d removed)", 0);
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
        return;
      }
      if (hit == CTRL_BACK) {
        if (g_browser && g_canGoBack) g_browser->GoBack();
        return;
      }
      if (hit == CTRL_FORWARD) {
        if (g_browser && g_canGoForward) g_browser->GoForward();
        return;
      }
      if (hit == CTRL_RELOAD) {
        if (g_browser) {
          if (g_isLoading) {
            g_browser->StopLoad();
            Log("[nav] stop loading");
          } else {
            g_browser->Reload();
            Log("[nav] reloading active page");
          }
        }
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
        return;
      }
      if (hit == CTRL_THEME) {
        g_darkTheme = !g_darkTheme;
        Log("[theme] switched to %s", g_darkTheme ? "DARK" : "LIGHT");
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
        return;
      }
      if (hit == CTRL_SEARCH) {
        int googleIdx = -1;
        for (int i = 0; i < (int)g_sites.size(); ++i) {
          if (g_sites[i].defaultUrl.find("google.com") != std::string::npos &&
              g_sites[i].name != L"Gmail" && g_sites[i].name != L"Gemini") {
            googleIdx = i;
            break;
          }
        }
        if (googleIdx >= 0) {
          SwitchToSite(googleIdx);
        } else {
          if (g_browser && g_browser->GetMainFrame()) {
            g_browser->GetMainFrame()->LoadURL("https://www.google.com/");
            if (g_browser->GetHost()) g_browser->GetHost()->SetFocus(true);
          }
        }
        Log("[nav] search button clicked -> Google");
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
        return;
      }
      if (hit == CTRL_SHIFT) {
        g_shiftToggle.store(!g_shiftToggle.load());
        Log("[shift] toggled via button -> %s", g_shiftToggle.load() ? "ON" : "OFF");
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
        return;
      }
      if (hit == CTRL_TYPING) {
        g_typingEnabled.store(!g_typingEnabled.load());
        Log("[typing] toggled via button -> %s", g_typingEnabled.load() ? "ON" : "OFF");
        if (g_typingEnabled.load()) {
          router::SyncCapsLock();
          if (g_browser && g_browser->GetHost()) {
            g_browser->GetHost()->SetFocus(true);
          }
        }
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
        return;
      }
      if (hit >= CTRL_TAB_BASE) {
        int tabIdx = (int)(hit - CTRL_TAB_BASE);
        SwitchToSite(tabIdx);
        return;
      }
      DragBegin(sx, sy);
      return;
    }
  } else {
    if (g_hoverCtrl != CTRL_NONE) {
      g_hoverCtrl = CTRL_NONE;
      InvalidateRect(g_hwnd, nullptr, FALSE);
      ComposeAndPresent();
    }
  }

  if (g_dragging) {
    if (msg == WM_MOUSEMOVE) { DragMove(sx, sy); return; }
    if (msg == WM_LBUTTONUP) { DragEnd(); return; }
  }

  if (inHeader) return;

  // Sidebar: wheel scrolls the thumbnail list; LMB on a thumbnail starts a
  // drag whose drop over the page attaches the shot to the composer.
  if (g_thumbDrag >= 0) {
    if (msg == WM_MOUSEMOVE) {
      g_thumbDragPos = { wx, wy };
      // Re-composite so the ghost blended into our DIB follows the cursor.
      ComposeAndPresent();
      return;
    }
    if (msg == WM_LBUTTONUP) { ThumbDropOrCancel(wx, wy, clientW); return; }
  }
  if (wx >= SidebarLeft(clientW) && wy >= hdr) {
    int btnX0 = SidebarLeft(clientW) + kThumbPad;
    int btnX1 = btnX0 + kThumbW;
    int btnY0 = hdr + kShotBtnPad;
    int btnY1 = btnY0 + kShotBtnH;
    bool inBtn = (wx >= btnX0 && wx <= btnX1 && wy >= btnY0 && wy <= btnY1);

    if (msg == WM_MOUSEMOVE && g_thumbDrag < 0) {
      if (inBtn != g_shotBtnHover) {
        g_shotBtnHover = inBtn;
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
      }
      if (inBtn) {
        SetCursor(LoadCursor(nullptr, IDC_HAND));
        return;
      }
    }

    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
      g_sidebarScroll -= (data > 0 ? 90 : -90);
      SidebarScrollClamp(clientH);
      InvalidateRect(g_hwnd, nullptr, FALSE);
      ComposeAndPresent();
      return;
    }
    if (msg == WM_LBUTTONDOWN) {
      if (inBtn) {
        Log("[ui] Sidebar SHOT button clicked -> taking screenshot");
        ScreenshotNow();
        return;
      }
      int idx = ThumbAt(wx, wy, clientW);
      if (idx >= 0) {
        g_thumbDrag = idx;
        g_thumbDragPos = { wx, wy };
        // Composite the drag ghost immediately (not only after the first
        // move) so the preview is visible from the very first pixel.
        ComposeAndPresent();
        Log("[thumb] drag start idx=%d at %d,%d", idx, wx, wy);
      } else {
        Log("[thumb] sidebar click MISS at %d,%d (thumbs=%u scroll=%d)",
            wx, wy, (unsigned)g_thumbs.size(), g_sidebarScroll);
      }
      return;   // sidebar clicks never reach the page
    }
    return;
  } else {
    if (g_shotBtnHover) {
      g_shotBtnHover = false;
      InvalidateRect(g_hwnd, nullptr, FALSE);
      ComposeAndPresent();
    }
  }

  // Left AI tool icon rail
  if (wx < kLeftRail && wy >= hdr) {
    if (msg == WM_MOUSEMOVE && !g_dragging && !g_resizing) {
      HeaderControl hit = HitTestLeftRail(wx, wy, clientH);
      if (hit != g_hoverCtrl) {
        g_hoverCtrl = hit;
        InvalidateRect(g_hwnd, nullptr, FALSE);
        ComposeAndPresent();
      }
      return;
    }
    if (msg == WM_LBUTTONDOWN) {
      HeaderControl hit = HitTestLeftRail(wx, wy, clientH);
      if (hit >= CTRL_TAB_BASE && hit < CTRL_TAB_BASE + (int)g_sites.size()) {
        int siteIdx = (int)hit - CTRL_TAB_BASE;
        SwitchToSite(siteIdx);
      }
      return;
    }
    return;
  }

  // Page area: forward to CEF as OSR events in view (page) coordinates.
  int cx = wx - kLeftRail;
  int cy = wy - hdr;
  if (cx < 0) cx = 0;
  if (cy < 0) cy = 0;

  switch (msg) {
    case WM_LBUTTONDOWN: g_mkFlags |= MK_LBUTTON; break;
    case WM_LBUTTONUP:   g_mkFlags &= ~MK_LBUTTON; break;
    case WM_RBUTTONDOWN: g_mkFlags |= MK_RBUTTON; break;
    case WM_RBUTTONUP:   g_mkFlags &= ~MK_RBUTTON; break;
    case WM_MBUTTONDOWN: g_mkFlags |= MK_MBUTTON; break;
    case WM_MBUTTONUP:   g_mkFlags &= ~MK_MBUTTON; break;
  }

  CefMouseEvent ev;
  ev.x = cx;
  ev.y = cy;
  ev.modifiers = CefModifiers();

  if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
    SHORT delta = (SHORT)data;
    if (msg == WM_MOUSEWHEEL)
      bhost->SendMouseWheelEvent(ev, 0, delta);
    else
      bhost->SendMouseWheelEvent(ev, delta, 0);
    return;
  }
  switch (msg) {
    case WM_MOUSEMOVE:
      bhost->SendMouseMoveEvent(ev, false);
      break;
    case WM_LBUTTONDOWN:
      bhost->SetFocus(true);
      bhost->SendMouseMoveEvent(ev, false);
      bhost->SendMouseClickEvent(ev, MBT_LEFT, false, 1);
      DiagnoseClick(cx, cy);
      break;
    case WM_LBUTTONUP:
      bhost->SendMouseClickEvent(ev, MBT_LEFT, true, 1);
      break;
    case WM_RBUTTONDOWN:
      bhost->SendMouseMoveEvent(ev, false);
      bhost->SendMouseClickEvent(ev, MBT_RIGHT, false, 1);
      break;
    case WM_RBUTTONUP:
      bhost->SendMouseClickEvent(ev, MBT_RIGHT, true, 1);
      break;
  }
}

// ---------------------------------------------------------------- chrome paint
// Header band, grip, sidebar background + thumbnails — drawn into the
// composite DIB.

// Drag ghost: blend the dragged thumbnail at the cursor directly into the
// composite DIB — the exact approach the working Ultralight build used. A
// separate ghost window cannot win here: the overlay's topmost watchdog
// re-raises the overlay every 30 ms, so any separate window always ends up
// BEHIND the overlay and the drag preview is invisible. Thumb pixels are
// treated as opaque at 75% strength (CEF paint alpha is unreliable).
static void CompositeDragGhost(int winW, int winH) {
  if (g_thumbDrag < 0 || g_thumbDrag >= (int)g_thumbs.size()) return;
  const Thumb& t = g_thumbs[g_thumbDrag];
  int gx = g_thumbDragPos.x - t.w / 2, gy = g_thumbDragPos.y - t.h / 2;
  DWORD* px = (DWORD*)g_memBits;
  for (int y = 0; y < t.h; ++y) {
    int dy = gy + y;
    if (dy < 0 || dy >= winH) continue;
    for (int x = 0; x < t.w; ++x) {
      int dx = gx + x;
      if (dx < 0 || dx >= winW) continue;
      DWORD s = *(const DWORD*)&t.px[(size_t)y * t.w * 4 + (size_t)x * 4];
      DWORD* d = &px[(size_t)dy * winW + dx];
      DWORD r = (((s & 0xFF) * 3) + (*d & 0xFF)) / 4;
      DWORD g2 = ((((s >> 8) & 0xFF) * 3) + ((*d >> 8) & 0xFF)) / 4;
      DWORD b2 = ((((s >> 16) & 0xFF) * 3) + ((*d >> 16) & 0xFF)) / 4;
      *d = 0xFF000000 | (r & 0xFF) | ((g2 & 0xFF) << 8) | ((b2 & 0xFF) << 16);
    }
  }
}

static void DrawTopBar(HDC hdc, int winW, int hdr) {
  const ThemeColors& th = GetTheme();

  // 1. Header background
  RECT headRc = { 0, 0, winW, hdr };
  HBRUSH barBrush = CreateSolidBrush(th.bgBar);
  FillRect(hdc, &headRc, barBrush);
  DeleteObject(barBrush);

  // Subtle bottom border for header
  HPEN sepPen = CreatePen(PS_SOLID, 1, th.border);
  HGDIOBJ oldPen = SelectObject(hdc, sepPen);
  MoveToEx(hdc, 0, hdr - 1, nullptr);
  LineTo(hdc, winW, hdr - 1);
  SelectObject(hdc, oldPen);
  DeleteObject(sepPen);

  SetBkMode(hdc, TRANSPARENT);

  HFONT fontNorm = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  HFONT fontBold = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  HFONT fontSym  = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Symbol");

  int btnY0 = 3;
  int btnY1 = hdr - 3;

  auto DrawPill = [&](const RECT& rc, COLORREF bg, COLORREF border) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pn = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, pn);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 6, 6);
    SelectObject(hdc, op);
    SelectObject(hdc, ob);
    DeleteObject(pn);
    DeleteObject(br);
  };

  // 2. Left corner: Back, Forward, Reload/Stop, Theme Toggle
  HGDIOBJ oldFont = SelectObject(hdc, fontSym ? fontSym : fontNorm);

  // Back button
  RECT backRc = { 6, btnY0, 30, btnY1 };
  bool backHover = (g_hoverCtrl == CTRL_BACK);
  if (backHover && g_canGoBack) {
    DrawPill(backRc, th.pillHover, th.pillBorder);
  }
  SetTextColor(hdc, g_canGoBack ? (backHover ? th.textPrimary : th.textMuted) : th.textDim);
  DrawTextW(hdc, L"\u25C0", -1, &backRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  // Forward button
  RECT fwdRc = { 34, btnY0, 58, btnY1 };
  bool fwdHover = (g_hoverCtrl == CTRL_FORWARD);
  if (fwdHover && g_canGoForward) {
    DrawPill(fwdRc, th.pillHover, th.pillBorder);
  }
  SetTextColor(hdc, g_canGoForward ? (fwdHover ? th.textPrimary : th.textMuted) : th.textDim);
  DrawTextW(hdc, L"\u25B6", -1, &fwdRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  // Reload / Stop icon button
  RECT reloadRc = { 62, btnY0, 88, btnY1 };
  bool reloadHover = (g_hoverCtrl == CTRL_RELOAD);
  DrawPill(reloadRc, reloadHover ? th.pillHover : th.pillBg,
           reloadHover ? th.accent : th.pillBorder);
  SetTextColor(hdc, reloadHover ? th.textPrimary : th.textMuted);
  DrawTextW(hdc, g_isLoading ? L"\u2715" : L"\u21BB", -1, &reloadRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  // Theme Toggle button (Dark/Light) right next to Reload
  RECT themeRc = { 92, btnY0, 118, btnY1 };
  bool themeHover = (g_hoverCtrl == CTRL_THEME);
  DrawPill(themeRc, themeHover ? th.pillHover : th.pillBg,
           themeHover ? th.accent : th.pillBorder);
  SetTextColor(hdc, themeHover ? th.accent : th.textMuted);
  DrawTextW(hdc, g_darkTheme ? L"\u263E" : L"\u2600", -1, &themeRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  // Divider
  HPEN divPen = CreatePen(PS_SOLID, 1, th.border);
  HGDIOBJ prevPen = SelectObject(hdc, divPen);
  MoveToEx(hdc, 124, 6, nullptr);
  LineTo(hdc, 124, hdr - 6);
  SelectObject(hdc, prevPen);
  DeleteObject(divPen);

  // Typing toggle button (anchored right before sidebar)
  int typX1 = SidebarLeft(winW) - 8;
  int typX0 = typX1 - 96;
  RECT typRc = { typX0, btnY0, typX1, btnY1 };
  bool typHover = (g_hoverCtrl == CTRL_TYPING);
  bool typingOn = g_typingEnabled.load();

  if (typingOn) {
    DrawPill(typRc, typHover ? th.pillHover : th.pillActive, th.accent);
  } else {
    DrawPill(typRc, typHover ? th.pillHover : th.pillBg, th.pillBorder);
  }

  // Typing Dot indicator (crimson when active, muted when off — no green!)
  int typDotX = typX0 + 10;
  int typDotY = (btnY0 + btnY1) / 2 - 3;
  COLORREF typDotColor = typingOn ? th.accent : th.textDim;
  HBRUSH typDotBr = CreateSolidBrush(typDotColor);
  HPEN typDotPn = CreatePen(PS_SOLID, 1, typDotColor);
  HGDIOBJ oBr = SelectObject(hdc, typDotBr);
  HGDIOBJ oPn = SelectObject(hdc, typDotPn);
  Ellipse(hdc, typDotX, typDotY, typDotX + 6, typDotY + 6);
  SelectObject(hdc, oPn);
  SelectObject(hdc, oBr);
  DeleteObject(typDotPn);
  DeleteObject(typDotBr);

  // Text label: "TYPE: ON" / "TYPE: OFF"
  SelectObject(hdc, fontBold);
  RECT typTextRc = { typX0 + 22, btnY0, typX1 - 4, btnY1 };
  SetTextColor(hdc, typingOn ? th.textPrimary : (typHover ? th.textPrimary : th.textMuted));
  DrawTextW(hdc, typingOn ? L"TYPE: ON" : L"TYPE: OFF", -1, &typTextRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

  // Shift toggle button (anchored left of typing button)
  int shfX1 = typX0 - 8;
  int shfX0 = shfX1 - 96;
  RECT shfRc = { shfX0, btnY0, shfX1, btnY1 };
  bool shfHover = (g_hoverCtrl == CTRL_SHIFT);
  bool shiftOn = g_shiftToggle.load();

  if (shiftOn) {
    DrawPill(shfRc, shfHover ? th.pillHover : th.pillActive, th.accent);
  } else {
    DrawPill(shfRc, shfHover ? th.pillHover : th.pillBg, th.pillBorder);
  }

  // Shift Dot indicator
  int shfDotX = shfX0 + 10;
  int shfDotY = (btnY0 + btnY1) / 2 - 3;
  COLORREF shfDotColor = shiftOn ? th.accent : th.textDim;
  HBRUSH shfDotBr = CreateSolidBrush(shfDotColor);
  HPEN shfDotPn = CreatePen(PS_SOLID, 1, shfDotColor);
  HGDIOBJ osBr = SelectObject(hdc, shfDotBr);
  HGDIOBJ osPn = SelectObject(hdc, shfDotPn);
  Ellipse(hdc, shfDotX, shfDotY, shfDotX + 6, shfDotY + 6);
  SelectObject(hdc, osPn);
  SelectObject(hdc, osBr);
  DeleteObject(shfDotPn);
  DeleteObject(shfDotBr);

  // Text label: "SHIFT: ON" / "SHIFT: OFF"
  SelectObject(hdc, fontBold);
  RECT shfTextRc = { shfX0 + 22, btnY0, shfX1 - 4, btnY1 };
  SetTextColor(hdc, shiftOn ? th.textPrimary : (shfHover ? th.textPrimary : th.textMuted));
  DrawTextW(hdc, shiftOn ? L"SHIFT: ON" : L"SHIFT: OFF", -1, &shfTextRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

  // Divider between shift and type buttons
  HPEN divPenMid = CreatePen(PS_SOLID, 1, th.border);
  HGDIOBJ prevPenMid = SelectObject(hdc, divPenMid);
  MoveToEx(hdc, typX0 - 4, 6, nullptr);
  LineTo(hdc, typX0 - 4, hdr - 6);
  SelectObject(hdc, prevPenMid);
  DeleteObject(divPenMid);

  // Divider before shift button
  HPEN divPenShf = CreatePen(PS_SOLID, 1, th.border);
  HGDIOBJ prevPenShf = SelectObject(hdc, divPenShf);
  MoveToEx(hdc, shfX0 - 8, 6, nullptr);
  LineTo(hdc, shfX0 - 8, hdr - 6);
  SelectObject(hdc, prevPenShf);
  DeleteObject(divPenShf);

  // Drag area with centered grip (between theme button and shift button)
  int dragLeft = 130;
  int dragRight = shfX0 - 14;
  if (dragRight > dragLeft + 24) {
    int gcx = (dragLeft + dragRight) / 2;
    int gcy = hdr / 2;
    HBRUSH gripBr = CreateSolidBrush(th.textDim);
    for (int j = -2; j <= 2; ++j) {
      if (j == 0) continue;
      int gx = gcx + (j > 0 ? (j - 1) * 7 + 4 : j * 7 + 3);
      RECT g = { gx, gcy - 2, gx + 3, gcy + 2 };
      FillRect(hdc, &g, gripBr);
    }
    DeleteObject(gripBr);
  }

  // 5. CLEAR button (above sidebar, left of Close button)
  RECT clearRc = { SidebarLeft(winW) + 4, btnY0, winW - 32, btnY1 };
  bool clearHover = (g_hoverCtrl == CTRL_CLEAR);
  DrawPill(clearRc, clearHover ? th.pillHover : th.pillBg,
           clearHover ? th.accent : th.pillBorder);
  SetTextColor(hdc, clearHover ? th.accent : th.textMuted);
  SelectObject(hdc, fontBold);
  DrawTextW(hdc, L"CLEAR", -1, &clearRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  // 6. CLOSE (X) button (far top-right)
  RECT closeRc = { winW - 28, btnY0, winW - 4, btnY1 };
  bool closeHover = (g_hoverCtrl == CTRL_CLOSE);
  DrawPill(closeRc, closeHover ? th.accent : th.pillBg,
           closeHover ? th.accent : th.pillBorder);
  SetTextColor(hdc, closeHover ? RGB(0xFF, 0xFF, 0xFF) : th.textMuted);
  SelectObject(hdc, fontSym ? fontSym : fontBold);
  DrawTextW(hdc, L"\u2715", -1, &closeRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  // Clean up GDI fonts
  SelectObject(hdc, oldFont);
  if (fontNorm) DeleteObject(fontNorm);
  if (fontBold) DeleteObject(fontBold);
  if (fontSym)  DeleteObject(fontSym);
}

static void DrawSidebarShotButton(HDC hdc, int winW, int hdr) {
  const ThemeColors& th = GetTheme();
  int btnX0 = SidebarLeft(winW) + kThumbPad;
  int btnW = kThumbW;
  int btnX1 = btnX0 + btnW;
  int btnY0 = hdr + kShotBtnPad;
  int btnY1 = btnY0 + kShotBtnH;
  RECT btnRc = { btnX0, btnY0, btnX1, btnY1 };

  // Draw modern pill button
  HBRUSH br = CreateSolidBrush(g_shotBtnHover ? th.pillHover : th.pillActive);
  HPEN pn = CreatePen(PS_SOLID, 1, g_shotBtnHover ? th.accent : th.pillBorder);
  HGDIOBJ ob = SelectObject(hdc, br);
  HGDIOBJ op = SelectObject(hdc, pn);
  RoundRect(hdc, btnRc.left, btnRc.top, btnRc.right, btnRc.bottom, 8, 8);
  SelectObject(hdc, op);
  SelectObject(hdc, ob);
  DeleteObject(pn);
  DeleteObject(br);

  // Draw camera icon
  int camX = btnX0 + 8;
  int camY = btnY0 + 8;
  int camW = 14;
  int camH = 11;
  COLORREF iconCol = g_shotBtnHover ? th.accent : th.textMuted;
  HPEN camPen = CreatePen(PS_SOLID, 1, iconCol);
  HGDIOBJ prevPen = SelectObject(hdc, camPen);
  HGDIOBJ prevBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));

  // Camera top bump
  Rectangle(hdc, camX + 4, camY - 2, camX + 9, camY + 1);
  // Camera body
  RoundRect(hdc, camX, camY, camX + camW, camY + camH, 3, 3);
  // Camera lens
  Ellipse(hdc, camX + 4, camY + 2, camX + 10, camY + 8);

  SelectObject(hdc, prevBrush);
  SelectObject(hdc, prevPen);
  DeleteObject(camPen);

  // Draw button label "SHOT"
  HFONT fontBold = CreateFontW(-11, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  HGDIOBJ oldF = SelectObject(hdc, fontBold);
  SetBkMode(hdc, TRANSPARENT);
  SetTextColor(hdc, g_shotBtnHover ? th.textPrimary : th.textMuted);
  RECT textRc = { camX + camW + 5, btnY0, btnX1 - 4, btnY1 };
  DrawTextW(hdc, L"SHOT", -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  SelectObject(hdc, oldF);
  DeleteObject(fontBold);

  // Subtle separator line below button
  int sepY = btnY1 + 5;
  HPEN sepPen = CreatePen(PS_SOLID, 1, th.border);
  HGDIOBJ prevSep = SelectObject(hdc, sepPen);
  MoveToEx(hdc, SidebarLeft(winW) + 6, sepY, nullptr);
  LineTo(hdc, winW - 6, sepY);
  SelectObject(hdc, prevSep);
  DeleteObject(sepPen);
}

static void DrawChrome(HDC hdc, int winW, int winH) {
  int hdr = kHeader;

  DrawTopBar(hdc, winW, hdr);

  // Left AI tool icon rail (G=Gemini, M=Mail, C=ChatGPT, P=Perplexity, D=DeepSeek, A=Claude, S=Search)
  const ThemeColors& th = GetTheme();
  {
    RECT railRc = { 0, hdr, kLeftRail, winH };
    HBRUSH railBg = CreateSolidBrush(th.bgRail);
    FillRect(hdc, &railRc, railBg);
    DeleteObject(railBg);

    HPEN railSep = CreatePen(PS_SOLID, 1, th.border);
    HGDIOBJ oldP = SelectObject(hdc, railSep);
    MoveToEx(hdc, kLeftRail - 1, hdr, nullptr);
    LineTo(hdc, kLeftRail - 1, winH);
    SelectObject(hdc, oldP);
    DeleteObject(railSep);

    HFONT railFont = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HGDIOBJ oldRF = SelectObject(hdc, railFont);
    SetBkMode(hdc, TRANSPARENT);

    int y = hdr + 8;
    for (int i = 0; i < (int)g_sites.size(); ++i) {
      if (y + 28 > winH - 4) break;
      bool isActive = (i == g_activeSite);
      bool isHover = (g_hoverCtrl == (CTRL_TAB_BASE + i));
      RECT btnRc = { 5, y, 33, y + 28 };

      HBRUSH br = CreateSolidBrush(isActive ? th.pillActive : (isHover ? th.pillHover : th.pillBg));
      HPEN pn = CreatePen(PS_SOLID, 1, isActive ? g_sites[i].accentColor : (isHover ? th.accent : th.pillBorder));
      HGDIOBJ ob = SelectObject(hdc, br);
      HGDIOBJ op = SelectObject(hdc, pn);
      RoundRect(hdc, btnRc.left, btnRc.top, btnRc.right, btnRc.bottom, 7, 7);
      SelectObject(hdc, op);
      SelectObject(hdc, ob);
      DeleteObject(pn);
      DeleteObject(br);

      if (isActive) {
        RECT acc = { 2, y + 5, 4, y + 23 };
        HBRUSH accBr = CreateSolidBrush(g_sites[i].accentColor);
        FillRect(hdc, &acc, accBr);
        DeleteObject(accBr);
      }

      const wchar_t* letter = L"?";
      if (g_sites[i].name == L"Gemini") letter = L"G";
      else if (g_sites[i].name == L"Gmail") letter = L"M";
      else if (g_sites[i].name == L"ChatGPT") letter = L"C";
      else if (g_sites[i].name == L"Perplexity") letter = L"P";
      else if (g_sites[i].name == L"DeepSeek") letter = L"D";
      else if (g_sites[i].name == L"Claude") letter = L"A";
      else if (g_sites[i].name == L"Google") letter = L"S";
      else if (!g_sites[i].name.empty()) {
        static wchar_t cBuf[2] = { 0, 0 };
        cBuf[0] = g_sites[i].name[0];
        letter = cBuf;
      }

      COLORREF col = g_sites[i].accentColor;
      if (!isActive && !isHover) {
        col = RGB(GetRValue(col) * 4 / 5, GetGValue(col) * 4 / 5, GetBValue(col) * 4 / 5);
      }
      SetTextColor(hdc, isActive ? th.textPrimary : col);
      DrawTextW(hdc, letter, -1, &btnRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

      y += 34;
    }
    SelectObject(hdc, oldRF);
    DeleteObject(railFont);
  }

  // Sidebar band + thumbnails.
  RECT sideRc = { SidebarLeft(winW), hdr, winW, winH };
  HBRUSH sideBg = CreateSolidBrush(th.bgSidebar);
  FillRect(hdc, &sideRc, sideBg);
  DeleteObject(sideBg);

  HPEN sideSep = CreatePen(PS_SOLID, 1, th.border);
  HGDIOBJ oldSS = SelectObject(hdc, sideSep);
  MoveToEx(hdc, SidebarLeft(winW), hdr, nullptr);
  LineTo(hdc, SidebarLeft(winW), winH);
  SelectObject(hdc, oldSS);
  DeleteObject(sideSep);

  int topY = hdr + kThumbAreaTopOffset;
  HRGN clipRgn = CreateRectRgn(SidebarLeft(winW), topY, winW, winH);
  SelectClipRgn(hdc, clipRgn);

  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  HPEN border = CreatePen(PS_SOLID, 1, th.pillBorder);
  HGDIOBJ oldPen = SelectObject(hdc, border);
  HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
  for (int i = 0; i < (int)g_thumbs.size(); ++i) {
    Thumb& t = g_thumbs[i];
    int tx = SidebarLeft(winW) + kThumbPad;
    int ty = ThumbY0(i) - g_sidebarScroll;
    if (ty + t.h < topY || ty > winH) continue;
    bmi.bmiHeader.biWidth = t.w;
    bmi.bmiHeader.biHeight = -t.h;
    SetDIBitsToDevice(hdc, tx, ty, t.w, t.h, 0, 0, 0, t.h,
                      t.px.data(), &bmi, DIB_RGB_COLORS);
    Rectangle(hdc, tx - 1, ty - 1, tx + t.w + 1, ty + t.h + 1);
  }
  SelectObject(hdc, oldBrush);
  SelectObject(hdc, oldPen);
  DeleteObject(border);

  SelectClipRgn(hdc, nullptr);
  DeleteObject(clipRgn);

  // If no thumbnails, render subtle guidance hint
  if (g_thumbs.empty()) {
    RECT hintRc = { SidebarLeft(winW) + 6, topY + 12, winW - 6, winH - 24 };
    HFONT fontMuted = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HGDIOBJ oldF = SelectObject(hdc, fontMuted);
    SetTextColor(hdc, th.textDim);
    DrawTextW(hdc, L"Click SHOT\nor Alt+S to\ncapture", -1, &hintRc, DT_CENTER | DT_WORDBREAK);
    SelectObject(hdc, oldF);
    DeleteObject(fontMuted);
  }

  // Draw pinned SHOT button at the top of the screenshot section
  DrawSidebarShotButton(hdc, winW, hdr);

  // Bottom-right corner resize grip indicator
  COLORREF gripCol = (g_resizing && g_resizeEdge == RESIZE_BOTTOMRIGHT)
      ? th.accent
      : ((g_lastResizeHover == RESIZE_BOTTOMRIGHT) ? th.textMuted : th.textDim);
  HPEN gripPen = CreatePen(PS_SOLID, 1, gripCol);
  HGDIOBJ prevGripPen = SelectObject(hdc, gripPen);
  for (int d = 4; d <= 16; d += 4) {
    MoveToEx(hdc, winW - d, winH - 2, nullptr);
    LineTo(hdc, winW - 2, winH - d);
  }
  SelectObject(hdc, prevGripPen);
  DeleteObject(gripPen);
}

// ---------------------------------------------------------------- wndproc
static void CefPumpNow() {
  CefDoMessageLoopWork();
}

static void OpenVaultDialog() {
  if (!g_sb.IsSignedIn()) {
    MessageBoxW(g_hwnd, L"Please sign in with your Vincenzo account to use the cloud password vault.",
                L"Vincenzo Vault", MB_ICONINFORMATION | MB_OK);
    return;
  }
  std::string curUrl = g_url;
  if (g_browser && g_browser->GetMainFrame()) {
    std::string u = g_browser->GetMainFrame()->GetURL().ToString();
    if (!u.empty()) curUrl = u;
  }
  std::string origin = curUrl;
  size_t schemeEnd = origin.find("://");
  if (schemeEnd != std::string::npos) {
    size_t slash = origin.find('/', schemeEnd + 3);
    if (slash != std::string::npos) origin = origin.substr(0, slash);
  }
  vaultui::ShowVaultDialog(GetModuleHandleW(nullptr), g_hwnd, &g_sb, origin,
    [](const std::string& user, const std::string& pass) {
      if (!g_browser || !g_browser->GetMainFrame()) return;
      std::string js =
        "(function(){var u=\"" + sb::json::Escape(user) + "\",p=\"" + sb::json::Escape(pass) + "\";"
        "var pf=document.querySelector('input[type=\"password\"]');"
        "var ins=Array.from(document.querySelectorAll('input:not([type=\"hidden\"]):not([type=\"password\"])'))"
        ".filter(function(e){return e.offsetParent!==null&&/text|email|tel/i.test(e.type||'text');});"
        "var uf=ins.length?ins[ins.length-1]:null;"
        "function setV(el,v){if(!el)return;var d=Object.getOwnPropertyDescriptor(HTMLInputElement.prototype,'value');"
        "if(d&&d.set)d.set.call(el,v);else el.value=v;el.dispatchEvent(new Event('input',{bubbles:true}));"
        "el.dispatchEvent(new Event('change',{bubbles:true}));}"
        "setV(uf,u);setV(pf,p);if(pf)pf.focus();})();";
      g_browser->GetMainFrame()->ExecuteJavaScript(js, g_browser->GetMainFrame()->GetURL(), 0);
    });
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  switch (msg) {
    case WM_NCHITTEST:
      return HTTRANSPARENT;          // click-through: router owns all input

    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;

    case WM_ERASEBKGND:
      return 1;

    case WM_PAINT: {                 // hosted child mode presents here
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      RECT rc;
      GetClientRect(hwnd, &rc);
      if (g_memDC)
        BitBlt(hdc, 0, 0, rc.right - rc.left, rc.bottom - rc.top, g_memDC, 0, 0, SRCCOPY);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_SIZE:
      if (!g_isMiniCircle.load() && g_browser && g_browser->GetHost()) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        AllocPage(PageWidth(rc.right - rc.left), rc.bottom - rc.top - kHeader);
        g_browser->GetHost()->WasResized();
      }
      InvalidateRect(hwnd, nullptr, FALSE);
      if (g_isMiniCircle.load()) {
        ComposeMiniCircle();
      } else {
        ComposeAndPresent();
      }
      break;

    case WM_DPICHANGED: {
      RECT* rc = (RECT*)lParam;
      SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left,
                   rc->bottom - rc->top, SWP_NOZORDER | SWP_NOACTIVATE);
      InvalidateRect(hwnd, nullptr, FALSE);
      ComposeAndPresent();
      return 0;
    }

    case router::kRouterMsg: {
      auto* ev = (router::RouterEvent*)lParam;
      if (ev) {
        DeliverToPage(ev->msg, ev->x, ev->y, ev->data);
        HeapFree(GetProcessHeap(), 0, ev);
      }
      return 0;
    }

    case router::kRouterKeyMsg: {
      auto* ev = (router::RouterKeyEvent*)lParam;
      if (ev) {
        DeliverKeyToPage(ev->msg, ev->vkCode, ev->scanCode, ev->flags);
        HeapFree(GetProcessHeap(), 0, ev);
      }
      return 0;
    }

    case router::kChordToggle: Log("[chord] toggle"); DoToggle(); return 0;
    case router::kChordShot:   Log("[chord] screenshot"); ScreenshotNow(); return 0;
    case router::kChordVault:  Log("[chord] vault"); OpenVaultDialog(); return 0;
    case router::kChordQuit: {
      Log("[chord] quit — syncing cookies before exit");
      SignalCleanExit();
      if (g_sb.IsSignedIn()) {
        HANDLE hSyncEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        cookiesync::UploadCookies(true, hSyncEv);
        if (hSyncEv) {
          WaitForSingleObject(hSyncEv, 4000);
          CloseHandle(hSyncEv);
        }
      }
      g_allowExit.store(true);
      DestroyWindow(hwnd);
      return 0;
    }
    case router::kChordRestart: {
      Log("[chord] restart — syncing cookies and relaunching");
      SignalCleanExit();
      if (g_sb.IsSignedIn()) {
        HANDLE hSyncEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        cookiesync::UploadCookies(true, hSyncEv);
        if (hSyncEv) {
          WaitForSingleObject(hSyncEv, 4000);
          CloseHandle(hSyncEv);
        }
      }
      wchar_t exePath[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, exePath, MAX_PATH);
      STARTUPINFOW si = { sizeof(si) };
      PROCESS_INFORMATION pi = {};
      if (CreateProcessW(exePath, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
      }
      g_allowExit.store(true);
      DestroyWindow(hwnd);
      return 0;
    }
    case router::kChordTypingToggle: {
      g_typingEnabled.store(!g_typingEnabled.load());
      Log("[chord] typing toggle -> %s", g_typingEnabled.load() ? "ON" : "OFF");
      if (g_typingEnabled.load()) {
        router::SyncCapsLock();
        if (g_browser && g_browser->GetHost()) {
          g_browser->GetHost()->SetFocus(true);
        }
      }
      InvalidateRect(hwnd, nullptr, FALSE);
      ComposeAndPresent();
      return 0;
    }
    case router::kChordShiftToggle: {
      g_shiftToggle.store(!g_shiftToggle.load());
      Log("[chord] shift toggle -> %s", g_shiftToggle.load() ? "ON" : "OFF");
      InvalidateRect(hwnd, nullptr, FALSE);
      ComposeAndPresent();
      return 0;
    }
    case router::kChordPaste:  Log("[chord] paste"); PasteFromClipboard(); return 0;
    case router::kChordTabNext:
      Log("[chord] next site");
      SwitchToSite((g_activeSite + 1) % (int)g_sites.size());
      return 0;
    case router::kChordSiteBase:
    case router::kChordSiteBase + 1:
    case router::kChordSiteBase + 2:
    case router::kChordSiteBase + 3:
    case router::kChordSiteBase + 4:
    case router::kChordSiteBase + 5:
    case router::kChordSiteBase + 6:
      Log("[chord] switch site idx=%d", (int)(msg - router::kChordSiteBase));
      SwitchToSite((int)(msg - router::kChordSiteBase));
      return 0;

    case kSyncDoneMsg:
      InvalidateRect(hwnd, nullptr, FALSE);
      ComposeAndPresent();
      return 0;

    case kCefWorkMsg:
      CefPumpNow();
      return 0;

    case WM_TIMER:
      if (wParam == kCefTimerId) {
        KillTimer(hwnd, kCefTimerId);
        CefPumpNow();
      } else if (wParam == kPumpTimerId) {
        CefPumpNow();   // safety pump even if a scheduling callback was lost
      }
      return 0;

    case WM_CLOSE:
      if (!g_allowExit.load()) {
        Log("[guard] Blocked unauthorized WM_CLOSE from external process");
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;

    case WM_SYSCOMMAND:
      if ((wParam & 0xFFF0) == SC_CLOSE) {
        if (!g_allowExit.load()) {
          Log("[guard] Blocked unauthorized SC_CLOSE from external process");
          return 0;
        }
      }
      return DefWindowProc(hwnd, msg, wParam, lParam);

    case WM_DESTROY:
      SaveCurrentGeometry();
      router::Stop();
      ghost::Destroy();
      cursor::Destroy();
      host::Shutdown();
      PostQuitMessage(0);
      break;

    default:
      return DefWindowProc(hwnd, msg, wParam, lParam);
  }
  return 0;
}

// ---------------------------------------------------------------- CEF init
static std::string SubprocessPath() {
  char exePath[MAX_PATH];
  GetModuleFileNameA(nullptr, exePath, MAX_PATH);
  PathRemoveFileSpecA(exePath);
  return std::string(exePath) + "\\qshelper.exe";
}

static bool InitCef() {
  CefMainArgs main_args(GetModuleHandleW(nullptr));
  CefRefPtr<OverlayApp> app(new OverlayApp());

  // If this exe is ever (mis)used as a subprocess, run it as such.
  int exit_code = CefExecuteProcess(main_args, app.get(), nullptr);
  if (exit_code >= 0) return exit_code == 0;

  CefSettings settings;
  settings.no_sandbox = true;
  settings.windowless_rendering_enabled = true;
  settings.external_message_pump = true;
  settings.multi_threaded_message_loop = false;
  CefString(&settings.browser_subprocess_path) = ToWide(SubprocessPath()).c_str();
  CefString(&settings.cache_path) = ToWide(g_dataDir + "\\cef-cache").c_str();
  CefString(&settings.root_cache_path) = ToWide(g_dataDir + "\\cef-cache").c_str();
  CefString(&settings.log_file) = ToWide(g_dataDir + "\\cef.log").c_str();
  settings.log_severity = LOGSEVERITY_WARNING;
  settings.persist_session_cookies = true;
  CefString(&settings.user_agent) = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
  CefString(&settings.accept_language_list) = L"en-US,en";

  bool inited = CefInitialize(main_args, settings, app.get(), nullptr);
  if (!inited) {
    // A just-exited sibling can leave the profile lock momentarily held.
    Log("[cef] CefInitialize failed (%lu) — retrying once after 2s", GetLastError());
    Sleep(2000);
    inited = CefInitialize(main_args, settings, app.get(), nullptr);
  }
  if (!inited) {
    Log("[cef] CefInitialize FAILED");
    return false;
  }

  RECT rc;
  GetClientRect(g_hwnd, &rc);
  AllocPage(PageWidth(rc.right - rc.left), rc.bottom - rc.top - kHeader);

  CefWindowInfo window_info;
  window_info.SetAsWindowless(g_hwnd);

  CefBrowserSettings browser_settings;
  browser_settings.windowless_frame_rate = 30; // smooth + low CPU on 2GB RAM PCs
  browser_settings.background_color = CefColorSetARGB(255, 255, 255, 255);

  CefRefPtr<OverlayClient> client(new OverlayClient());
  std::string initialUrl = g_sb.IsSignedIn() ? "about:blank" : g_url;
  bool ok = CefBrowserHost::CreateBrowser(window_info, client.get(),
                                          CefString(initialUrl.c_str()),
                                          browser_settings, nullptr, nullptr);
  Log("[cef] CreateBrowser -> %d (subproc=%s)", (int)ok, SubprocessPath().c_str());
  return ok;
}

// ---------------------------------------------------------------- winmain
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
  HardenProcessSecurity();
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  int argc = 0;
  LPWSTR* argvW = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::vector<std::string> args;
  for (int i = 0; i < argc; ++i) {
    int n = WideCharToMultiByte(CP_UTF8, 0, argvW[i], -1, nullptr, 0, nullptr, nullptr);
    std::string a((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, argvW[i], -1, &a[0], n, nullptr, nullptr);
    args.push_back(a);
  }
  LocalFree(argvW);
  int ac = (int)args.size();
  std::vector<char*> av; av.push_back(args[0].data());
  for (int i = 1; i < ac; ++i) av.push_back(args[i].data());

  // Watchdog mode: zero-overhead monitor that re-opens quicksearch.exe if a
  // third-party process forcibly closes it without SignalCleanExit().
  std::string wdPidStr = GetArg(ac, av.data(), "--watchdog", "");
  if (!wdPidStr.empty()) {
    DWORD parentPid = (DWORD)atoi(wdPidStr.c_str());
    if (parentPid > 0) {
      HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
      if (hParent) {
        char evName[64];
        snprintf(evName, sizeof(evName), "Local\\VincenzoCleanExit_%lu", (unsigned long)parentPid);
        HANDLE hClean = OpenEventA(SYNCHRONIZE, FALSE, evName);
        if (hClean) {
          HANDLE hs[2] = { hClean, hParent };
          DWORD w = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
          CloseHandle(hClean);
          CloseHandle(hParent);
          if (w == WAIT_OBJECT_0 + 1) {
            Sleep(350);
            wchar_t exePath[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exePath, MAX_PATH);
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            if (CreateProcessW(exePath, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
              CloseHandle(pi.hThread);
              CloseHandle(pi.hProcess);
            }
          }
        } else {
          CloseHandle(hParent);
        }
      }
    }
    return 0;
  }

  router::SyncCapsLock();

  char base[MAX_PATH];
  if (SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, base) != S_OK)
    snprintf(base, sizeof(base), "C:\\Temp");
  g_dataDir = std::string(base) + "\\QuickSearch";
  EnsureDir(g_dataDir);

  std::string argUrl  = GetArg(ac, av.data(), "--url", "");
  std::string argSite = GetArg(ac, av.data(), "--site", "");

  if (!argSite.empty()) {
    for (size_t i = 0; i < g_sites.size(); ++i) {
      std::string sname = ToUtf8(g_sites[i].name.c_str());
      if (_stricmp(sname.c_str(), argSite.c_str()) == 0) {
        g_activeSite = (int)i;
        break;
      }
    }
  }

  if (!argUrl.empty()) {
    bool matched = false;
    for (size_t i = 0; i < g_sites.size(); ++i) {
      if (argUrl.find(g_sites[i].defaultUrl) != std::string::npos ||
          g_sites[i].defaultUrl.find(argUrl) != std::string::npos) {
        g_activeSite = (int)i;
        g_sites[i].currentUrl = argUrl;
        matched = true;
        break;
      }
    }
    if (!matched) {
      g_sites.push_back({ L"Custom", argUrl, argUrl, RGB(180, 180, 180), 0 });
      g_activeSite = (int)g_sites.size() - 1;
    }
  }
  InitSiteTabs();
  g_url = g_sites[g_activeSite].currentUrl.empty() ? g_sites[g_activeSite].defaultUrl : g_sites[g_activeSite].currentUrl;
  g_topmost    = !HasArg(ac, av.data(), "--notopmost");
  g_startHidden = HasArg(ac, av.data(), "--hidden");
  g_x = atoi(GetArg(ac, av.data(), "--x", "0").c_str());
  g_y = atoi(GetArg(ac, av.data(), "--y", "0").c_str());
  g_w = atoi(GetArg(ac, av.data(), "--w", "1280").c_str());
  g_h = atoi(GetArg(ac, av.data(), "--h", "900").c_str());

  bool hasCustomGeom = HasArg(ac, av.data(), "--x") || HasArg(ac, av.data(), "--y") ||
                       HasArg(ac, av.data(), "--w") || HasArg(ac, av.data(), "--h");
  if (!hasCustomGeom) {
    LoadSavedGeometry(g_x, g_y, g_w, g_h);
  }

  // Clamp persisted/handoff geometry to the current screen. A stale --x from
  // an earlier session (e.g. x=320 on a 1360-wide screen with w=1280) pushed
  // the entire sidebar off the right edge — that is why screenshot drags
  // produced zero [thumb] logs and no visible drag image.
  {
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    if (g_w > scrW) g_w = scrW;
    if (g_h > scrH) g_h = scrH;
    if (g_w < 400) g_w = 400;
    if (g_h < 300) g_h = 300;
    if (g_x < 0) g_x = 0;
    if (g_y < 0) g_y = 0;
    if (g_x + g_w > scrW) g_x = scrW - g_w;
    if (g_y + g_h > scrH) g_y = scrH - g_h;
    Log("geometry: x=%d y=%d w=%d h=%d (screen %dx%d)", g_x, g_y, g_w, g_h,
        scrW, scrH);
  }

  std::string handoffEvent = GetArg(ac, av.data(), "--handoff-event", "");
  bool handoffWait = HasArg(ac, av.data(), "--handoff-wait");
  DWORD handoffParent = (DWORD)atoi(GetArg(ac, av.data(), "--handoff-parent", "0").c_str());

  // Single-instance: a fresh launch kills any leftover previous instances
  // (stale overlay after the target closed causes cache-lock + ghost-hook
  // issues). Handoff children carry --handoff-event and are exempt, otherwise
  // the parent would die mid-handoff.
  if (handoffEvent.empty()) {
    HWND existingWnd = FindWindowA("QuickSearchWnd", kAppName);
    if (existingWnd) {
      Log("single-instance: existing window %p found — activating and exiting new instance", existingWnd);
      ShowWindow(existingWnd, SW_SHOW);
      SetWindowPos(existingWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      return 0;
    }
    DWORD self = GetCurrentProcessId();
    wchar_t selfName[MAX_PATH] = {};
    {
      HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, self);
      if (h) {
        DWORD len = MAX_PATH;
        wchar_t path[MAX_PATH] = {};
        if (QueryFullProcessImageNameW(h, 0, path, &len)) {
          const wchar_t* n = wcsrchr(path, L'\\');
          wcscpy_s(selfName, n ? n + 1 : path);
        }
        CloseHandle(h);
      }
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE && selfName[0]) {
      PROCESSENTRY32W pe = { sizeof(pe) };
      if (Process32FirstW(snap, &pe)) do {
        if (pe.th32ProcessID != self &&
            (_wcsicmp(pe.szExeFile, selfName) == 0 ||
             _wcsicmp(pe.szExeFile, L"qshelper.exe") == 0)) {
          HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
          if (h) {
            TerminateProcess(h, 0);
            CloseHandle(h);
            Log("single-instance: killed stale %S pid=%lu", pe.szExeFile,
                (unsigned long)pe.th32ProcessID);
          }
        }
      } while (Process32NextW(snap, &pe));
      CloseHandle(snap);
      Sleep(800);   // let the kills land + CEF cache lock release
    }
  }


  g_sb.Init(g_dataDir);
  if (!HasArg(ac, av.data(), "--offline") && handoffEvent.empty()) {
    authui::AuthResult ar = authui::ShowAuthDialog(hInst, &g_sb);
    if (ar == authui::AUTH_CANCELLED) return 0;
    if (ar == authui::AUTH_SIGNED_IN && g_sb.IsSignedIn()) {
      std::string uid = g_sb.GetSession().userId;
      std::string lastUidPath = g_dataDir + "\\last_user_id.txt";
      std::string prevUid = sb::ReadFileStr(lastUidPath);
      if (!prevUid.empty() && prevUid != uid) {
        g_accountSwitched = true;
        Log("[auth] switched account from %s to %s", prevUid.c_str(), uid.c_str());
      }
      sb::WriteFileStr(lastUidPath, uid);
      Log("[auth] signed in as %s", g_sb.GetSession().email.c_str());
    }
  }

  Log("QuickSearch starting: %s (topmost=%d hidden=%d)", g_url.c_str(),
      (int)g_topmost, (int)g_startHidden);

  if (handoffEvent.empty()) {
    char evName[64];
    snprintf(evName, sizeof(evName), "Local\\VincenzoCleanExit_%lu", (unsigned long)GetCurrentProcessId());
    g_cleanExitEvent = CreateEventA(nullptr, TRUE, FALSE, evName);
    if (g_cleanExitEvent) {
      wchar_t exePath[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, exePath, MAX_PATH);
      wchar_t cmdLine[MAX_PATH + 64] = {};
      swprintf_s(cmdLine, L"\"%s\" --watchdog %lu", exePath, (unsigned long)GetCurrentProcessId());
      STARTUPINFOW si = { sizeof(si) };
      PROCESS_INFORMATION pi = {};
      if (CreateProcessW(exePath, cmdLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
      }
    }
  }

  if (!handoffEvent.empty()) handoff::Join(handoffEvent.c_str(), handoffParent, handoffWait);

  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(hr)) { Log("CoInitializeEx failed 0x%08lx", hr); return 1; }

  WNDCLASSEXA wc = {};
  wc.cbSize        = sizeof(wc);
  wc.style         = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc   = WndProc;
  wc.hInstance     = hInst;
  wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
  wc.lpszClassName = "QuickSearchWnd";
  RegisterClassExA(&wc);

  DWORD exStyle = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
                  WS_EX_LAYERED;
  if (g_topmost) exStyle |= WS_EX_TOPMOST;
  if (g_x == 0 && g_y == 0) {
    g_x = (GetSystemMetrics(SM_CXSCREEN) - g_w) / 2;
    g_y = (GetSystemMetrics(SM_CYSCREEN) - g_h) / 2;
  }
  g_hwnd = CreateWindowExA(exStyle, wc.lpszClassName, kAppName,
                           WS_POPUP | WS_CLIPCHILDREN, g_x, g_y, g_w, g_h,
                           nullptr, nullptr, hInst, nullptr);
  if (!g_hwnd) { Log("CreateWindow failed %lu", GetLastError()); return 1; }

  // Keep the overlay out of OTHER apps' screen captures (SEB monitoring,
  // recorders, snipping tools) while it stays fully visible on the real
  // screen. Win10 2004+; harmless if unsupported.
  if (SetWindowDisplayAffinity(g_hwnd, WDA_EXCLUDEFROMCAPTURE))
    Log("display-affinity: excluded from capture");
  else
    Log("display-affinity: not supported (%lu)", GetLastError());

  ghost::Create();
  cursor::Create();

  EnsureGdiPlus();

  if (!InitCef()) {
    MessageBoxA(nullptr,
      "CEF failed to initialize (see overlay.log / cef.log in\n"
      "%LOCALAPPDATA%\\QuickSearch).",
      "QuickSearch", MB_ICONERROR);
    return 1;
  }

  ShowWindow(g_hwnd, g_startHidden ? SW_HIDE : nCmdShow);
  SetVisible(!g_startHidden);

  if (!router::Start()) Log("router failed to start — overlay input disabled");
  g_hooksUp = true;
  g_routing = !g_startHidden;
  router::UpdateBounds();
  SetTimer(g_hwnd, kPumpTimerId, 50, nullptr);   // safety pump
  host::Tick();   // attach now if SEB is already running
  handoff::SignalReady();
  ComposeAndPresent();   // header/sidebar backdrop before first page paint

  // Message loop with z-order / desktop handoff ticks.
  // CEF's external pump is driven by OnScheduleMessagePumpWork -> timer/msg.
  // Cursor model: the native cursor stays VISIBLE and moves over the overlay
  // normally; the fake cursor window is never shown (invisible). No
  // ShowCursor games — a globally hidden native cursor was the earlier bug.
  MSG msg;
  while (GetMessage(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessage(&msg);
    static DWORD lastHost = 0, lastTop = 0, lastWatch = 0, lastSync = 0;
    DWORD now = GetTickCount();
    if (now - lastHost >= 1000) { lastHost = now;  host::Tick(); }
    if (now - lastSync >= 120000) {
      lastSync = now;
      if (g_sb.IsSignedIn()) cookiesync::UploadCookies(false);
    }
    if (now - lastTop >= 30) {
      lastTop = now;
      host::EnsureTopmost();
      ghost::Raise();          // keep the drag ghost above the overlay
      host::ConsumeZDirty();   // + instantly when SEB reorders itself
    }
    if (now - lastWatch >= 50)  { lastWatch = now; handoff::Watch(); }
    if (g_isMiniCircle.load() && g_miniHover && !g_miniDragging) {
      POINT pt;
      if (GetCursorPos(&pt)) {
        RECT rc;
        GetWindowRect(g_hwnd, &rc);
        int cx = (rc.left + rc.right) / 2;
        int cy = (rc.top + rc.bottom) / 2;
        int r = kMiniSize / 2;
        int dx = pt.x - cx, dy = pt.y - cy;
        if (dx * dx + dy * dy > r * r) {
          g_miniHover = false;
          ComposeMiniCircle();
          SetCursor(LoadCursor(nullptr, IDC_ARROW));
        }
      }
    }
    if (g_hooksUp && g_routing) router::UpdateBounds();
  }

  // Note: no CefShutdown() — exiting the browser process tears the subprocess
  // tree down automatically (channel loss) and avoids pump teardown hangs.
  host::Shutdown();
  CoUninitialize();
  return 0;
}
