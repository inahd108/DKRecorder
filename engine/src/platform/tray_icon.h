#pragma once

#include <functional>

#include <windows.h>
#include <shellapi.h>

namespace dk::platform {

// Notification-area icon owned by the engine, so it survives the UI being closed while gaming.
// Lives on the thread that created it, which must pump messages.
class TrayIcon {
public:
    struct Callbacks {
        std::function<void()> openUi;
        std::function<void()> exit;
    };

    TrayIcon(HINSTANCE instance, Callbacks callbacks);
    ~TrayIcon();
    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create();
    void setTooltip(const wchar_t* text);
    HWND window() const noexcept { return hwnd_; }

private:
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void addIcon();
    void showMenu();

    HINSTANCE instance_;
    Callbacks callbacks_;
    HWND hwnd_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    NOTIFYICONDATAW data_{};
};

} // namespace dk::platform
