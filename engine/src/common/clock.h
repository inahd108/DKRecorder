#pragma once

#include <cstdint>

#include <windows.h>

// The engine's single timeline is QueryPerformanceCounter (QPC). Every capture, audio and encode
// timestamp is expressed in QPC ticks and converted to media time only at the edges.
namespace dk::clock {

// Converts `ticks` at `freq` ticks per second to nanoseconds without intermediate overflow
// (the remainder term is < freq, so rem * 1e9 stays below 2^63 for any freq < 9.2 GHz).
constexpr int64_t ticksToNs(int64_t ticks, int64_t freq) noexcept {
    const int64_t whole = ticks / freq;
    const int64_t rem = ticks % freq;
    return whole * 1'000'000'000LL + (rem * 1'000'000'000LL) / freq;
}

// Converts nanoseconds to ticks at `freq`, with the same overflow guarantees.
constexpr int64_t nsToTicks(int64_t ns, int64_t freq) noexcept {
    const int64_t whole = ns / 1'000'000'000LL;
    const int64_t rem = ns % 1'000'000'000LL;
    return whole * freq + (rem * freq) / 1'000'000'000LL;
}

inline int64_t frequency() noexcept {
    static const int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    return freq;
}

inline int64_t nowTicks() noexcept {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

inline int64_t nowNs() noexcept { return ticksToNs(nowTicks(), frequency()); }

inline double ticksToSeconds(int64_t ticks) noexcept {
    return static_cast<double>(ticks) / static_cast<double>(frequency());
}

} // namespace dk::clock
