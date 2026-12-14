#pragma once
// ============================================================================
//  vault_ui.h — Zero-knowledge Win32 Password Vault dialog for Vincenzo
// ============================================================================
#include <windows.h>
#include <functional>
#include <string>
#include <vector>
#include "supabase_client.h"

namespace vaultui {

struct VaultDlgState {
  sb::Client* sb = nullptr;
  std::string currentOrigin;
  std::function<void(const std::string&, const std::string&)> onFill;
  std::vector<sb::Client::VaultEntry> entries;
  std::string masterPass;
  HWND hwnd = nullptr;
  HWND hMaster = nullptr;
  HWND hUnlock = nullptr;
  HWND hList = nullptr;
  HWND hSite = nullptr;
  HWND hUser = nullptr;
  HWND hPass = nullptr;
  HWND hStatus = nullptr;
  HFONT hFont = nullptr;
  bool done = false;
};

inline std::string GetEditUtf8(HWND h) {
  int len = GetWindowTextLengthW(h);
  if (len <= 0) return "";
  std::wstring w((size_t)len + 1, L'\0');
  GetWindowTextW(h, &w[0], len + 1);
  w.resize((size_t)len);
  return sb::WideToUtf8(w);
}

inline void SetStatus(VaultDlgState* st, const std::string& msg) {
  SetWindowTextW(st->hStatus, sb::Utf8ToWide(msg).c_str());
}

inline void RefreshList(VaultDlgState* st) {
  SendMessageW(st->hList, LB_RESETCONTENT, 0, 0);
  for (const auto& e : st->entries) {
    std::wstring line = sb::Utf8ToWide(e.siteOrigin + "  —  " + e.username);
    SendMessageW(st->hList, LB_ADDSTRING, 0, (LPARAM)line.c_str());
  }
}

inline void CopyUtf8ToClipboard(HWND owner, const std::string& s) {
  std::wstring w = sb::Utf8ToWide(s);
  if (!OpenClipboard(owner)) return;
  EmptyClipboard();
  size_t bytes = (w.size() + 1) * sizeof(wchar_t);
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (hMem) {
    void* p = GlobalLock(hMem);
    if (p) { memcpy(p, w.c_str(), bytes); GlobalUnlock(hMem); }
    SetClipboardData(CF_UNICODETEXT, hMem);
  }
  CloseClipboard();
}

inline LRESULT CALLBACK VaultWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  auto* st = reinterpret_cast<VaultDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_CREATE: {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
      st = reinterpret_cast<VaultDlgState*>(cs->lpCreateParams);
      st->hwnd = hwnd;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);

      st->hFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

      auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, DWORD ex, int x, int y, int w, int h, int id) {
        HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd, (HMENU)(INT_PTR)id, cs->hInstance, nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)st->hFont, TRUE);
        return c;
      };

      mk(L"STATIC", L"Master Password:", 0, 0, 14, 14, 110, 20, 0);
      st->hMaster = mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD, WS_EX_CLIENTEDGE, 128, 12, 230, 24, 101);
      st->hUnlock = mk(L"BUTTON", L"Unlock", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 366, 11, 88, 26, 102);

      st->hList = mk(L"LISTBOX", L"", WS_TABSTOP | LBS_NOTIFY | WS_VSCROLL, WS_EX_CLIENTEDGE, 14, 46, 440, 130, 103);

      mk(L"BUTTON", L"Fill Selected", WS_TABSTOP, 0, 14, 182, 104, 28, 104);
      mk(L"BUTTON", L"Copy Password", WS_TABSTOP, 0, 124, 182, 110, 28, 105);
      mk(L"BUTTON", L"Delete", WS_TABSTOP, 0, 240, 182, 80, 28, 106);

      mk(L"STATIC", L"Site:", 0, 0, 14, 224, 70, 20, 0);
      st->hSite = mk(L"EDIT", sb::Utf8ToWide(st->currentOrigin).c_str(), WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 90, 222, 364, 24, 107);
      mk(L"STATIC", L"Username:", 0, 0, 14, 254, 70, 20, 0);
      st->hUser = mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 90, 252, 364, 24, 108);
      mk(L"STATIC", L"Password:", 0, 0, 14, 284, 70, 20, 0);
      st->hPass = mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD, WS_EX_CLIENTEDGE, 90, 282, 270, 24, 109);
      mk(L"BUTTON", L"Save Entry", WS_TABSTOP, 0, 366, 281, 88, 26, 110);

      st->hStatus = mk(L"STATIC", L"Enter your master password and click Unlock.", 0, 0, 14, 318, 440, 22, 111);
      SetFocus(st->hMaster);
      return 0;
    }
    case WM_COMMAND: {
      if (!st) break;
      int id = LOWORD(wParam);
      if (id == 102) { // Unlock
        std::string mp = GetEditUtf8(st->hMaster);
        if (mp.empty()) { SetStatus(st, "Enter a master password first."); return 0; }
        std::string err;
        if (st->sb->LoadVaultEntries(mp, st->entries, err)) {
          if (!st->masterPass.empty()) SecureZeroMemory(&st->masterPass[0], st->masterPass.size());
          st->masterPass = mp;
          RefreshList(st);
          SetStatus(st, "Unlocked " + std::to_string(st->entries.size()) + " entry(s).");
        } else {
          SetStatus(st, "Unlock failed: " + err);
        }
        SecureZeroMemory(&mp[0], mp.size());
      } else if (id == 110) { // Save Entry
        std::string mp = st->masterPass.empty() ? GetEditUtf8(st->hMaster) : st->masterPass;
        std::string site = GetEditUtf8(st->hSite);
        std::string user = GetEditUtf8(st->hUser);
        std::string pass = GetEditUtf8(st->hPass);
        std::string err;
        if (st->sb->SaveVaultEntry(mp, site, user, pass, err)) {
          if (!st->masterPass.empty()) SecureZeroMemory(&st->masterPass[0], st->masterPass.size());
          st->masterPass = mp;
          SetWindowTextW(st->hPass, L"");
          st->sb->LoadVaultEntries(st->masterPass, st->entries, err);
          RefreshList(st);
          SetStatus(st, "Saved encrypted entry to Supabase.");
        } else {
          SetStatus(st, "Save failed: " + err);
        }
        if (!mp.empty()) SecureZeroMemory(&mp[0], mp.size());
        if (!pass.empty()) SecureZeroMemory(&pass[0], pass.size());
      } else if (id == 104 || (id == 103 && HIWORD(wParam) == LBN_DBLCLK)) { // Fill Selected
        int sel = (int)SendMessageW(st->hList, LB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < (int)st->entries.size()) {
          if (st->onFill) st->onFill(st->entries[sel].username, st->entries[sel].password);
          st->done = true;
          DestroyWindow(hwnd);
        } else {
          SetStatus(st, "Select an entry first.");
        }
      } else if (id == 105) { // Copy Password
        int sel = (int)SendMessageW(st->hList, LB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < (int)st->entries.size()) {
          CopyUtf8ToClipboard(hwnd, st->entries[sel].password);
          SetStatus(st, "Password copied to clipboard.");
        }
      } else if (id == 106) { // Delete
        int sel = (int)SendMessageW(st->hList, LB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < (int)st->entries.size()) {
          std::string err;
          if (st->sb->DeleteVaultEntry(st->entries[sel].id, err)) {
            st->entries.erase(st->entries.begin() + sel);
            RefreshList(st);
            SetStatus(st, "Entry deleted.");
          } else {
            SetStatus(st, "Delete failed: " + err);
          }
        }
      }
      return 0;
    }
    case WM_CLOSE:
      if (st) st->done = true;
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      if (st) {
        if (st->hFont) DeleteObject(st->hFont);
        if (!st->masterPass.empty()) SecureZeroMemory(&st->masterPass[0], st->masterPass.size());
        for (auto& e : st->entries) {
          if (!e.password.empty()) SecureZeroMemory(&e.password[0], e.password.size());
        }
        st->done = true;
      }
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

inline void ShowVaultDialog(HINSTANCE hInst, HWND hParent, sb::Client* sb,
                            const std::string& currentOrigin,
                            std::function<void(const std::string&, const std::string&)> onFill) {
  static bool reg = false;
  const wchar_t* kCls = L"VincenzoVaultDlgClass";
  if (!reg) {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = VaultWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);
    reg = true;
  }

  VaultDlgState st;
  st.sb = sb;
  st.currentOrigin = currentOrigin;
  st.onFill = std::move(onFill);

  RECT rc{ 0, 0, 470, 352 };
  DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
  AdjustWindowRect(&rc, style, FALSE);

  HWND dlg = CreateWindowExW(WS_EX_TOPMOST | WS_EX_CONTROLPARENT, kCls, L"Vincenzo Password Vault",
                             style, CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                             hParent, nullptr, hInst, &st);
  if (!dlg) return;
  ShowWindow(dlg, SW_SHOW);
  UpdateWindow(dlg);

  MSG m{};
  while (!st.done && GetMessageW(&m, nullptr, 0, 0)) {
    if (m.message == WM_KEYDOWN && m.wParam == VK_ESCAPE) {
      PostMessageW(dlg, WM_CLOSE, 0, 0);
      continue;
    }
    if (!IsDialogMessageW(dlg, &m)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
  }
}

} // namespace vaultui
