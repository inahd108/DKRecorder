#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

// Engine <-> UI protocol: newline-delimited JSON over a per-session named pipe. The shape follows
// JSON-RPC 2.0 without the "jsonrpc" member. See protocol/README.md for the message catalog.
namespace dk::ipc {

constexpr int kProtocolVersion = 1;

namespace errc {
constexpr int ParseError = -32700;
constexpr int InvalidRequest = -32600;
constexpr int MethodNotFound = -32601;
constexpr int InvalidParams = -32602;
constexpr int Internal = -32603;
constexpr int Unavailable = -32001; // feature exists but can't run right now (e.g. no GPU)
} // namespace errc

struct Request {
    std::optional<int64_t> id; // absent = notification, no response expected
    std::string method;
    nlohmann::json params = nlohmann::json::object();
};

// Thrown by handlers to produce a protocol error response.
struct RpcError : std::runtime_error {
    RpcError(int code, const std::string& message) : std::runtime_error(message), code(code) {}
    int code;
};

struct ParseFailure {
    std::optional<int64_t> id; // set when the id could be recovered, so the error can be correlated
    int code = errc::InvalidRequest;
    std::string message;
};

// Parses one line. On failure returns nullopt and fills `failure`.
std::optional<Request> parseRequest(std::string_view line, ParseFailure& failure);

// Each builder returns a single line of JSON with no trailing newline.
std::string makeResult(int64_t id, const nlohmann::json& result);
std::string makeError(std::optional<int64_t> id, int code, std::string_view message);
std::string makeEvent(std::string_view name, const nlohmann::json& data);

// \\.\pipe\dkrecorder-engine-<session id>. Per session, so fast user switching gets separate engines.
std::wstring pipeNameForCurrentSession();

} // namespace dk::ipc
