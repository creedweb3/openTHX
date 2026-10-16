#include "flutter_window.h"

#include <commctrl.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <flutter/standard_method_codec.h>
#include <windowsx.h>

#include <optional>

#include "flutter/generated_plugin_registrant.h"
#include "resource.h"

namespace {

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
constexpr DWORD kDwmCornersSquare = 1;  // DWMWCP_DONOTROUND
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
constexpr COLORREF kDwmColorNone = 0xFFFFFFFE;  // DWMWA_COLOR_NONE
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
constexpr DWORD kDwmBackdropAcrylic = 3;  // DWMSBT_TRANSIENTWINDOW

// Tray icon callback and menu commands.
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kTrayId = 1;
constexpr UINT kMenuShow = 1, kMenuQuit = 2;

// Explorer restarted (the taskbar was recreated): add the tray icon again.
const UINT kTaskbarCreated = RegisterWindowMessage(L"TaskbarCreated");

// Width of the resize band along the window edges, in logical pixels.
constexpr int kResizeBand = 6;

// The resize edge or corner under a screen point, or HTNOWHERE.
LRESULT EdgeHit(HWND window, POINT pt) {
  if (IsZoomed(window)) {
    return HTNOWHERE;
  }
  RECT r;
  GetWindowRect(window, &r);
  const int band = MulDiv(kResizeBand, GetDpiForWindow(window), 96);
  const bool left = pt.x < r.left + band, right = pt.x >= r.right - band;
  const bool top = pt.y < r.top + band, bottom = pt.y >= r.bottom - band;
  if (top) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
  if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
  if (left) return HTLEFT;
  if (right) return HTRIGHT;
  return HTNOWHERE;
}

// The Flutter view fills the whole window; along the edges it lets the
// pointer through to the frame, so the window can still be resized.
LRESULT CALLBACK ViewSubclass(HWND view, UINT message, WPARAM wparam,
                              LPARAM lparam, UINT_PTR, DWORD_PTR) {
  if (message == WM_NCHITTEST &&
      EdgeHit(GetAncestor(view, GA_ROOT),
              {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}) != HTNOWHERE) {
    return HTTRANSPARENT;
  }
  return DefSubclassProc(view, message, wparam, lparam);
}

}  // namespace

FlutterWindow::FlutterWindow(const flutter::DartProject& project)
    : project_(project) {}

FlutterWindow::~FlutterWindow() {}

bool FlutterWindow::OnCreate() {
  if (!Win32Window::OnCreate()) {
    return false;
  }

  RECT frame = GetClientArea();

  // The size here must match the window dimensions to avoid unnecessary surface
  // creation / destruction in the startup path.
  flutter_controller_ = std::make_unique<flutter::FlutterViewController>(
      frame.right - frame.left, frame.bottom - frame.top, project_);
  // Ensure that basic setup of the controller was successful.
  if (!flutter_controller_->engine() || !flutter_controller_->view()) {
    return false;
  }
  RegisterPlugins(flutter_controller_->engine());
  SetChildContent(flutter_controller_->view()->GetNativeWindow());

  // No native title bar: the app's header is the top bar and its 2px accent
  // border the frame. WM_NCCALCSIZE below drops the caption; recompute it.
  HWND window = GetHandle();
  DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE,
                        &kDwmCornersSquare, sizeof(kDwmCornersSquare));
  // Windows 11 draws a 1px grey border over the app's accent one; drop it.
  DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &kDwmColorNone,
                        sizeof(kDwmColorNone));
  // With the frame extended into the client area (acrylic, below), DWM
  // draws its own caption buttons there, showing through the header as a
  // stray box. Without a system menu it draws none; the app has – and ×.
  SetWindowLongPtr(window, GWL_STYLE,
                   GetWindowLongPtr(window, GWL_STYLE) & ~WS_SYSMENU);
  SetWindowPos(window, nullptr, 0, 0, 0, 0,
               SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                   SWP_NOACTIVATE);
  SetWindowSubclass(flutter_controller_->view()->GetNativeWindow(),
                    ViewSubclass, 1, 0);

  // Blur and tint like the rice: Windows 11's acrylic behind the whole
  // window, seen through the app's translucent background. Older Windows
  // refuses the attribute and the app stays opaque (it asks "backdrop").
  BOOL dark = TRUE;
  DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
  if (SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_SYSTEMBACKDROP_TYPE,
                                      &kDwmBackdropAcrylic,
                                      sizeof(kDwmBackdropAcrylic)))) {
    const MARGINS glass = {-1, -1, -1, -1};
    backdrop_ = SUCCEEDED(DwmExtendFrameIntoClientArea(window, &glass));
  }
  AddTrayIcon();

  window_channel_ =
      std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
          flutter_controller_->engine()->messenger(), "openthx/window",
          &flutter::StandardMethodCodec::GetInstance());
  window_channel_->SetMethodCallHandler(
      [this](const flutter::MethodCall<flutter::EncodableValue>& call,
             std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>>
                 result) {
        HWND hwnd = GetHandle();
        const std::string& method = call.method_name();
        if (method == "startDrag") {
          // Hand the press to Windows as a title bar drag, so snapping and
          // dragging off a maximised window work as usual.
          POINT pt;
          GetCursorPos(&pt);
          ReleaseCapture();
          PostMessage(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(pt.x, pt.y));
        } else if (method == "toggleMaximize") {
          ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        } else if (method == "minimize") {
          ShowWindow(hwnd, SW_MINIMIZE);
        } else if (method == "hide") {
          // To the tray; the app and the engine keep running. The tray icon
          // or starting openTHX again (main.cpp) shows it.
          ShowWindow(hwnd, SW_HIDE);
        } else if (method == "backdrop") {
          result->Success(flutter::EncodableValue(backdrop_));
          return;
        } else if (method == "exit") {
          PostMessage(hwnd, WM_CLOSE, 0, 0);
        } else {
          result->NotImplemented();
          return;
        }
        result->Success();
      });

  flutter_controller_->engine()->SetNextFrameCallback([&]() {
    this->Show();
  });

  // Flutter can complete the first frame before the "show window" callback is
  // registered. The following call ensures a frame is pending to ensure the
  // window is shown. It is a no-op if the first frame hasn't completed yet.
  flutter_controller_->ForceRedraw();

  return true;
}

