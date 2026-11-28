#include "output/stream_output.h"

#include "common/clock.h"

#include <spdlog/spdlog.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

#include <cstring>
#include <limits>

namespace dk::output {

namespace {

constexpr int64_t kMaxBacklog90k = 3 * 90000; // past this, the upload can't keep up: drop video
constexpr int kMaxConnectAttempts = 4;         // before the first success; after it, keep retrying
constexpr DWORD kRetryMs = 2000;

// The CRT's strerror doesn't know the socket errno values, so FFmpeg prints "Error number -138 occurred".
std::string avError(int code) {
    switch (code) {
    case AVERROR(ETIMEDOUT):
        return "timed out";
    case AVERROR(ECONNREFUSED):
        return "connection refused";
    case AVERROR(ECONNRESET):
        return "connection reset by the server";
    case AVERROR(ECONNABORTED):
        return "connection aborted";
    case AVERROR(EHOSTUNREACH):
    case AVERROR(ENETUNREACH):
        return "network unreachable";
    case AVERROR(EIO):
        return "network error";
    case AVERROR(EPIPE):
        return "connection closed";
    case AVERROR_EXIT:
        return "cancelled";
    default: {
        char buf[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(code, buf, sizeof(buf));
        return buf;
    }
    }
}

} // namespace

StreamOutput::StreamOutput(std::string server, std::string key, encode::EncoderConfig config, AudioStreamInfo audio,
                           std::function<std::vector<uint8_t>()> headers, std::function<void()> requestKeyframe,
                           StateSink onState)
    : server_(std::move(server)), key_(std::move(key)), config_(config), audio_(std::move(audio)),
      headers_(std::move(headers)), requestKeyframe_(std::move(requestKeyframe)), onState_(std::move(onState)) {}

StreamOutput::~StreamOutput() { stop(); }

void StreamOutput::start() {
    thread_ = std::thread([this] { run(); });
}

void StreamOutput::stop() {
    {
        std::lock_guard lock(mutex_);
        if (stopping_ && !thread_.joinable()) {
            return;
        }
        stopping_ = true;
    }
    cv_.notify_all();
    abortAt_ = clock::nowTicks() + clock::frequency() * 2; // a blocked send gives up after 2 s
    if (thread_.joinable()) {
        thread_.join();
    }
}

void StreamOutput::onVideo(const VideoPacketPtr& packet) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            return;
        }
        if (waitForKeyframe_) {
            if (!packet->keyframe) {
                dropped_.fetch_add(1);
                return;
            }
            waitForKeyframe_ = false;
        }
        queue_.push_back(Item{packet, nullptr});
        trimBacklogLocked();
    }
    cv_.notify_one();
}

void StreamOutput::onAudio(size_t track, const AudioPacketPtr& packet) {
    if (track != 0) {
        return; // the stream carries the mix only
    }
    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            return;
        }
        queue_.push_back(Item{nullptr, packet});
    }
    cv_.notify_one();
}

void StreamOutput::trimBacklogLocked() {
    const Item* firstVideo = nullptr;
    const Item* lastVideo = nullptr;
    for (const auto& item : queue_) {
        if (item.video) {
            if (!firstVideo) {
                firstVideo = &item;
            }
            lastVideo = &item;
        }
    }
    if (!firstVideo || lastVideo->video->pts - firstVideo->video->pts <= kMaxBacklog90k) {
        return;
    }
    // Keep from the newest queued keyframe on; with none, drop all queued video and wait for one.
    size_t keep = queue_.size();
    for (size_t i = queue_.size(); i-- > 0;) {
        if (queue_[i].video && queue_[i].video->keyframe) {
            keep = i;
            break;
        }
    }
    uint64_t droppedNow = 0;
    for (size_t i = 0; i < queue_.size();) {
        if (queue_[i].video && i < keep) {
            queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
            --keep;
            ++droppedNow;
        } else {
            ++i;
        }
    }
    if (keep == queue_.size()) {
        waitForKeyframe_ = true;
        if (requestKeyframe_) {
            requestKeyframe_();
        }
    }
    dropped_.fetch_add(droppedNow);
    spdlog::warn("Stream: upload can't keep up, dropped {} frames", droppedNow);
}

void StreamOutput::setState(const std::string& state, const std::string& error) {
    {
        std::lock_guard lock(statsMutex_);
        if (state == state_ && error == error_) {
            return;
        }
        state_ = state;
        error_ = error;
        if (state == "live") {
            liveSinceTicks_ = liveSinceTicks_ ? liveSinceTicks_ : clock::nowTicks();
        }
    }
    spdlog::info("Stream {}{}{}", state, error.empty() ? "" : ": ", error);
    if (onState_) {
        onState_(state, error);
    }
}

