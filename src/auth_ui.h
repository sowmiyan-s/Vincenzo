#pragma once
// ============================================================================
//  auth_ui.h — Pure GDI+ Curved Obsidian/Crimson "VINCENZO" Auth UI
//  Zero BS_OWNERDRAW/STATIC artifacts; seamless glassy buttons over skull art.
//  Exception-free (/GR- /D_HAS_EXCEPTIONS=0) C++20.
// ============================================================================

#include <Windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>
#include <thread>
#include "supabase_client.h"
#include "auth_bg_data.h"

#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

#pragma comment(lib, "gdiplus.lib")

namespace authui {

enum AuthResult {
  AUTH_CANCELLED = 0,
  AUTH_SIGNED_IN = 1,
  AUTH_OFFLINE   = 2
};

enum {
  ID_EDIT_EMAIL   = 1003,
  ID_EDIT_PASS    = 1004,
  ID_ANIM_TIMER   = 1012,
  WM_AUTH_DONE    = WM_APP + 42
};

enum HitZone {
  HZ_NONE     = 0,
  HZ_CLOSE    = 1,
  HZ_TAB_IN   = 2,
  HZ_TAB_UP   = 3,
  HZ_SUBMIT   = 4,
  HZ_CONTINUE = 5,
  HZ_SWITCH   = 6,
  HZ_SECRET   = 7,
  HZ_FORGOT   = 8
};

struct AuthDlgState {
  sb::Client* client = nullptr;
  HINSTANCE hInst = nullptr;
  HWND hwnd = nullptr;
  HWND hEmail = nullptr;
  HWND hPass = nullptr;

  HFONT hFontTitle = nullptr;
  HFONT hFontSub = nullptr;
  HFONT hFontNorm = nullptr;
  HFONT hFontBold = nullptr;
  HFONT hFontSmall = nullptr;
  WNDPROC origEmailProc = nullptr;
  WNDPROC origPassProc = nullptr;

  HBRUSH hEditBrush = nullptr;
  Gdiplus::Bitmap* bgImg = nullptr;
  IStream* bgStream = nullptr;

