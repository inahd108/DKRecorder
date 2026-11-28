#include "ipc/pipe_server.h"

#include <spdlog/spdlog.h>

#include <objbase.h>
#include <sddl.h>

#include <array>
#include <memory>

namespace dk::ipc {

namespace {

constexpr DWORD kBufferSize = 64 * 1024;
constexpr DWORD kWriteTimeoutMs = 2000; // a client that stops reading for 2 s is treated as hung

struct HandleCloser {
    void operator()(HANDLE h) const noexcept {
        if (h && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

// SDDL granting full access to the current user and SYSTEM only. "D:P" protects the DACL so it
// doesn't inherit anything else.
std::wstring currentUserSddl() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }
    UniqueHandle tokenGuard(token);

    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::unique_ptr<BYTE[]> buffer(new BYTE[size]);
    if (!GetTokenInformation(token, TokenUser, buffer.get(), size, &size)) {
        return {};
    }
    auto* user = reinterpret_cast<TOKEN_USER*>(buffer.get());
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid)) {
        return {};
    }
    std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sid) + L")(A;;GA;;;SY)";
    LocalFree(sid);
    return sddl;
}

} // namespace

PipeServer::PipeServer(std::wstring pipeName, MessageHandler onMessage, ConnectionHandler onConnection)
    : name_(std::move(pipeName)), onMessage_(std::move(onMessage)), onConnection_(std::move(onConnection)) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    writeQueuedEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

PipeServer::~PipeServer() {
    stop();
    CloseHandle(stopEvent_);
    CloseHandle(writeQueuedEvent_);
}

bool PipeServer::start() {
    if (thread_.joinable()) {
        return true;
    }
    ResetEvent(stopEvent_);
    // Create the first instance synchronously so a name clash (another engine) fails start().
    HANDLE first = createPipeInstance();
    if (first == INVALID_HANDLE_VALUE) {
        return false;
    }
    thread_ = std::thread([this, first] {
        SetThreadDescription(GetCurrentThread(), L"dk-ipc");
        // Handlers start Windows.Graphics.Capture sessions, which need a multithreaded apartment.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HANDLE pipe = first;
        while (WaitForSingleObject(stopEvent_, 0) != WAIT_OBJECT_0) {
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = createPipeInstance();
                if (pipe == INVALID_HANDLE_VALUE) {
                    if (WaitForSingleObject(stopEvent_, 1000) == WAIT_OBJECT_0) {
                        break;
                    }
                    continue;
                }
            }
            if (waitForClient(pipe)) {
                serve(pipe);
            }
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
        }
        if (SUCCEEDED(com)) {
            CoUninitialize();
        }
    });
    return true;
}

void PipeServer::stop() {
    if (!thread_.joinable()) {
        return;
    }
    SetEvent(stopEvent_);
    thread_.join();
}

void PipeServer::send(std::string line) {
    if (!connected_.load()) {
        return;
    }
    line.push_back('\n');
    {
        std::lock_guard lock(queueMutex_);
        queue_.push_back(std::move(line));
    }
    SetEvent(writeQueuedEvent_);
}

HANDLE PipeServer::createPipeInstance() {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
    PSECURITY_DESCRIPTOR sd = nullptr;
    const std::wstring sddl = currentUserSddl();
    if (!sddl.empty() &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        sa.lpSecurityDescriptor = sd;
    } else {
        spdlog::warn("Could not build pipe DACL; falling back to the default security descriptor");
    }

    HANDLE pipe = CreateNamedPipeW(name_.c_str(),
                                   PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                   1, kBufferSize, kBufferSize, 0, sa.lpSecurityDescriptor ? &sa : nullptr);
    if (sd) {
        LocalFree(sd);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        spdlog::error("CreateNamedPipe failed (error {})", GetLastError());
    }
    return pipe;
}

