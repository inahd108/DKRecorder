#pragma once

#include "ipc/framing.h"

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include <windows.h>

namespace dk::ipc {

// Single-client NDJSON server on a named pipe. One I/O thread runs all overlapped reads and writes.
// Callbacks run on that thread, so they must not block for long. send() is thread-safe and never
// blocks: messages are queued and dropped while no client is connected.
//
// Security: the pipe's DACL grants access only to the current user and SYSTEM, and remote clients
// are rejected.
class PipeServer {
public:
    using MessageHandler = std::function<void(std::string_view line)>;
    using ConnectionHandler = std::function<void(bool connected, DWORD clientPid)>;

    PipeServer(std::wstring pipeName, MessageHandler onMessage, ConnectionHandler onConnection);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    bool start();
    void stop();

    void send(std::string line);
    bool connected() const noexcept { return connected_.load(); }
    DWORD clientProcessId() const noexcept { return clientPid_.load(); }

private:
    void run();
    HANDLE createPipeInstance();
    bool waitForClient(HANDLE pipe);
    void serve(HANDLE pipe);
    bool flushWrites(HANDLE pipe);

    std::wstring name_;
    MessageHandler onMessage_;
    ConnectionHandler onConnection_;

    std::thread thread_;
    HANDLE stopEvent_ = nullptr;
    HANDLE writeQueuedEvent_ = nullptr;

    std::mutex queueMutex_;
    std::deque<std::string> queue_;

    std::atomic<bool> connected_{false};
    std::atomic<DWORD> clientPid_{0};
    LineFramer framer_;
};

} // namespace dk::ipc
