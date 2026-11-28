#include "ipc/protocol.h"

#include <catch2/catch_test_macros.hpp>

using namespace dk::ipc;

TEST_CASE("parses a request with id and params", "[ipc][protocol]") {
    ParseFailure failure;
    auto req = parseRequest(R"({"id":7,"method":"preview.attach","params":{"width":1280}})", failure);
    REQUIRE(req.has_value());
    CHECK(req->id == 7);
    CHECK(req->method == "preview.attach");
    CHECK(req->params.at("width") == 1280);
}

TEST_CASE("a request without id is a notification with empty params", "[ipc][protocol]") {
    ParseFailure failure;
    auto req = parseRequest(R"({"method":"engine.hello"})", failure);
    REQUIRE(req.has_value());
    CHECK_FALSE(req->id.has_value());
    CHECK(req->params.is_object());
    CHECK(req->params.empty());
}

TEST_CASE("rejects malformed and invalid requests", "[ipc][protocol]") {
    ParseFailure failure;

    CHECK_FALSE(parseRequest("{not json", failure));
    CHECK(failure.code == errc::ParseError);

    CHECK_FALSE(parseRequest("[1,2]", failure));
    CHECK(failure.code == errc::InvalidRequest);

    CHECK_FALSE(parseRequest(R"({"id":"abc","method":"x"})", failure));
    CHECK(failure.code == errc::InvalidRequest);

    CHECK_FALSE(parseRequest(R"({"id":3,"method":""})", failure));
    CHECK(failure.code == errc::InvalidRequest);
    CHECK(failure.id == 3); // id is recovered so the error can be correlated

    CHECK_FALSE(parseRequest(R"({"id":4,"method":"x","params":[1]})", failure));
    CHECK(failure.code == errc::InvalidParams);
    CHECK(failure.id == 4);
}

TEST_CASE("builders produce single-line JSON", "[ipc][protocol]") {
    const auto result = makeResult(1, {{"text", "line one\nline two"}});
    CHECK(result.find('\n') == std::string::npos);
    auto parsed = nlohmann::json::parse(result);
    CHECK(parsed["id"] == 1);
    CHECK(parsed["result"]["text"] == "line one\nline two");

    const auto error = makeError(std::nullopt, errc::MethodNotFound, "Unknown method: x");
    parsed = nlohmann::json::parse(error);
    CHECK(parsed["id"].is_null());
    CHECK(parsed["error"]["code"] == errc::MethodNotFound);

    const auto event = makeEvent("engine.stats", {{"cpu", 1.5}});
    parsed = nlohmann::json::parse(event);
    CHECK(parsed["event"] == "engine.stats");
    CHECK(parsed["data"]["cpu"] == 1.5);
}

TEST_CASE("pipe name is per session", "[ipc][protocol]") {
    const auto name = pipeNameForCurrentSession();
    CHECK(name.rfind(L"\\\\.\\pipe\\dkrecorder-engine-", 0) == 0);
}