bool StreamOutput::connect(std::string& error) {
    const std::string url = server_ + (server_.ends_with('/') ? "" : "/") + key_;
    int rc = avformat_alloc_output_context2(&context_, nullptr, "flv", nullptr);
    if (rc < 0 || !context_) {
        error = "Could not create the stream muxer.";
        return false;
    }
    context_->interrupt_callback = AVIOInterruptCB{[](void* opaque) -> int {
                                                       auto* self = static_cast<StreamOutput*>(opaque);
                                                       return clock::nowTicks() > self->abortAt_.load() ? 1 : 0;
                                                   },
                                                   this};
    // Don't hold video back for more than half a second waiting for audio (or the other way round).
    context_->max_interleave_delta = 500'000;

    videoStream_ = avformat_new_stream(context_, nullptr);
    videoStream_->time_base = AVRational{1, 1000};
    AVCodecParameters* vp = videoStream_->codecpar;
    vp->codec_type = AVMEDIA_TYPE_VIDEO;
    vp->codec_id = config_.codec == encode::Codec::HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    vp->width = static_cast<int>(config_.width);
    vp->height = static_cast<int>(config_.height);
    vp->bit_rate = static_cast<int64_t>(config_.cbrKbps) * 1000;
    const auto headers = headers_ ? headers_() : std::vector<uint8_t>{};
    if (!headers.empty()) {
        vp->extradata = static_cast<uint8_t*>(av_mallocz(headers.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        std::memcpy(vp->extradata, headers.data(), headers.size());
        vp->extradata_size = static_cast<int>(headers.size());
    }

    if (!audio_.extradata.empty()) { // no AAC config = audio isn't running: a video-only stream
        audioStream_ = avformat_new_stream(context_, nullptr);
        audioStream_->time_base = AVRational{1, 1000};
        AVCodecParameters* ap = audioStream_->codecpar;
        ap->codec_type = AVMEDIA_TYPE_AUDIO;
        ap->codec_id = AV_CODEC_ID_AAC;
        ap->sample_rate = 48000;
        av_channel_layout_default(&ap->ch_layout, 2);
        ap->bit_rate = audio_.bitrate;
        ap->frame_size = 1024;
        ap->extradata = static_cast<uint8_t*>(av_mallocz(audio_.extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        std::memcpy(ap->extradata, audio_.extradata.data(), audio_.extradata.size());
        ap->extradata_size = static_cast<int>(audio_.extradata.size());
    }

    AVDictionary* io = nullptr;
    av_dict_set(&io, "rw_timeout", "5000000", 0); // 5 s without progress = connection lost
    av_dict_set(&io, "rtmp_live", "live", 0);
    rc = avio_open2(&context_->pb, url.c_str(), AVIO_FLAG_WRITE, &context_->interrupt_callback, &io);
    av_dict_free(&io);
    if (rc < 0) {
        error = "Couldn't connect to " + server_ + " (" + avError(rc) + ").";
        disconnect();
        return false;
    }
    AVDictionary* mux = nullptr;
    av_dict_set(&mux, "flvflags", "no_duration_filesize", 0); // a live stream has neither
    rc = avformat_write_header(context_, &mux);
    av_dict_free(&mux);
    if (rc < 0) {
        error = "The server refused the stream (" + avError(rc) + "). Check the stream key.";
        disconnect();
        return false;
    }
    packet_ = av_packet_alloc();
    baseVideo_ = -1;
    wirePos_ = avio_tell(context_->pb);
    return true;
}

void StreamOutput::disconnect() {
    if (context_) {
        if (context_->pb) {
            if (packet_) {
                av_write_trailer(context_);
            }
            avio_closep(&context_->pb);
        }
        avformat_free_context(context_);
        context_ = nullptr;
    }
    av_packet_free(&packet_);
    videoStream_ = nullptr;
    audioStream_ = nullptr;
}

bool StreamOutput::send(const Item& item) {
    AVStream* stream = nullptr;
    int64_t pts = 0;
    int64_t duration = 0;
    bool keyframe = false;
    const std::vector<uint8_t>* data = nullptr;
    if (item.video) {
        const auto& v = *item.video;
        if (baseVideo_ < 0) {
            if (!v.keyframe) {
                return true; // a stream starts on a keyframe
            }
            baseVideo_ = v.pts;
            baseAudio_ = v.pts * 48000 / 90000;
        }
        stream = videoStream_;
        pts = av_rescale_q(v.pts - baseVideo_, AVRational{1, 90000}, stream->time_base);
        duration = av_rescale_q(90000 / static_cast<int64_t>(config_.fps ? config_.fps : 60), AVRational{1, 90000},
                                stream->time_base);
        keyframe = v.keyframe;
        data = &v.data;
    } else {
        const auto& a = *item.audio;
        if (!audioStream_ || baseVideo_ < 0 || a.pts < baseAudio_) {
            return true; // no audio stream, or before the first video frame
        }
        stream = audioStream_;
        pts = av_rescale_q(a.pts - baseAudio_, AVRational{1, 48000}, stream->time_base);
        duration = av_rescale_q(a.duration, AVRational{1, 48000}, stream->time_base);
        keyframe = true;
        data = &a.data;
    }
    if (data->empty() || av_new_packet(packet_, static_cast<int>(data->size())) < 0) {
        return true;
    }
    std::memcpy(packet_->data, data->data(), data->size());
    packet_->pts = packet_->dts = pts;
    packet_->duration = duration;
    packet_->stream_index = stream->index;
    if (keyframe) {
        packet_->flags |= AV_PKT_FLAG_KEY;
    }
    const int rc = av_interleaved_write_frame(context_, packet_);
    av_packet_unref(packet_);
    if (rc < 0) {
        spdlog::warn("Stream send failed: {}", avError(rc));
        return false;
    }
    if (item.video) {
        frames_.fetch_add(1);
    }
    const int64_t pos = avio_tell(context_->pb);
    const uint64_t wrote = pos > wirePos_ ? static_cast<uint64_t>(pos - wirePos_) : 0;
    wirePos_ = std::max(wirePos_, pos);
    std::lock_guard lock(statsMutex_);
    const int64_t now = clock::nowTicks();
    sent_.emplace_back(now, wrote);
    while (!sent_.empty() && now - sent_.front().first > clock::frequency() * 2) {
        sent_.pop_front();
    }
    return true;
}

void StreamOutput::run() {
    SetThreadDescription(GetCurrentThread(), L"dk-stream");
    // The stream header carries the H.264 parameter sets: wait for the encoder's first keyframe (a frame
    // or two after start).
    for (int i = 0; i < 100 && headers_ && headers_().empty(); ++i) {
        std::unique_lock lock(mutex_);
        if (cv_.wait_for(lock, std::chrono::milliseconds(30), [this] { return stopping_; })) {
            setState("ended");
            return;
        }
    }
    bool everConnected = false;
    int attempts = 0;
    std::string lastError; // stays on screen across retries instead of flickering
    for (;;) {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) {
                break;
            }
        }
        setState(everConnected ? "reconnecting" : "connecting", lastError);
        std::string error;
        if (!connect(error)) {
            ++attempts;
            if (!everConnected && attempts >= kMaxConnectAttempts) {
                setState("failed", error + " Check the server address and stream key.");
                return;
            }
            lastError = error;
            setState(everConnected ? "reconnecting" : "connecting", lastError);
            std::unique_lock lock(mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(kRetryMs), [this] { return stopping_; });
            continue;
        }
        if (everConnected) {
            reconnects_.fetch_add(1);
        }
        everConnected = true;
        attempts = 0;
        lastError.clear();
        {
            // Start the connection on a fresh keyframe rather than up to 2 s of stale queue.
            std::lock_guard lock(mutex_);
            queue_.clear();
            waitForKeyframe_ = true;
        }
        if (requestKeyframe_) {
            requestKeyframe_();
        }
        spdlog::info("Stream connected to {}", server_);
        setState("live");

        bool lost = false;
        for (;;) {
            Item item;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty()) {
                    break; // stopping, everything sent
                }
                item = std::move(queue_.front());
                queue_.pop_front();
            }
            if (!send(item)) {
                lost = true;
                break;
            }
        }
        disconnect();
        if (!lost) {
            break;
        }
        lastError = "Connection lost.";
        setState("reconnecting", lastError);
    }
    setState("ended");
}

StreamOutput::Stats StreamOutput::stats() {
    Stats s;
    std::lock_guard lock(statsMutex_);
    s.state = state_;
    s.error = error_;
    s.seconds = liveSinceTicks_ ? clock::ticksToSeconds(clock::nowTicks() - liveSinceTicks_) : 0.0;
    if (sent_.size() > 1) {
        uint64_t bytes = 0;
        for (const auto& [t, b] : sent_) {
            bytes += b;
        }
        const double span = clock::ticksToSeconds(sent_.back().first - sent_.front().first);
        s.kbps = span > 0.2 ? bytes * 8.0 / 1000.0 / span : 0.0;
    }
    s.frames = frames_.load();
    s.dropped = dropped_.load();
    s.reconnects = reconnects_.load();
    return s;
}

} // namespace dk::output