  bool isSignUp = false;
  bool hasSavedSession = false;
  bool busy = false;
  int focusedEdit = 0; // 1 = email, 2 = pass
  int shimmerTick = 0;
  HitZone hoverZone = HZ_NONE;
  HitZone pressZone = HZ_NONE;
  AuthResult result = AUTH_CANCELLED;
  std::string statusMsg;
  bool statusIsError = false;
};

struct AuthWorkerResult {
  bool ok = false;
  bool isSignUp = false;
  bool needsConfirm = false;
  std::string err;
};

static std::wstring GetWindowTextWStr(HWND h) {
  int len = GetWindowTextLengthW(h);
  if (len <= 0) return L"";
  std::wstring s((size_t)len + 1, L'\0');
  GetWindowTextW(h, &s[0], len + 1);
  s.resize((size_t)len);
  return s;
}

static void FillRoundRect(Gdiplus::Graphics& g, float x, float y, float w, float h,
                          float r, Gdiplus::Color fill, Gdiplus::Color border, float penW = 1.0f) {
  Gdiplus::GraphicsPath path;
  float d = r * 2.0f;
  path.AddArc(x, y, d, d, 180, 90);
  path.AddArc(x + w - d, y, d, d, 270, 90);
  path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
  path.AddArc(x, y + h - d, d, d, 90, 90);
  path.CloseFigure();

  Gdiplus::SolidBrush br(fill);
  g.FillPath(&br, &path);
  if (penW > 0.0f) {
    Gdiplus::Pen pn(border, penW);
    g.DrawPath(&pn, &path);
  }
}

static HitZone HitTestAuth(AuthDlgState* st, int x, int y) {
  if (x >= 376 && x <= 406 && y >= 16 && y <= 46) return HZ_CLOSE;
  if (x >= 186 && x <= 234 && y >= 344 && y <= 360) return HZ_SECRET;
  if (!st) return HZ_NONE;

  if (st->hasSavedSession) {
    if (x >= 34 && x <= 386 && y >= 134 && y <= 180) return HZ_CONTINUE;
    if (x >= 34 && x <= 386 && y >= 194 && y <= 232) return HZ_SWITCH;
  } else {
    if (x >= 34 && x <= 208 && y >= 76 && y <= 110) return HZ_TAB_IN;
    if (x >= 212 && x <= 386 && y >= 76 && y <= 110) return HZ_TAB_UP;
    if (x >= 34 && x <= 386 && y >= 252 && y <= 294) return HZ_SUBMIT;
  }
  if (!st->hasSavedSession && !st->isSignUp && x >= 270 && x <= 386 && y >= 234 && y <= 252) return HZ_FORGOT;
  return HZ_NONE;
}

static void UpdateAuthModeUI(AuthDlgState* st) {
  int formCmd = st->hasSavedSession ? SW_HIDE : SW_SHOW;
  ShowWindow(st->hEmail, formCmd);
  ShowWindow(st->hPass, formCmd);
  InvalidateRect(st->hwnd, nullptr, FALSE);
}

static void TriggerSubmit(AuthDlgState* st) {
  if (!st || st->busy) return;
  std::string email = sb::WideToUtf8(GetWindowTextWStr(st->hEmail));
  std::string pass  = sb::WideToUtf8(GetWindowTextWStr(st->hPass));

  if (!st->client->IsConfigured()) {
    st->statusIsError = true;
    st->statusMsg = "Backend not configured in this build.";
    InvalidateRect(st->hwnd, nullptr, FALSE);
    return;
  }
  bool isLoginId = !st->isSignUp && email.size() >= 4 &&
                   (_strnicmp(email.c_str(), "VIN-", 4) == 0);
  if (email.empty() || (!isLoginId && pass.size() < 6)) {
    st->statusIsError = true;
    st->statusMsg = email.empty() ? "Please enter your email or Login ID." : "Password must be at least 6 characters.";
    InvalidateRect(st->hwnd, nullptr, FALSE);
    return;
  }

  st->busy = true;
  st->statusIsError = false;
  st->statusMsg = st->isSignUp ? "Creating account..." : "Authenticating...";
  InvalidateRect(st->hwnd, nullptr, FALSE);

  sb::Client* client = st->client;
  bool signUp = st->isSignUp;
  HWND hTarget = st->hwnd;
  std::thread([client, email, pass, signUp, isLoginId, hTarget]() {
    AuthWorkerResult* wr = new AuthWorkerResult();
    wr->isSignUp = signUp;
    if (signUp) {
      wr->ok = client->SignUp(email, pass, wr->err, wr->needsConfirm);
    } else {
      wr->ok = isLoginId ? client->SignInWithLoginId(email, wr->err)
                         : client->SignIn(email, pass, wr->err);
    }
    PostMessageW(hTarget, WM_AUTH_DONE, 0, (LPARAM)wr);
  }).detach();
}

static void TriggerForgotPassword(AuthDlgState* st) {
  if (!st || st->busy) return;
  std::string email = sb::WideToUtf8(GetWindowTextWStr(st->hEmail));
  if (email.empty() || email.find('@') == std::string::npos) {
    st->statusIsError = true;
    st->statusMsg = "Enter your email above to reset password.";
    InvalidateRect(st->hwnd, nullptr, FALSE);
    return;
  }
  st->busy = true;
  st->statusIsError = false;
  st->statusMsg = "Sending reset link...";
  InvalidateRect(st->hwnd, nullptr, FALSE);

  sb::Client* client = st->client;
  HWND hTarget = st->hwnd;
  std::thread([client, email, hTarget]() {
    std::string err;
    bool ok = client->SendPasswordReset(email, err);
    AuthWorkerResult* wr = new AuthWorkerResult();
    wr->ok = ok;
    wr->err = ok ? "" : err;
    if (ok) {
      // Reuse WM_AUTH_DONE? No, just update status via message or set directly? Let's use WM_AUTH_DONE with a flag?
    }
    delete wr;
    // Simpler: post WM_USER+202 or just show MessageBoxW? Let's use PostMessageW with WM_APP+1
    PostMessageW(hTarget, WM_APP + 1, ok ? 1 : 0, (LPARAM)new std::string(ok ? "Reset link sent to your email." : err));
  }).detach();
}

static void TriggerContinue(AuthDlgState* st) {
  if (!st || st->busy) return;
  st->busy = true;
  st->statusIsError = false;
  st->statusMsg = "Restoring session...";
  InvalidateRect(st->hwnd, nullptr, FALSE);

  sb::Client* client = st->client;
  HWND hTarget = st->hwnd;
  std::thread([client, hTarget]() {
    AuthWorkerResult* wr = new AuthWorkerResult();
    wr->ok = client->RefreshSession(wr->err);
    PostMessageW(hTarget, WM_AUTH_DONE, 0, (LPARAM)wr);
  }).detach();
}

static LRESULT CALLBACK EditPlaceholderProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  AuthDlgState* st = (AuthDlgState*)GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA);
  bool isEmail = (st && hwnd == st->hEmail);
  WNDPROC orig = st ? (isEmail ? st->origEmailProc : st->origPassProc) : nullptr;
  LRESULT res = orig ? CallWindowProcW(orig, hwnd, msg, wParam, lParam)
                     : DefWindowProcW(hwnd, msg, wParam, lParam);

  if (msg == WM_PAINT && st && GetWindowTextLengthW(hwnd) == 0) {
    HDC hdc = GetDC(hwnd);
    if (hdc) {
      RECT rc;
      GetClientRect(hwnd, &rc);
      SetBkMode(hdc, TRANSPARENT);
      SetTextColor(hdc, RGB(0x64, 0x74, 0x8B));
      HFONT oldF = (HFONT)SelectObject(hdc, st->hFontNorm);
      DrawTextW(hdc, isEmail ? L"Email or Login ID" : L"Password", -1, &rc,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE);
      SelectObject(hdc, oldF);
      ReleaseDC(hwnd, hdc);
    }
  }
  return res;
}

