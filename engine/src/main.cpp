// dkengine.exe: DKRecorder's headless engine process.
//
// Owns capture, encoding, outputs, the tray icon and hotkeys. Keeps running when the UI is closed,
// so the clip buffer works while you play. The UI talks to it over the named-pipe protocol.

#include "common/log.h"
#include "common/strings.h"
#include "engine_host.h"
#include "platform/process_tuning.h"
#include "platform/tray_icon.h"

#include <spdlog/spdlog.h>

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kSingleInstanceMutex[] = L"Local\\DKRecorder.Engine.SingleInstance";

fs::path executableDirectory() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n < buf.size()) {
            buf.resize(n);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    return fs::path(buf).parent_path();
}

// Finds DKRecorder.exe: next to the engine (installed layout), via DKRECORDER_UI, or in a dev build
// of the repo (walking up from build\<preset>\engine to the ui project's bin folder).
std::optional<fs::path> findUiExecutable() {
    const fs::path engineDir = executableDirectory();
    if (auto p = engineDir / L"DKRecorder.exe"; fs::exists(p)) {
        return p;
    }
    wchar_t env[MAX_PATH];
    if (const DWORD n = GetEnvironmentVariableW(L"DKRECORDER_UI", env, MAX_PATH); n > 0 && n < MAX_PATH &&
                                                                                  fs::exists(env)) {
        return fs::path(env);
    }
    std::error_code ec;
    for (fs::path dir = engineDir; !dir.empty() && dir.has_relative_path(); dir = dir.parent_path()) {
        const fs::path uiBin = dir / L"ui" / L"DKRecorder.UI" / L"bin";
        if (!fs::exists(uiBin, ec)) {
            continue;
        }
        std::optional<fs::path> newest;
        fs::file_time_type newestTime{};
        for (auto it = fs::recursive_directory_iterator(uiBin, ec); it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec) {
                break;
            }
            if (it->is_regular_file(ec) && it->path().filename() == L"DKRecorder.exe") {
                const auto t = it->last_write_time(ec);
                if (!newest || t > newestTime) {
                    newest = it->path();
                    newestTime = t;
                }
            }
        }
        return newest;
    }
    return std::nullopt;
}

void launchUi() {
    const auto ui = findUiExecutable();
    if (!ui) {
        spdlog::warn("DKRecorder.exe not found; build the UI or set DKRECORDER_UI");
        return;
    }
    const auto dir = ui->parent_path().wstring();
    const auto result = ShellExecuteW(nullptr, L"open", ui->c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        spdlog::error("Could not launch UI (code {})", reinterpret_cast<INT_PTR>(result));
    }
}

bool hasFlag(const wchar_t* cmdLine, const wchar_t* flag) { return cmdLine && wcsstr(cmdLine, flag) != nullptr; }

void attachConsole() {
    if (AllocConsole()) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
        SetConsoleOutputCP(CP_UTF8);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR cmdLine, int) {
    HANDLE singleInstance = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Another engine owns the session. If it is just exiting (a restart), Windows releases its mutex a
        // little after the process is gone (measured: up to ~0.5 s), so wait for it. If it's still running
        // after that, the UI connects to it and this instance leaves.
        const DWORD wait = singleInstance ? WaitForSingleObject(singleInstance, 3000) : WAIT_FAILED;
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
            if (singleInstance) {
                CloseHandle(singleInstance);
            }
            return 0;
        }
    }

    const bool console = hasFlag(cmdLine, L"--console");
    if (console) {
        attachConsole();
    }
    dk::log::init("engine", console);
    spdlog::info("DKRecorder engine {} starting (pid {})", DK_VERSION_STRING, GetCurrentProcessId());

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    dk::platform::configureForBackgroundCapture();
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int exitCode = 0;
    {
        std::atomic<HWND> trayWindow{nullptr};
        const DWORD mainThread = GetCurrentThreadId();

        dk::EngineHost host({.requestShutdown = [&trayWindow, mainThread] {
            // Called from the IPC thread: hop to the main thread, which owns the tray window.
            if (HWND hwnd = trayWindow.load()) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            } else {
                PostThreadMessageW(mainThread, WM_QUIT, 0, 0);
            }
        }});

        dk::platform::TrayIcon tray(instance, {.openUi = [] { launchUi(); },
                                               .exit = [&tray] { PostMessageW(tray.window(), WM_CLOSE, 0, 0); }});
        if (!hasFlag(cmdLine, L"--no-tray") && tray.create()) {
            trayWindow = tray.window();
        }

        if (!host.start()) {
            spdlog::critical("Engine failed to start");
            exitCode = 1;
        } else {
            // Save clip: Alt+F10, as in NVIDIA's instant replay, so gamers' muscle memory works. RegisterHotKey
            // (no keyboard hook) is safe with anti-cheat. If another app already owns it, the UI says so.
            constexpr int kSaveClipHotkey = 1;
            const bool hotkey = RegisterHotKey(nullptr, kSaveClipHotkey, MOD_ALT | MOD_NOREPEAT, VK_F10) != FALSE;
            host.setHotkey("Alt+F10", hotkey);
            if (!hotkey) {
                spdlog::warn("Alt+F10 is already taken by another app; clips can still be saved from DKRecorder");
            }
            spdlog::info("Engine ready");
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == WM_HOTKEY && msg.wParam == kSaveClipHotkey) {
                    host.saveClipFromHotkey();
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (hotkey) {
                UnregisterHotKey(nullptr, kSaveClipHotkey);
            }
        }
        trayWindow = nullptr;
        host.stop();
    }

    spdlog::info("Engine stopped");
    spdlog::shutdown();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    if (singleInstance) {
        ReleaseMutex(singleInstance);
        CloseHandle(singleInstance);
    }
    return exitCode;
}
