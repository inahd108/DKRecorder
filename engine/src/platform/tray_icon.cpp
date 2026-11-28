#include "platform/tray_icon.h"

#include <spdlog/spdlog.h>

#include <cwchar>

namespace dk::platform {

namespace {
constexpr UINT kTrayCallback = WM_APP + 1;
constexpr UINT kCmdOpen = 1;
constexpr UINT kCmdExit = 2;
constexpr wchar_t kClassName[] = L"DKRecorder.Engine.Tray";
} // namespace

TrayIcon::TrayIcon(HINSTANCE instance, Callbacks callbacks) : instance_(instance), callbacks_(std::move(callbacks)) {}

TrayIcon::~TrayIcon() {
    if (hwnd_) {
        Shell_NotifyIconW(NIM_DELETE, &data_);
        DestroyWindow(hwnd_);
    }
}

bool TrayIcon::create() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &TrayIcon::windowProc;
    wc.hInstance = instance_;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    // A hidden top-level window rather than HWND_MESSAGE: message-only windows don't receive the
    // "TaskbarCreated" broadcast that tells us to re-add the icon after Explorer restarts.
    hwnd_ = CreateWindowExW(0, kClassName, L"DKRecorder Engine", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr,
                            instance_, this);
    if (!hwnd_) {
        spdlog::error("Tray window creation failed (error {})", GetLastError());
        return false;
    }
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    data_.cbSize = sizeof(data_);
    data_.hWnd = hwnd_;
    data_.uID = 1;
    data_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data_.uCallbackMessage = kTrayCallback;
    data_.hIcon = LoadIconW(nullptr, IDI_APPLICATION); // replaced by the app icon once assets exist
    wcscpy_s(data_.szTip, L"DKRecorder");
    addIcon();
    return true;
}

void TrayIcon::setTooltip(const wchar_t* text) {
    wcsncpy_s(data_.szTip, text, _TRUNCATE);
    data_.uFlags = NIF_TIP | NIF_SHOWTIP;
    Shell_NotifyIconW(NIM_MODIFY, &data_);
    data_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
}

void TrayIcon::addIcon() {
    Shell_NotifyIconW(NIM_ADD, &data_);
    data_.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data_);
}

void TrayIcon::showMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCmdOpen, L"Open DKRecorder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, L"Exit");
    SetMenuDefaultItem(menu, kCmdOpen, FALSE);

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_); // required, or the menu won't close when clicking elsewhere
    const UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == kCmdOpen && callbacks_.openUi) {
        callbacks_.openUi();
    } else if (cmd == kCmdExit && callbacks_.exit) {
        callbacks_.exit();
    }
}

LRESULT CALLBACK TrayIcon::windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* self = reinterpret_cast<TrayIcon*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) {
        return self->handleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayIcon::handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kTrayCallback) {
        // NOTIFYICON_VERSION_4: the event is in LOWORD(lParam).
        switch (LOWORD(lParam)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            if (callbacks_.openUi) {
                callbacks_.openUi();
            }
            break;
        case WM_CONTEXTMENU:
            showMenu();
            break;
        default:
            break;
        }
        return 0;
    }
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        addIcon();
        return 0;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        Shell_NotifyIconW(NIM_DELETE, &data_);
        hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace dk::platform
