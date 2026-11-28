#include "output/file_recording.h"

#include "common/clock.h"
#include "encode/annexb.h"

#include <spdlog/spdlog.h>

#include <fstream>

namespace dk::output {

namespace {
constexpr int64_t kAacFrame = 1024;
int64_t toAudioFrames(int64_t pts90k) { return pts90k * 48000 / 90000; }
} // namespace

FileRecording::FileRecording(std::filesystem::path finalPath, encode::EncoderConfig config,
                             std::vector<AudioStreamInfo> audio, std::function<std::vector<uint8_t>()> headers)
    : finalPath_(std::move(finalPath)), config_(config), audio_(std::move(audio)), headers_(std::move(headers)) {
    partPath_ = finalPath_;
    partPath_.replace_extension(L".part.mp4");
}

bool FileRecording::start(int64_t startPts, std::string& error) {
    // Fail fast if the file can't be created (no permission, disk missing). The MP4 itself opens on the
    // first keyframe, when the stream's parameter sets are known.
    {
        std::ofstream probe(partPath_, std::ios::binary);
        if (!probe) {
            error = "Can't create the recording file in " + partPath_.parent_path().string();
            return false;
        }
    }
    startPts_ = startPts;
    startTicks_ = clock::nowTicks();
    spdlog::info("Recording to {}", partPath_.string());
    return true;
}

double FileRecording::seconds() const noexcept {
    return startTicks_ ? clock::ticksToSeconds(clock::nowTicks() - startTicks_) : 0.0;
}

void FileRecording::onVideo(const VideoPacketPtr& packet) {
    std::lock_guard lock(mutex_);
    if (failed_ || packet->pts >= stopVideo_) {
        return;
    }
    if (baseVideo_ < 0) {
        if (!packet->keyframe || packet->pts < startPts_) {
            return; // an MP4 must start on a keyframe, and this one predates the recording
        }
        auto headers = headers_ ? headers_() : std::vector<uint8_t>{};
        if (headers.empty()) {
            headers = encode::extractParameterSets(packet->data, config_.codec);
        }
        std::string error;
        if (!writer_.open(partPath_, config_.codec, config_.width, config_.height, config_.fps, headers, audio_,
                          error)) {
            failed_ = true;
            error_ = error;
            spdlog::error("Could not open the MP4: {}", error);
            return;
        }
        baseVideo_ = packet->pts;
        baseAudio_ = toAudioFrames(baseVideo_);
        for (const auto& [track, audio] : pendingAudio_) {
            writeAudioLocked(track, *audio);
        }
        pendingAudio_.clear();
    }
    bytes_.fetch_add(packet->data.size());
    writer_.write(*packet, baseVideo_);
    frames_.fetch_add(1);
}

void FileRecording::onAudio(size_t track, const AudioPacketPtr& packet) {
    std::lock_guard lock(mutex_);
    if (failed_ || packet->pts >= stopAudio_) {
        return;
    }
    if (baseVideo_ < 0) {
        pendingAudio_.emplace_back(track, packet);
        // Keep about 3 seconds: the first keyframe is normally one frame away (forced), at most a GOP.
        const int64_t keepFrom = packet->pts - 3 * 48000;
        while (!pendingAudio_.empty() && pendingAudio_.front().second->pts < keepFrom) {
            pendingAudio_.pop_front();
        }
        return;
    }
    writeAudioLocked(track, *packet);
}

void FileRecording::writeAudioLocked(size_t track, const encode::AudioPacket& packet) {
    // Keep the packet that contains the start and the one before it: AAC frames overlap, so the decoder
    // needs the previous one to produce the first real samples. The edit list (negative first pts) hides
    // everything before the start.
    if (packet.pts <= baseAudio_ - 2 * kAacFrame) {
        return;
    }
    bytes_.fetch_add(packet.data.size());
    writer_.writeAudio(track, packet, baseAudio_);
}

void FileRecording::setStop(int64_t videoPts, int64_t audioFrame) {
    std::lock_guard lock(mutex_);
    stopVideo_ = videoPts;
    stopAudio_ = audioFrame;
}

FileRecording::Result FileRecording::finish() {
    Result result;
    result.seconds = seconds();
    std::lock_guard lock(mutex_);
    const bool opened = writer_.isOpen();
    const bool closed = writer_.close();
    if (!opened && !failed_) {
        failed_ = true;
        error_ = "No frames were recorded.";
    }
    result.ok = closed && !failed_;
    result.error = failed_ ? error_ : (closed ? "" : "Could not finish the MP4 file.");
    result.partPath = partPath_;
    result.finalPath = finalPath_;
    result.frames = frames_.load();
    result.bytes = bytes_.load();
    return result;
}

} // namespace dk::output
