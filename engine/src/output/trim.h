#pragma once

#include <filesystem>
#include <string>

namespace dk::output {

struct TrimResult {
    std::filesystem::path path;
    double start = 0.0;   // where the copy really starts in the source (the keyframe at or before the request)
    double end = 0.0;     // where it ends in the source
    double seconds = 0.0; // its length
};

// Copies [startSec, endSec) of a recording into a new MP4 (index at the front) without re-encoding, so
// it takes a moment and loses nothing. Video can only start on a keyframe, so the copy begins on the
// keyframe at or before startSec (at most one keyframe interval, 2 s, early). Audio is cut at the same
// instant, so sync is kept. Every track (mix and separate audio tracks) is kept. Writes "<output>.part"
// first and renames it at the end: a failure never leaves a broken file, and the source is never touched.
bool trimFile(const std::filesystem::path& input, const std::filesystem::path& output, double startSec, double endSec,
              TrimResult& result, std::string& error);

// "<name> (trimmed).mp4" next to the input, or "(trimmed 2)", "(trimmed 3)"... if that's taken.
std::filesystem::path trimmedPath(const std::filesystem::path& input);

} // namespace dk::output