static LRESULT CALLBACK AuthWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  AuthDlgState* st = (AuthDlgState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

  switch (msg) {
    case WM_CREATE: {
      CREATESTRUCTW* cs = (CREATESTRUCTW*)lParam;
      st = (AuthDlgState*)cs->lpCreateParams;
      st->hwnd = hwnd;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);

      HRGN rgn = CreateRoundRectRgn(0, 0, cs->cx + 1, cs->cy + 1, 24, 24);
      SetWindowRgn(hwnd, rgn, TRUE);

      st->hEditBrush = CreateSolidBrush(RGB(0x0E, 0x0E, 0x14));

      st->hFontTitle = CreateFontW(-23, 0, 0, 0, FW_HEAVY, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
      st->hFontSub = CreateFontW(-10, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
      st->hFontBold = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
      st->hFontNorm = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
      st->hFontSmall = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

      HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, kAuthBgLen);
      if (hMem) {
        void* pMem = GlobalLock(hMem);
        if (pMem) {
          memcpy(pMem, kAuthBgData, kAuthBgLen);
          GlobalUnlock(hMem);
          if (SUCCEEDED(CreateStreamOnHGlobal(hMem, TRUE, &st->bgStream)) && st->bgStream) {
            st->bgImg = Gdiplus::Bitmap::FromStream(st->bgStream);
          } else {
            GlobalFree(hMem);
          }
        } else {
          GlobalFree(hMem);
        }
      }

      // Borderless EDIT controls (only child windows) with subclassed placeholders
      st->hEmail = CreateWindowExW(0, L"EDIT", L"",
                                   WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
                                   48, 147, 324, 20, hwnd, (HMENU)ID_EDIT_EMAIL, st->hInst, nullptr);
      SendMessageW(st->hEmail, WM_SETFONT, (WPARAM)st->hFontNorm, TRUE);
      st->origEmailProc = (WNDPROC)SetWindowLongPtrW(st->hEmail, GWLP_WNDPROC, (LONG_PTR)EditPlaceholderProc);

      st->hPass = CreateWindowExW(0, L"EDIT", L"",
                                  WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
                                  48, 201, 324, 20, hwnd, (HMENU)ID_EDIT_PASS, st->hInst, nullptr);
      SendMessageW(st->hPass, WM_SETFONT, (WPARAM)st->hFontNorm, TRUE);
      st->origPassProc = (WNDPROC)SetWindowLongPtrW(st->hPass, GWLP_WNDPROC, (LONG_PTR)EditPlaceholderProc);

      st->hasSavedSession = st->client->IsSignedIn();
      if (!st->client->IsConfigured()) {
        st->statusMsg = "Backend not configured in this build.";
        st->statusIsError = true;
      }

      UpdateAuthModeUI(st);
      SetTimer(hwnd, ID_ANIM_TIMER, 35, nullptr);
      if (!st->hasSavedSession) SetFocus(st->hEmail);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;

    case WM_TIMER: {
      if (wParam == ID_ANIM_TIMER && st) {
        st->shimmerTick = (st->shimmerTick + 7) % 720;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      break;
    }

    case WM_NCHITTEST: {
      LRESULT hit = DefWindowProcW(hwnd, msg, wParam, lParam);
      if (hit == HTCLIENT && st) {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
        ScreenToClient(hwnd, &pt);
        if (pt.y < 60 && HitTestAuth(st, pt.x, pt.y) == HZ_NONE) return HTCAPTION;
      }
      return hit;
    }

    case WM_MOUSEMOVE: {
      if (!st) break;
      int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
      HitZone hz = HitTestAuth(st, x, y);
      if (hz != st->hoverZone) {
        st->hoverZone = hz;
        SetCursor(LoadCursor(nullptr, hz != HZ_NONE ? IDC_HAND : IDC_ARROW));
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    }

    case WM_LBUTTONDOWN: {
      if (!st) break;
      int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
      HitZone hz = HitTestAuth(st, x, y);
      if (hz != HZ_NONE) {
        st->pressZone = hz;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      if (!st->hasSavedSession && x >= 34 && x <= 386) {
        if (y >= 138 && y <= 176) { SetFocus(st->hEmail); return 0; }
        if (y >= 192 && y <= 230) { SetFocus(st->hPass); return 0; }
      }
      return 0;
    }

    case WM_LBUTTONUP: {
      if (!st) break;
      if (GetCapture() == hwnd) ReleaseCapture();
      int x = (short)LOWORD(lParam), y = (short)HIWORD(lParam);
      HitZone released = HitTestAuth(st, x, y);
      HitZone pressed = st->pressZone;
      st->pressZone = HZ_NONE;
      InvalidateRect(hwnd, nullptr, FALSE);

      if (pressed != HZ_NONE && released == pressed) {
        switch (released) {
          case HZ_CLOSE:
            st->result = AUTH_CANCELLED;
            DestroyWindow(hwnd);
            return 0;
          case HZ_SECRET:
            st->result = AUTH_OFFLINE;
            DestroyWindow(hwnd);
            return 0;
          case HZ_TAB_IN:
            if (!st->busy) { st->isSignUp = false; UpdateAuthModeUI(st); }
            return 0;
          case HZ_TAB_UP:
            if (!st->busy) { st->isSignUp = true; UpdateAuthModeUI(st); }
            return 0;
          case HZ_SUBMIT:
            TriggerSubmit(st);
            return 0;
          case HZ_FORGOT:
            TriggerForgotPassword(st);
            return 0;
          case HZ_CONTINUE:
            TriggerContinue(st);
            return 0;
          case HZ_SWITCH:
            if (!st->busy) {
              st->client->SignOut();
              st->hasSavedSession = false;
              st->statusMsg.clear();
              UpdateAuthModeUI(st);
              SetFocus(st->hEmail);
            }
            return 0;
          default: break;
        }
      }
      return 0;
    }

    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      RECT rc;
      GetClientRect(hwnd, &rc);

      HDC memDC = CreateCompatibleDC(hdc);
      HBITMAP memBmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
      HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

      Gdiplus::Graphics g(memDC);
      g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

      // 1. Skull background image
      Gdiplus::SolidBrush bgBr(Gdiplus::Color(255, 6, 6, 9));
      g.FillRectangle(&bgBr, 0, 0, rc.right, rc.bottom);
      if (st && st->bgImg && st->bgImg->GetLastStatus() == Gdiplus::Ok) {
        g.DrawImage(st->bgImg, 0, 0, rc.right, rc.bottom);
      }

      // 2. Dark obsidian glass veil (light enough so skull & daggers shine through)
      Gdiplus::SolidBrush veilBr(Gdiplus::Color(80, 5, 5, 8));
      g.FillRectangle(&veilBr, 0, 0, rc.right, rc.bottom);

      // 3. Glossy diagonal shimmer sweep above image
      float sx = (float)(st ? st->shimmerTick : 0) - 220.0f;
      Gdiplus::LinearGradientBrush shimBr(
          Gdiplus::PointF(sx, 0.0f),
          Gdiplus::PointF(sx + 180.0f, 120.0f),
          Gdiplus::Color(0, 255, 255, 255),
          Gdiplus::Color(18, 255, 225, 232));
      Gdiplus::PointF shimPoly[4] = {
        { sx, 0.0f },
        { sx + 170.0f, 0.0f },
        { sx + 40.0f, (float)rc.bottom },
        { sx - 130.0f, (float)rc.bottom }
      };
      g.FillPolygon(&shimBr, shimPoly, 4);

      // 4. Curved outer hairline border
      Gdiplus::GraphicsPath borderPath;
      float bw = (float)rc.right - 2.0f, bh = (float)rc.bottom - 2.0f, r = 22.0f;
      borderPath.AddArc(1.0f, 1.0f, r, r, 180, 90);
      borderPath.AddArc(bw - r, 1.0f, r, r, 270, 90);
      borderPath.AddArc(bw - r, bh - r, r, r, 0, 90);
      borderPath.AddArc(1.0f, bh - r, r, r, 90, 90);
      borderPath.CloseFigure();
      Gdiplus::Pen outerPen(Gdiplus::Color(100, 225, 29, 72), 1.0f);
      g.DrawPath(&outerPen, &borderPath);

      SetBkMode(memDC, TRANSPARENT);

      // Centered VINCENZO title
      SetTextColor(memDC, RGB(0xF8, 0xFA, 0xFC));
      SelectObject(memDC, st->hFontTitle);
      RECT titleRc = { 48, 18, rc.right - 48, 54 };
      DrawTextW(memDC, L"VINCENZO", -1, &titleRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

      // Close 'X' button (seamless, zero border)
      bool closeHov = (st && st->hoverZone == HZ_CLOSE);
      if (closeHov) {
        FillRoundRect(g, 376.0f, 16.0f, 28.0f, 28.0f, 8.0f,
                      Gdiplus::Color(140, 225, 29, 72), Gdiplus::Color(0, 0, 0, 0), 0.0f);
      }
      SetTextColor(memDC, closeHov ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x94, 0xA3, 0xB8));
      SelectObject(memDC, st->hFontBold);
      RECT closeRc = { 376, 16, 404, 44 };
      DrawTextW(memDC, L"\u2715", -1, &closeRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

      if (st && st->hasSavedSession) {
        // CONTINUE AS <email>
        bool cHov = (st->hoverZone == HZ_CONTINUE);
        bool cPrs = (st->pressZone == HZ_CONTINUE);
        Gdiplus::Color cFill = st->busy ? Gdiplus::Color(220, 110, 14, 42)
                                        : (cPrs ? Gdiplus::Color(245, 175, 16, 52)
                                                : (cHov ? Gdiplus::Color(245, 240, 38, 82)
                                                        : Gdiplus::Color(235, 225, 29, 72)));
        FillRoundRect(g, 34.0f, 134.0f, 352.0f, 46.0f, 10.0f,
                      cFill, Gdiplus::Color(160, 251, 113, 133), 0.8f);
        std::wstring contLabel = L"CONTINUE AS " + sb::Utf8ToWide(st->client->GetSession().email);
        SetTextColor(memDC, RGB(0xFF, 0xFF, 0xFF));
        SelectObject(memDC, st->hFontBold);
        RECT contRc = { 44, 134, 376, 180 };
        DrawTextW(memDC, contLabel.c_str(), -1, &contRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // SWITCH ACCOUNT
        bool sHov = (st->hoverZone == HZ_SWITCH);
        bool sPrs = (st->pressZone == HZ_SWITCH);
        FillRoundRect(g, 34.0f, 194.0f, 352.0f, 38.0f, 10.0f,
                      sPrs ? Gdiplus::Color(220, 28, 22, 34)
                           : (sHov ? Gdiplus::Color(210, 24, 20, 30) : Gdiplus::Color(190, 14, 14, 20)),
                      Gdiplus::Color(140, 72, 42, 56), 0.8f);
        SetTextColor(memDC, sHov ? RGB(0xFF, 0xFF, 0xFF) : RGB(0xCB, 0xD5, 0xE1));
        RECT swRc = { 34, 194, 386, 232 };
        DrawTextW(memDC, L"SWITCH ACCOUNT", -1, &swRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      } else {
        // Segmented tab track
        FillRoundRect(g, 30.0f, 72.0f, 360.0f, 42.0f, 10.0f,
                      Gdiplus::Color(185, 10, 10, 15),
                      Gdiplus::Color(110, 56, 28, 40), 0.8f);

        // SIGN IN tab
        bool inAct = !st->isSignUp;
        bool inHov = (st->hoverZone == HZ_TAB_IN);
        if (inAct) {
          FillRoundRect(g, 34.0f, 76.0f, 174.0f, 34.0f, 8.0f,
                        Gdiplus::Color(235, 36, 14, 24),
                        Gdiplus::Color(200, 225, 29, 72), 1.0f);
        } else if (inHov) {
          FillRoundRect(g, 34.0f, 76.0f, 174.0f, 34.0f, 8.0f,
                        Gdiplus::Color(120, 28, 20, 28), Gdiplus::Color(0, 0, 0, 0), 0.0f);
        }
        SetTextColor(memDC, inAct ? RGB(0xFF, 0xFF, 0xFF) : (inHov ? RGB(0xCB, 0xD5, 0xE1) : RGB(0x71, 0x71, 0x8A)));
        SelectObject(memDC, st->hFontBold);
        RECT tabInRc = { 34, 76, 208, 110 };
        DrawTextW(memDC, L"SIGN IN", -1, &tabInRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // SIGN UP tab
        bool upAct = st->isSignUp;
        bool upHov = (st->hoverZone == HZ_TAB_UP);
        if (upAct) {
          FillRoundRect(g, 212.0f, 76.0f, 174.0f, 34.0f, 8.0f,
                        Gdiplus::Color(235, 36, 14, 24),
                        Gdiplus::Color(200, 225, 29, 72), 1.0f);
        } else if (upHov) {
          FillRoundRect(g, 212.0f, 76.0f, 174.0f, 34.0f, 8.0f,
                        Gdiplus::Color(120, 28, 20, 28), Gdiplus::Color(0, 0, 0, 0), 0.0f);
        }
        SetTextColor(memDC, upAct ? RGB(0xFF, 0xFF, 0xFF) : (upHov ? RGB(0xCB, 0xD5, 0xE1) : RGB(0x71, 0x71, 0x8A)));
        RECT tabUpRc = { 212, 76, 386, 110 };
        DrawTextW(memDC, L"SIGN UP", -1, &tabUpRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Email rounded input box (no floating label)
        FillRoundRect(g, 34.0f, 138.0f, 352.0f, 38.0f, 10.0f,
                      Gdiplus::Color(215, 14, 14, 20),
                      st->focusedEdit == 1 ? Gdiplus::Color(255, 225, 29, 72)
                                           : Gdiplus::Color(150, 52, 30, 42),
                      st->focusedEdit == 1 ? 1.4f : 0.8f);

        // Password rounded input box (no floating label)
        FillRoundRect(g, 34.0f, 192.0f, 352.0f, 38.0f, 10.0f,
                      Gdiplus::Color(215, 14, 14, 20),
                      st->focusedEdit == 2 ? Gdiplus::Color(255, 225, 29, 72)
                                           : Gdiplus::Color(150, 52, 30, 42),
                      st->focusedEdit == 2 ? 1.4f : 0.8f);

        if (!st->isSignUp) {
          RECT fRc = {270, 234, 386, 250};
          SetTextColor(memDC, (st->hoverZone == HZ_FORGOT) ? RGB(230, 80, 80) : RGB(150, 150, 158));
          SelectObject(memDC, st->hFontSmall);
          DrawTextW(memDC, L"Forgot password?", -1, &fRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }

        // ENTER / CREATE ACCOUNT button
        bool subHov = (st->hoverZone == HZ_SUBMIT);
        bool subPrs = (st->pressZone == HZ_SUBMIT);
        Gdiplus::Color subFill = st->busy ? Gdiplus::Color(220, 110, 14, 42)
                                          : (subPrs ? Gdiplus::Color(245, 175, 16, 52)
                                                    : (subHov ? Gdiplus::Color(245, 240, 38, 82)
                                                              : Gdiplus::Color(235, 225, 29, 72)));
        FillRoundRect(g, 34.0f, 252.0f, 352.0f, 42.0f, 10.0f,
                      subFill, Gdiplus::Color(140, 244, 63, 94), 0.8f);
        SetTextColor(memDC, RGB(0xFF, 0xFF, 0xFF));
        SelectObject(memDC, st->hFontBold);
        RECT subRc = { 34, 252, 386, 294 };
        DrawTextW(memDC, st->isSignUp ? L"CREATE ACCOUNT" : L"ENTER", -1, &subRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      }

      // Status message (transparent over background)
      if (!st->statusMsg.empty()) {
        SetTextColor(memDC, st->statusIsError ? RGB(0xFB, 0x71, 0x85) : RGB(0x4A, 0xDE, 0x80));
        SelectObject(memDC, st->hFontSmall);
        RECT stRc = { 34, 316, 386, 342 };
        std::wstring wSt = sb::Utf8ToWide(st->statusMsg);
        DrawTextW(memDC, wSt.c_str(), -1, &stRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      }

      // Secret bottom-center red curved-edge line
      bool secHov = (st && st->hoverZone == HZ_SECRET);
      FillRoundRect(g, 191.0f, 350.0f, 38.0f, 4.0f, 2.0f,
                    secHov ? Gdiplus::Color(255, 244, 63, 94) : Gdiplus::Color(200, 225, 29, 72),
                    Gdiplus::Color(0, 0, 0, 0), 0.0f);

      BitBlt(hdc, 0, 0, rc.right, rc.bottom, memDC, 0, 0, SRCCOPY);
      SelectObject(memDC, oldBmp);
      DeleteObject(memBmp);
      DeleteDC(memDC);

      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_CTLCOLOREDIT: {
      HDC hdc = (HDC)wParam;
      SetBkColor(hdc, RGB(0x0E, 0x0E, 0x14));
      SetTextColor(hdc, RGB(0xF8, 0xFA, 0xFC));
      return (LRESULT)st->hEditBrush;
    }

    case WM_COMMAND: {
      if (!st) break;
      UINT id = LOWORD(wParam);
      UINT code = HIWORD(wParam);
      if ((id == ID_EDIT_EMAIL || id == ID_EDIT_PASS) &&
          (code == EN_SETFOCUS || code == EN_KILLFOCUS)) {
        if (code == EN_SETFOCUS) {
          st->focusedEdit = (id == ID_EDIT_EMAIL) ? 1 : 2;
        } else if ((id == ID_EDIT_EMAIL && st->focusedEdit == 1) ||
                   (id == ID_EDIT_PASS && st->focusedEdit == 2)) {
          st->focusedEdit = 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      break;
    }

    case WM_APP + 1: {
      if (!st) break;
      st->busy = false;
      std::string* msgPtr = reinterpret_cast<std::string*>(lParam);
      st->statusIsError = (wParam == 0);
      st->statusMsg = msgPtr ? *msgPtr : "";
      delete msgPtr;
      InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }

    case WM_AUTH_DONE: {
      AuthWorkerResult* wr = (AuthWorkerResult*)lParam;
      if (st && wr) {
        st->busy = false;
        if (wr->ok && wr->isSignUp) {
          st->client->SignOut();
          st->statusIsError = false;
          st->statusMsg = wr->needsConfirm
                              ? "Account created! Confirm your email, then Sign In."
                              : "Account created successfully! Please Sign In.";
          st->isSignUp = false;
          st->hasSavedSession = false;
          SetWindowTextW(st->hPass, L"");
          UpdateAuthModeUI(st);
          SetFocus(st->hPass);
        } else if (wr->ok && !wr->needsConfirm) {
          st->result = AUTH_SIGNED_IN;
          delete wr;
          DestroyWindow(hwnd);
          return 0;
        } else {
          st->statusIsError = true;
          st->statusMsg = wr->err.empty() ? "Authentication failed." : wr->err;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
      }
      delete wr;
      return 0;
    }

    case WM_DESTROY: {
      KillTimer(hwnd, ID_ANIM_TIMER);
      if (st) {
        if (st->bgImg) { delete st->bgImg; st->bgImg = nullptr; }
        if (st->bgStream) { st->bgStream->Release(); st->bgStream = nullptr; }
        if (st->hEditBrush) DeleteObject(st->hEditBrush);
        if (st->hFontTitle) DeleteObject(st->hFontTitle);
        if (st->hFontSub) DeleteObject(st->hFontSub);
        if (st->hFontBold) DeleteObject(st->hFontBold);
        if (st->hFontNorm) DeleteObject(st->hFontNorm);
        if (st->hFontSmall) DeleteObject(st->hFontSmall);
      }
      PostQuitMessage(0);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

inline AuthResult ShowAuthDialog(HINSTANCE hInst, sb::Client* client) {
  ULONG_PTR gdipToken = 0;
  Gdiplus::GdiplusStartupInput gdipIn;
  Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr);

  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = AuthWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"VincenzoAuthWnd";
    RegisterClassExW(&wc);
    registered = true;
  }

  AuthDlgState st;
  st.client = client;
  st.hInst = hInst;

  int w = 420, h = 364;
  int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
  int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

  HWND hwnd = CreateWindowExW(
      WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
      L"VincenzoAuthWnd", L"VINCENZO",
      WS_POPUP | WS_CLIPCHILDREN,
      x, y, w, h, nullptr, nullptr, hInst, &st);
  if (!hwnd) {
    if (gdipToken) Gdiplus::GdiplusShutdown(gdipToken);
    return AUTH_CANCELLED;
  }

  SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);
  SetForegroundWindow(hwnd);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
      if (st.hasSavedSession) TriggerContinue(&st);
      else TriggerSubmit(&st);
      continue;
    }
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
      st.result = AUTH_CANCELLED;
      DestroyWindow(hwnd);
      continue;
    }
    if (!IsDialogMessageW(hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (gdipToken) Gdiplus::GdiplusShutdown(gdipToken);
  return st.result;
}

} // namespace authui
