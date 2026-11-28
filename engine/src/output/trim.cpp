#include "output/trim.h"

#include "common/strings.h"

#include <algorithm>
#include <limits>
#include <system_error>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/mathematics.h>
}

#include <spdlog/spdlog.h>

namespace dk::output {

namespace {

std::string avError(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

double seconds(int64_t ts, AVRational tb) { return ts == AV_NOPTS_VALUE ? 0.0 : ts * av_q2d(tb); }

} // namespace

std::filesystem::path trimmedPath(const std::filesystem::path& input) {
    const auto folder = input.parent_path();
    const std::wstring stem = input.stem().wstring();
    for (int n = 1; n < 1000; ++n) {
        const std::wstring suffix = n == 1 ? L" (trimmed)" : L" (trimmed " + std::to_wstring(n) + L")";
        auto candidate = folder / (stem + suffix + L".mp4");
        std::error_code ec;
        if (!std::filesystem::exists(candidate, ec)) {
            return candidate;
        }
    }
    return folder / (stem + L" (trimmed).mp4");
}

bool trimFile(const std::filesystem::path& input, const std::filesystem::path& output, double startSec, double endSec,
              TrimResult& result, std::string& error) {
    if (!(startSec >= 0.0) || !(endSec > startSec)) {
        error = "The end must come after the start.";
        return false;
    }
    std::error_code ec;
    if (std::filesystem::equivalent(input, output, ec)) {
        error = "The trimmed copy can't replace the original.";
        return false;
    }
    const auto part = std::filesystem::path(output).concat(L".part");
    const std::string in = toUtf8(input.wstring());
    const std::string out = toUtf8(part.wstring());

    AVFormatContext* ic = nullptr;
    AVFormatContext* oc = nullptr;
    AVPacket* pkt = av_packet_alloc();
    bool ok = false;
    do {
        int rc = avformat_open_input(&ic, in.c_str(), nullptr, nullptr);
        if (rc < 0) {
            error = "The recording couldn't be opened (" + avError(rc) + ").";
            break;
        }
        if ((rc = avformat_find_stream_info(ic, nullptr)) < 0) {
            error = "The recording couldn't be read (" + avError(rc) + ").";
            break;
        }
        const int video = av_find_best_stream(ic, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (video < 0) {
            error = "The recording has no video track.";
            break;
        }
        const double duration = ic->duration > 0 ? ic->duration / static_cast<double>(AV_TIME_BASE) : 0.0;
        if (duration > 0 && startSec >= duration) {
            error = "The start is past the end of the recording.";
            break;
        }
        if ((rc = avformat_alloc_output_context2(&oc, nullptr, "mp4", out.c_str())) < 0) {
            error = "The trimmed file couldn't be created (" + avError(rc) + ").";
            break;
        }
        std::vector<int> map(ic->nb_streams, -1); // input stream -> output stream (video and audio only)
        for (unsigned i = 0; i < ic->nb_streams; ++i) {
            const auto type = ic->streams[i]->codecpar->codec_type;
            if (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO) {
                continue;
            }
            AVStream* os = avformat_new_stream(oc, nullptr);
            avcodec_parameters_copy(os->codecpar, ic->streams[i]->codecpar);
            os->codecpar->codec_tag = 0;
            os->time_base = ic->streams[i]->time_base;
            os->avg_frame_rate = ic->streams[i]->avg_frame_rate;
            os->disposition = ic->streams[i]->disposition;
            av_dict_copy(&os->metadata, ic->streams[i]->metadata, 0); // track names
            map[i] = os->index;
        }
        // Lands on the keyframe at or before the start.
        const AVRational vtb = ic->streams[video]->time_base;
        const int64_t seekTs = av_rescale_q(static_cast<int64_t>(startSec * AV_TIME_BASE), AV_TIME_BASE_Q, vtb);
        if ((rc = av_seek_frame(ic, video, seekTs, AVSEEK_FLAG_BACKWARD)) < 0) {
            error = "The recording can't be cut there (" + avError(rc) + ").";
            break;
        }
        if ((rc = avio_open(&oc->pb, out.c_str(), AVIO_FLAG_WRITE)) < 0) {
            error = "The trimmed file couldn't be written (" + avError(rc) + ").";
            break;
        }
        oc->avoid_negative_ts = AVFMT_AVOID_NEG_TS_MAKE_ZERO;
        AVDictionary* options = nullptr;
        av_dict_set(&options, "movflags", "+faststart", 0);
        rc = avformat_write_header(oc, &options);
        av_dict_free(&options);
        if (rc < 0) {
            error = "The trimmed file couldn't be written (" + avError(rc) + ").";
            break;
        }

        double cutStart = -1.0; // source time of the first video keyframe copied
        double lastEnd = 0.0;
        std::vector<bool> done(ic->nb_streams, false);
        bool failed = false;
        auto allDone = [&] {
            for (size_t i = 0; i < map.size(); ++i) {
                if (map[i] >= 0 && !done[i]) {
                    return false;
                }
            }
            return true;
        };
        auto timeOf = [&](const AVPacket* p) {
            const int64_t ts = p->pts != AV_NOPTS_VALUE ? p->pts : p->dts;
            return seconds(ts, ic->streams[p->stream_index]->time_base);
        };
        // Copies one packet once cutStart is known. Consumes (unrefs) it.
        auto copy = [&](AVPacket* p) {
            const int si = p->stream_index;
            const AVRational tb = ic->streams[si]->time_base;
            const double t = timeOf(p);
            if (done[si] || t < cutStart - 1e-6) { // finished, or audio from before the keyframe
                av_packet_unref(p);
                return;
            }
            if (t >= endSec) {
                done[si] = true;
                av_packet_unref(p);
                return;
            }
            const int64_t shift = av_rescale_q(static_cast<int64_t>(cutStart * AV_TIME_BASE), AV_TIME_BASE_Q, tb);
            if (p->pts != AV_NOPTS_VALUE) {
                p->pts -= shift;
            }
            if (p->dts != AV_NOPTS_VALUE) {
                p->dts -= shift;
            }
            if (si == video) {
                lastEnd = std::max(lastEnd, t + seconds(p->duration, tb));
            }
            p->stream_index = map[si];
            av_packet_rescale_ts(p, tb, oc->streams[map[si]]->time_base);
            p->pos = -1;
            if (av_interleaved_write_frame(oc, p) < 0) {
                failed = true;
            }
            av_packet_unref(p);
        };
        // MP4 stores tracks in interleaved chunks, so audio just after the cut can come before the video
        // keyframe that decides where the cut is. Hold it until then.
        std::vector<AVPacket*> held;
        while (!failed && (rc = av_read_frame(ic, pkt)) >= 0) {
            const int si = pkt->stream_index;
            if (si < 0 || si >= static_cast<int>(map.size()) || map[si] < 0) {
                av_packet_unref(pkt);
                continue;
            }
            if (cutStart < 0.0) {
                if (si != video || !(pkt->flags & AV_PKT_FLAG_KEY)) {
                    if (si != video && held.size() < 4096) {
                        held.push_back(av_packet_clone(pkt));
                    }
                    av_packet_unref(pkt);
                    continue;
                }
                cutStart = timeOf(pkt); // the first video keyframe copied
                copy(pkt);
                for (AVPacket* h : held) {
                    copy(h);
                    av_packet_free(&h);
                }
                held.clear();
            } else {
                copy(pkt);
            }
            if (allDone()) {
                break;
            }
        }
        for (AVPacket* h : held) {
            av_packet_free(&h);
        }
        if (failed) {
            error = "Writing the trimmed file failed (is the disk full?).";
            break;
        }
        if (cutStart < 0.0) {
            error = "No video between those times.";
            break;
        }
        if (av_write_trailer(oc) < 0) {
            error = "Finishing the trimmed file failed.";
            break;
        }
        result.start = cutStart;
        result.end = std::min(endSec, lastEnd > 0 ? lastEnd : endSec);
        result.seconds = result.end - result.start;
        ok = true;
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

    if (ok) {
        std::filesystem::rename(part, output, ec);
        if (ec) {
            error = "The trimmed file couldn't be saved (" + ec.message() + ").";
            ok = false;
        }
    }
    if (!ok) {
        std::filesystem::remove(part, ec);
        spdlog::warn("Trim failed: {}", error);
        return false;
    }
    result.path = output;
    spdlog::info("Trimmed {:.2f}-{:.2f} s into {}", result.start, result.end, toUtf8(output.filename().wstring()));
    return true;
}

} // namespace dk::output
