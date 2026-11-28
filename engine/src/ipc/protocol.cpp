#include "ipc/protocol.h"

#include <windows.h>

namespace dk::ipc {

std::optional<Request> parseRequest(std::string_view line, ParseFailure& failure) {
    auto doc = nlohmann::json::parse(line, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) {
        failure = {std::nullopt, errc::ParseError, "Malformed JSON"};
        return std::nullopt;
    }
    if (!doc.is_object()) {
        failure = {std::nullopt, errc::InvalidRequest, "Request must be a JSON object"};
        return std::nullopt;
    }

    Request req;
    if (auto it = doc.find("id"); it != doc.end() && !it->is_null()) {
        if (!it->is_number_integer()) {
            failure = {std::nullopt, errc::InvalidRequest, "\"id\" must be an integer"};
            return std::nullopt;
        }
        req.id = it->get<int64_t>();
    }

    auto method = doc.find("method");
    if (method == doc.end() || !method->is_string() || method->get_ref<const std::string&>().empty()) {
        failure = {req.id, errc::InvalidRequest, "\"method\" must be a non-empty string"};
        return std::nullopt;
    }
    req.method = method->get<std::string>();

    if (auto params = doc.find("params"); params != doc.end() && !params->is_null()) {
        if (!params->is_object()) {
            failure = {req.id, errc::InvalidParams, "\"params\" must be an object"};
            return std::nullopt;
        }
        req.params = std::move(*params);
    }
    return req;
}

std::string makeResult(int64_t id, const nlohmann::json& result) {
    return nlohmann::json{{"id", id}, {"result", result}}.dump(-1, ' ', false,
                                                               nlohmann::json::error_handler_t::replace);
}

std::string makeError(std::optional<int64_t> id, int code, std::string_view message) {
    nlohmann::json j{{"error", {{"code", code}, {"message", message}}}};
    j["id"] = id ? nlohmann::json(*id) : nlohmann::json(nullptr);
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string makeEvent(std::string_view name, const nlohmann::json& data) {
    return nlohmann::json{{"event", name}, {"data", data}}.dump(-1, ' ', false,
                                                                 nlohmann::json::error_handler_t::replace);
}

std::wstring pipeNameForCurrentSession() {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return L"\\\\.\\pipe\\dkrecorder-engine-" + std::to_wstring(session);
}

} // namespace dk::ipc