void FlutterWindow::OnDestroy() {
  RemoveTrayIcon();
  window_channel_ = nullptr;
  if (flutter_controller_) {
    flutter_controller_ = nullptr;
  }

  Win32Window::OnDestroy();
}

LRESULT
FlutterWindow::MessageHandler(HWND hwnd, UINT const message,
                              WPARAM const wparam,
                              LPARAM const lparam) noexcept {
  switch (message) {
    case WM_NCCALCSIZE:
      if (wparam) {
        // The client area takes the whole window: no caption, no frame.
        // Maximised, Windows places the window past the screen edges by
        // the frame's thickness, so keep that part off screen.
        if (IsZoomed(hwnd)) {
          auto params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
          const UINT dpi = GetDpiForWindow(hwnd);
          const int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          const int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + pad;
          const int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + pad;
          params->rgrc[0].left += fx;
          params->rgrc[0].top += fy;
          params->rgrc[0].right -= fx;
          params->rgrc[0].bottom -= fy;
        }
        return 0;
      }
      break;
    case WM_NCHITTEST: {
      const LRESULT edge =
          EdgeHit(hwnd, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
      return edge != HTNOWHERE ? edge : HTCLIENT;
    }
    case WM_DWMCOLORIZATIONCOLORCHANGED:
      // The rice is always dark: keep the dark acrylic whatever the
      // Windows theme (Win32Window would follow the system setting).
      return 0;
    case kTrayMessage:
      switch (LOWORD(lparam)) {
        case WM_LBUTTONUP:
          ShowFromTray();
          return 0;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
          TrayMenu();
          return 0;
      }
      return 0;
    case WM_COMMAND:
      if (LOWORD(wparam) == kMenuShow) {
        ShowFromTray();
        return 0;
      }
      if (LOWORD(wparam) == kMenuQuit) {
        // Dart stops the engine, then calls "exit".
        if (window_channel_) {
          window_channel_->InvokeMethod("quit", nullptr);
        }
        return 0;
      }
      break;
  }
  if (message == kTaskbarCreated) {
    tray_added_ = false;
    AddTrayIcon();
    return 0;
  }

  // Give Flutter, including plugins, an opportunity to handle window messages.
  if (flutter_controller_) {
    std::optional<LRESULT> result =
        flutter_controller_->HandleTopLevelWindowProc(hwnd, message, wparam,
                                                      lparam);
    if (result) {
      return *result;
    }
  }

  switch (message) {
    case WM_FONTCHANGE:
      flutter_controller_->engine()->ReloadSystemFonts();
      break;
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}

void FlutterWindow::AddTrayIcon() {
  if (tray_added_) {
    return;
  }
  NOTIFYICONDATA data{};
  data.cbSize = sizeof(data);
  data.hWnd = GetHandle();
  data.uID = kTrayId;
  data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  data.uCallbackMessage = kTrayMessage;
  data.hIcon = LoadIcon(GetModuleHandle(nullptr), MAKEINTRESOURCE(IDI_APP_ICON));
  wcscpy_s(data.szTip, L"openthx");
  tray_added_ = Shell_NotifyIcon(NIM_ADD, &data);
}

void FlutterWindow::RemoveTrayIcon() {
  if (!tray_added_) {
    return;
  }
  NOTIFYICONDATA data{};
  data.cbSize = sizeof(data);
  data.hWnd = GetHandle();
  data.uID = kTrayId;
  Shell_NotifyIcon(NIM_DELETE, &data);
  tray_added_ = false;
}

void FlutterWindow::ShowFromTray() {
  HWND hwnd = GetHandle();
  ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(hwnd);
}

void FlutterWindow::TrayMenu() {
  HWND hwnd = GetHandle();
  HMENU menu = CreatePopupMenu();
  AppendMenu(menu, MF_STRING, kMenuShow, L"show");
  AppendMenu(menu, MF_STRING, kMenuQuit, L"quit");
  POINT pt;
  GetCursorPos(&pt);
  // Needed for the menu to close when clicking elsewhere.
  SetForegroundWindow(hwnd);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
  DestroyMenu(menu);
}
