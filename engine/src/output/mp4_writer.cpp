#include "output/mp4_writer.h"

#include "common/strings.h"

#include <spdlog/spdlog.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
}

#include <cstring>

namespace dk::output {

namespace {

constexpr AVRational kTimeBase90k{1, 90000};

std::string avError(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

} // namespace

Mp4Writer::~Mp4Writer() { close(); }

bool Mp4Writer::isOpen() const {
    std::lock_guard lock(mutex_);
    return context_ != nullptr;
}

bool Mp4Writer::open(const std::filesystem::path& path, encode::Codec codec, uint32_t width, uint32_t height,
                     uint32_t fps, const std::vector<uint8_t>& headers, const std::vector<AudioStreamInfo>& audio,
                     std::string& error, Mode mode) {
    close();
    std::lock_guard lock(mutex_);
    const std::string utf8Path = toUtf8(path.wstring()); // FFmpeg's file protocol takes UTF-8 on Windows
    int rc = avformat_alloc_output_context2(&context_, nullptr, "mp4", utf8Path.c_str());
    if (rc < 0 || !context_) {
        error = "Could not create MP4 muxer: " + avError(rc);
        return false;
    }
    stream_ = avformat_new_stream(context_, nullptr);
    stream_->time_base = kTimeBase90k;
    stream_->avg_frame_rate = AVRational{static_cast<int>(fps), 1};

    AVCodecParameters* par = stream_->codecpar;
    par->codec_type = AVMEDIA_TYPE_VIDEO;
    par->codec_id = codec == encode::Codec::HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    par->width = static_cast<int>(width);
    par->height = static_cast<int>(height);
    par->format = AV_PIX_FMT_YUV420P;
    par->color_range = AVCOL_RANGE_MPEG;
    par->color_primaries = AVCOL_PRI_BT709;
    par->color_trc = AVCOL_TRC_BT709;
    par->color_space = AVCOL_SPC_BT709;
    if (!headers.empty()) {
        // Annex B SPS/PPS: the MP4 muxer converts them to avcC/hvcC.
        par->extradata = static_cast<uint8_t*>(av_mallocz(headers.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        std::memcpy(par->extradata, headers.data(), headers.size());
        par->extradata_size = static_cast<int>(headers.size());
    }

    audioStreams_.clear();
    for (size_t i = 0; i < audio.size(); ++i) {
        AVStream* s = avformat_new_stream(context_, nullptr);
        s->time_base = AVRational{1, 48000};
        AVCodecParameters* ap = s->codecpar;
        ap->codec_type = AVMEDIA_TYPE_AUDIO;
        ap->codec_id = AV_CODEC_ID_AAC;
        ap->profile = AV_PROFILE_AAC_LOW;
        ap->sample_rate = 48000;
        av_channel_layout_default(&ap->ch_layout, 2);
        ap->bit_rate = audio[i].bitrate;
        ap->frame_size = 1024;
        ap->initial_padding = audio[i].initialPadding;
        if (!audio[i].extradata.empty()) {
            ap->extradata = static_cast<uint8_t*>(av_mallocz(audio[i].extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
            std::memcpy(ap->extradata, audio[i].extradata.data(), audio[i].extradata.size());
            ap->extradata_size = static_cast<int>(audio[i].extradata.size());
        }
        // Players pick the first track (the mix); editors see every track by name.
        s->disposition = i == 0 ? AV_DISPOSITION_DEFAULT : 0;
        av_dict_set(&s->metadata, "handler_name", audio[i].name.c_str(), 0);
        av_dict_set(&s->metadata, "title", audio[i].name.c_str(), 0);
        audioStreams_.push_back(s);
    }

    rc = avio_open(&context_->pb, utf8Path.c_str(), AVIO_FLAG_WRITE);
    if (rc < 0) {
        error = "Could not create the recording file: " + avError(rc);
        avformat_free_context(context_);
        context_ = nullptr;
        return false;
    }

    AVDictionary* options = nullptr;
    // delay_moov: the header waits for the first fragment, when every track's start time is known, so it
    // can carry the AAC encoder delay as an edit list (otherwise players play the 21 ms of priming and
    // audio lands late). A crash in the first two seconds loses only those two seconds.
    av_dict_set(&options, "movflags",
                mode == Mode::Fragmented ? "frag_keyframe+delay_moov+default_base_moof" : "+faststart", 0);
    rc = avformat_write_header(context_, &options);
    av_dict_free(&options);
    if (rc < 0) {
        error = "Could not start the MP4: " + avError(rc);
        avio_closep(&context_->pb);
        avformat_free_context(context_);
        context_ = nullptr;
        return false;
    }
    headerWritten_ = true;
    packet_ = av_packet_alloc();
    frameDuration90k_ = 90000 / static_cast<int64_t>(fps == 0 ? 60 : fps);
    return true;
}

bool Mp4Writer::write(const encode::EncodedPacket& packet, int64_t shift90k) {
    std::lock_guard lock(mutex_);
    if (!context_ || packet.data.empty()) {
        return false;
    }
    if (av_new_packet(packet_, static_cast<int>(packet.data.size())) < 0) {
        return false;
    }
    std::memcpy(packet_->data, packet.data.data(), packet.data.size());
    packet_->pts = av_rescale_q(packet.pts - shift90k, kTimeBase90k, stream_->time_base);
    packet_->dts = packet_->pts; // no B-frames
    packet_->duration = av_rescale_q(frameDuration90k_, kTimeBase90k, stream_->time_base);
    packet_->stream_index = stream_->index;
    if (packet.keyframe) {
        packet_->flags |= AV_PKT_FLAG_KEY;
    }
    return writeLocked(packet_);
}

bool Mp4Writer::writeAudio(size_t track, const encode::AudioPacket& packet, int64_t shift48k) {
    std::lock_guard lock(mutex_);
    if (!context_ || track >= audioStreams_.size() || packet.data.empty()) {
        return false;
    }
    if (av_new_packet(packet_, static_cast<int>(packet.data.size())) < 0) {
        return false;
    }
    std::memcpy(packet_->data, packet.data.data(), packet.data.size());
    AVStream* s = audioStreams_[track];
    packet_->pts = av_rescale_q(packet.pts - shift48k, AVRational{1, 48000}, s->time_base);
    packet_->dts = packet_->pts;
    packet_->duration = av_rescale_q(packet.duration, AVRational{1, 48000}, s->time_base);
    packet_->stream_index = s->index;
    packet_->flags |= AV_PKT_FLAG_KEY;
    return writeLocked(packet_);
}

bool Mp4Writer::writeLocked(AVPacket* packet) {
    // Interleaved: video and audio arrive from different threads, a little out of order.
    const int rc = av_interleaved_write_frame(context_, packet);
    av_packet_unref(packet);
    if (rc < 0) {
        spdlog::error("MP4 write failed: {}", avError(rc));
        return false;
    }
    return true;
}

bool Mp4Writer::close() {
    std::lock_guard lock(mutex_);
    if (!context_) {
        return true;
    }
    bool ok = true;
    if (headerWritten_) {
        ok = av_write_trailer(context_) >= 0;
    }
    avio_closep(&context_->pb);
    avformat_free_context(context_);
    context_ = nullptr;
    stream_ = nullptr;
    audioStreams_.clear();
    av_packet_free(&packet_);
    headerWritten_ = false;
    return ok;
}

bool remuxToFaststart(const std::filesystem::path& input, const std::filesystem::path& output, std::string& error) {
    const std::string in = toUtf8(input.wstring());
    const std::string out = toUtf8(output.wstring());
    AVFormatContext* ic = nullptr;
    AVFormatContext* oc = nullptr;
    AVPacket* pkt = av_packet_alloc();
    bool ok = false;

    do {
        int rc = avformat_open_input(&ic, in.c_str(), nullptr, nullptr);
        if (rc < 0) {
            error = "open input: " + avError(rc);
            break;
        }
        if ((rc = avformat_find_stream_info(ic, nullptr)) < 0) {
            error = "stream info: " + avError(rc);
            break;
        }
        if ((rc = avformat_alloc_output_context2(&oc, nullptr, "mp4", out.c_str())) < 0) {
            error = "output: " + avError(rc);
            break;
        }
        for (unsigned i = 0; i < ic->nb_streams; ++i) {
            AVStream* os = avformat_new_stream(oc, nullptr);
            avcodec_parameters_copy(os->codecpar, ic->streams[i]->codecpar);
            os->codecpar->codec_tag = 0;
            os->time_base = ic->streams[i]->time_base;
            os->avg_frame_rate = ic->streams[i]->avg_frame_rate;
            os->disposition = ic->streams[i]->disposition;
            av_dict_copy(&os->metadata, ic->streams[i]->metadata, 0); // track names
        }
        if ((rc = avio_open(&oc->pb, out.c_str(), AVIO_FLAG_WRITE)) < 0) {
            error = "create output: " + avError(rc);
            break;
        }
        AVDictionary* options = nullptr;
        av_dict_set(&options, "movflags", "+faststart", 0);
        rc = avformat_write_header(oc, &options);
        av_dict_free(&options);
        if (rc < 0) {
            error = "header: " + avError(rc);
            break;
        }
        while ((rc = av_read_frame(ic, pkt)) >= 0) {
            av_packet_rescale_ts(pkt, ic->streams[pkt->stream_index]->time_base,
                                 oc->streams[pkt->stream_index]->time_base);
            pkt->pos = -1;
            if (av_interleaved_write_frame(oc, pkt) < 0) {
                av_packet_unref(pkt);
                break;
            }
            av_packet_unref(pkt);
        }
        ok = av_write_trailer(oc) >= 0;
        if (!ok) {
            error = "trailer";
        }
    } while (false);

    if (oc) {
        if (oc->pb) {
            avio_closep(&oc->pb);
        }
        avformat_free_context(oc);
    }
    if (ic) {
        avformat_close_input(&ic);
    }
    av_packet_free(&pkt);
    return ok;
}

} // namespace dk::output
