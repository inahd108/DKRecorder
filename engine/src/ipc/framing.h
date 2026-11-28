#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace dk::ipc {

// Splits a byte stream into newline-delimited messages (NDJSON). Handles messages split across reads,
// several messages per read, and CRLF. Empty lines are skipped. A message longer than `maxLineBytes` is
// dropped up to its terminating newline, and push() reports it so the caller can log it.
class LineFramer {
public:
    explicit LineFramer(size_t maxLineBytes = 1u << 20) : max_(maxLineBytes) {}

    // Calls `onLine(std::string_view)` for each complete line. The view is only valid during the call.
    // Returns false if an oversized line was discarded during this push.
    template <class OnLine> bool push(std::string_view chunk, OnLine&& onLine) {
        bool ok = true;
        while (!chunk.empty()) {
            const size_t nl = chunk.find('\n');
            const std::string_view part = chunk.substr(0, nl);
            if (!discarding_) {
                if (buffer_.size() + part.size() > max_) {
                    buffer_.clear();
                    discarding_ = true;
                    ok = false;
                } else {
                    buffer_.append(part);
                }
            }
            if (nl == std::string_view::npos) {
                break;
            }
            if (!discarding_) {
                std::string_view line(buffer_);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                if (!line.empty()) {
                    onLine(line);
                }
            }
            buffer_.clear();
            discarding_ = false;
            chunk.remove_prefix(nl + 1);
        }
        return ok;
    }

    void reset() noexcept {
        buffer_.clear();
        discarding_ = false;
    }

    size_t pendingBytes() const noexcept { return buffer_.size(); }

private:
    std::string buffer_;
    size_t max_;
    bool discarding_ = false;
};

} // namespace dk::ipc
