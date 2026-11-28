#include "ipc/framing.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using dk::ipc::LineFramer;

namespace {
std::vector<std::string> pushAll(LineFramer& framer, std::initializer_list<std::string_view> chunks, bool* ok = nullptr) {
    std::vector<std::string> lines;
    bool allOk = true;
    for (auto chunk : chunks) {
        allOk &= framer.push(chunk, [&](std::string_view line) { lines.emplace_back(line); });
    }
    if (ok) {
        *ok = allOk;
    }
    return lines;
}
} // namespace

TEST_CASE("framer emits one complete line", "[ipc][framing]") {
    LineFramer f;
    auto lines = pushAll(f, {"{\"a\":1}\n"});
    REQUIRE(lines == std::vector<std::string>{"{\"a\":1}"});
    CHECK(f.pendingBytes() == 0);
}

TEST_CASE("framer joins a line split across reads", "[ipc][framing]") {
    LineFramer f;
    auto lines = pushAll(f, {"{\"meth", "od\":\"x\"", "}\n"});
    REQUIRE(lines == std::vector<std::string>{"{\"method\":\"x\"}"});
}

TEST_CASE("framer splits several lines in one read and keeps the tail", "[ipc][framing]") {
    LineFramer f;
    auto lines = pushAll(f, {"one\ntwo\nthr"});
    REQUIRE(lines == std::vector<std::string>{"one", "two"});
    CHECK(f.pendingBytes() == 3);
    lines = pushAll(f, {"ee\n"});
    REQUIRE(lines == std::vector<std::string>{"three"});
}

TEST_CASE("framer strips CR and skips empty lines", "[ipc][framing]") {
    LineFramer f;
    auto lines = pushAll(f, {"a\r\n\n\r\nb\n"});
    REQUIRE(lines == std::vector<std::string>{"a", "b"});
}

TEST_CASE("framer drops an oversized line and recovers on the next one", "[ipc][framing]") {
    LineFramer f(8);
    bool ok = true;
    auto lines = pushAll(f, {"0123456789", "ABCDEF\nok\n"}, &ok);
    CHECK_FALSE(ok);
    REQUIRE(lines == std::vector<std::string>{"ok"});
}

TEST_CASE("framer accepts a line exactly at the limit", "[ipc][framing]") {
    LineFramer f(4);
    bool ok = false;
    auto lines = pushAll(f, {"abcd\n"}, &ok);
    CHECK(ok);
    REQUIRE(lines == std::vector<std::string>{"abcd"});
}