bool PipeServer::waitForClient(HANDLE pipe) {
    UniqueHandle connectEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED ov{};
    ov.hEvent = connectEvent.get();

    if (!ConnectNamedPipe(pipe, &ov)) {
        const DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            const std::array<HANDLE, 2> waits{stopEvent_, ov.hEvent};
            const DWORD r = WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, INFINITE);
            if (r != WAIT_OBJECT_0 + 1) {
                CancelIoEx(pipe, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(pipe, &ov, &ignored, TRUE);
                return false;
            }
            DWORD ignored = 0;
            if (!GetOverlappedResult(pipe, &ov, &ignored, FALSE)) {
                return false;
            }
        } else if (err != ERROR_PIPE_CONNECTED) {
            spdlog::warn("ConnectNamedPipe failed (error {})", err);
            return false;
        }
    }
    return true;
}

void PipeServer::serve(HANDLE pipe) {
    ULONG pid = 0;
    GetNamedPipeClientProcessId(pipe, &pid);
    clientPid_ = pid;
    framer_.reset();
    {
        std::lock_guard lock(queueMutex_);
        queue_.clear();
    }
    connected_ = true;
    spdlog::info("IPC client connected (pid {})", pid);
    if (onConnection_) {
        onConnection_(true, pid);
    }

    UniqueHandle readEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::array<char, kBufferSize> buffer{};
    OVERLAPPED readOv{};
    readOv.hEvent = readEvent.get();

    bool alive = true;
    auto issueRead = [&] {
        if (!ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &readOv)) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                alive = false; // ERROR_BROKEN_PIPE: client went away
            }
        }
        // On synchronous completion the event is still signaled, so the wait loop handles both cases.
    };
    issueRead();

    while (alive) {
        const std::array<HANDLE, 3> waits{stopEvent_, readEvent.get(), writeQueuedEvent_};
        const DWORD r = WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, INFINITE);
        if (r == WAIT_OBJECT_0) {
            break;
        }
        if (r == WAIT_OBJECT_0 + 1) {
            DWORD bytes = 0;
            if (!GetOverlappedResult(pipe, &readOv, &bytes, FALSE)) {
                break;
            }
            if (bytes > 0) {
                const bool ok = framer_.push(std::string_view(buffer.data(), bytes), [this](std::string_view line) {
                    if (onMessage_) {
                        onMessage_(line);
                    }
                });
                if (!ok) {
                    spdlog::warn("IPC: dropped an oversized message");
                }
            }
            issueRead();
        } else if (r == WAIT_OBJECT_0 + 2) {
            if (!flushWrites(pipe)) {
                break;
            }
        } else {
            break;
        }
    }

    CancelIoEx(pipe, &readOv);
    DWORD ignored = 0;
    GetOverlappedResult(pipe, &readOv, &ignored, TRUE);

    connected_ = false;
    clientPid_ = 0;
    spdlog::info("IPC client disconnected");
    if (onConnection_) {
        onConnection_(false, pid);
    }
}

bool PipeServer::flushWrites(HANDLE pipe) {
    std::deque<std::string> batch;
    {
        std::lock_guard lock(queueMutex_);
        batch.swap(queue_);
    }
    if (batch.empty()) {
        return true;
    }

    UniqueHandle writeEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    for (const auto& msg : batch) {
        OVERLAPPED ov{};
        ov.hEvent = writeEvent.get();
        if (!WriteFile(pipe, msg.data(), static_cast<DWORD>(msg.size()), nullptr, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) {
                return false;
            }
            if (WaitForSingleObject(ov.hEvent, kWriteTimeoutMs) != WAIT_OBJECT_0) {
                spdlog::warn("IPC: client stopped reading; disconnecting");
                CancelIoEx(pipe, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(pipe, &ov, &ignored, TRUE);
                return false;
            }
        }
        DWORD written = 0;
        if (!GetOverlappedResult(pipe, &ov, &written, FALSE) || written != msg.size()) {
            return false;
        }
    }
    return true;
}

} // namespace dk::ipc
