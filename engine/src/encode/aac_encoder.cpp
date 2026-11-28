#include "encode/aac_encoder.h"

#include <spdlog/spdlog.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <cstring>

namespace dk::encode {

namespace {
constexpr int kRate = 48000;
} // namespace

AacEncoder::~AacEncoder() {
    av_packet_free(&packet_);
    av_frame_free(&frame_);
    avcodec_free_context(&context_);
}

bool AacEncoder::open(int bitrate, std::string& error) {
    static const bool quiet = [] {
        av_log_set_level(AV_LOG_WARNING); // the AAC encoder prints statistics at INFO on close
        return true;
    }();
    (void)quiet;
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        error = "No AAC encoder available.";
        return false;
    }
    context_ = avcodec_alloc_context3(codec);
    context_->sample_fmt = AV_SAMPLE_FMT_FLTP;
    context_->sample_rate = kRate;
    context_->bit_rate = bitrate;
    context_->time_base = AVRational{1, kRate};
    context_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER; // AudioSpecificConfig in extradata, no ADTS headers
    av_channel_layout_default(&context_->ch_layout, 2);
    const int rc = avcodec_open2(context_, codec, nullptr);
    if (rc < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(rc, text, sizeof(text));
        error = std::string("Could not open the AAC encoder: ") + text;
        avcodec_free_context(&context_);
        return false;
    }
    frame_ = av_frame_alloc();
    frame_->format = AV_SAMPLE_FMT_FLTP;
    frame_->sample_rate = kRate;
    frame_->nb_samples = context_->frame_size; // 1024
    av_channel_layout_copy(&frame_->ch_layout, &context_->ch_layout);
    if (av_frame_get_buffer(frame_, 0) < 0) {
        error = "Out of memory for audio frames.";
        return false;
    }
    packet_ = av_packet_alloc();
    bitrate_ = bitrate;
    return true;
}

std::vector<uint8_t> AacEncoder::extradata() const {
    if (!context_ || !context_->extradata) {
        return {};
    }
    return {context_->extradata, context_->extradata + context_->extradata_size};
}

int AacEncoder::initialPadding() const noexcept { return context_ ? context_->initial_padding : 0; }

void AacEncoder::encode(const float* interleaved, int frames, int64_t pts, std::vector<AudioPacket>& out) {
    if (!context_ || frames <= 0) {
        return;
    }
    if (!started_) {
        started_ = true;
        nextPts_ = pts;
    }
    const size_t base = left_.size();
    left_.resize(base + frames);
    right_.resize(base + frames);
    for (int i = 0; i < frames; ++i) {
        left_[base + i] = interleaved[i * 2];
        right_[base + i] = interleaved[i * 2 + 1];
    }
    const size_t frameSize = static_cast<size_t>(context_->frame_size);
    while (left_.size() >= frameSize) {
        sendFrame(out);
    }
}

void AacEncoder::sendFrame(std::vector<AudioPacket>& out) {
    const int n = std::min<int>(context_->frame_size, static_cast<int>(left_.size()));
    if (av_frame_make_writable(frame_) < 0) {
        return;
    }
    frame_->nb_samples = n;
    std::memcpy(frame_->data[0], left_.data(), n * sizeof(float));
    std::memcpy(frame_->data[1], right_.data(), n * sizeof(float));
    frame_->pts = nextPts_;
    nextPts_ += n;
    left_.erase(left_.begin(), left_.begin() + n);
    right_.erase(right_.begin(), right_.begin() + n);
    if (avcodec_send_frame(context_, frame_) >= 0) {
        receive(out);
    }
}

void AacEncoder::receive(std::vector<AudioPacket>& out) {
    while (avcodec_receive_packet(context_, packet_) >= 0) {
        AudioPacket p;
        p.data.assign(packet_->data, packet_->data + packet_->size);
        p.pts = packet_->pts;
        p.duration = packet_->duration > 0 ? packet_->duration : context_->frame_size;
        out.push_back(std::move(p));
        av_packet_unref(packet_);
    }
}

void AacEncoder::flush(std::vector<AudioPacket>& out) {
    if (!context_ || !started_) {
        return;
    }
    if (!left_.empty()) {
        sendFrame(out); // the final, short frame
    }
    if (avcodec_send_frame(context_, nullptr) >= 0) {
        receive(out);
    }
}

} // namespace dk::encode
