#include "output/encode_session.h"

#include "encode/annexb.h"

#include <spdlog/spdlog.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace dk::output {

EncodeSession::~EncodeSession() { stop(); }

bool EncodeSession::start(ID3D11Device1* device, const Params& params, std::string& error) {
    device_ = device;
    device_->GetImmediateContext(&context_);
    config_ = params.encoder;

    encoder_ = encode::createEncoderForVendor(params.vendorId);
    if (!encoder_->open(device, config_, error)) {
        encoder_.reset();
        return false;
    }
    encoderRetainsInputs_ = encoder_->retainsInputs();
    if (encoderRetainsInputs_) {
        encoder_->setInputReleased([this](ID3D11Texture2D* texture) { releaseSlot(texture); });
    }

    // 6 frames (100 ms at 60 fps) absorbs an encoder's slow first frames, e.g. a dGPU waking from idle.
    // Media Foundation encoders also hold up to 3 frames while they read them.
    slots_.clear();
    slots_.resize(6);
    for (auto& slot : slots_) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = config_.width;
        td.Height = config_.height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        // The video processor renders into it. Encoders that read it directly (Media Foundation) may sample
        // it in a shader, so add SRV binding where the GPU supports NV12 SRVs.
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &slot.texture))) {
            td.BindFlags = D3D11_BIND_RENDER_TARGET;
            device->CreateTexture2D(&td, nullptr, &slot.texture);
        }
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        if (!slot.texture || FAILED(device->CreateQuery(&qd, &slot.fence)) ||
            !encoder_->registerInput(slot.texture.Get())) {
            error = "Could not allocate encoder input frames.";
            encoder_->close();
            encoder_.reset();
            return false;
        }
    }

    // Audio tracks. A failure here encodes video without audio rather than not at all.
    for (const auto& name : params.audioTracks) {
        auto aac = std::make_unique<encode::AacEncoder>();
        const int bitrate = audioEncoders_.empty() ? 192'000 : 160'000; // the mix gets a little more
        std::string aacError;
        if (!aac->open(bitrate, aacError)) {
            spdlog::error("Audio disabled for this session: {}", aacError);
            audioEncoders_.clear();
            audioInfo_.clear();
            break;
        }
        audioInfo_.push_back(AudioStreamInfo{name, bitrate, aac->extradata(), aac->initialPadding()});
        audioEncoders_.push_back(std::move(aac));
    }

    stopping_ = false;
    thread_ = std::thread([this] { encodeLoop(); });
    spdlog::info("Encode session started: {} {}x{} @ {} fps, {} audio track(s)", encoder_->name(), config_.width,
                 config_.height, config_.fps, audioEncoders_.size());
    return true;
}

ID3D11Texture2D* EncodeSession::acquire(int& slot) {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].busy) {
            slots_[i].busy = true;
            slot = static_cast<int>(i);
            return slots_[i].texture.Get();
        }
    }
    return nullptr;
}

void EncodeSession::releaseSlot(ID3D11Texture2D* texture) {
    std::lock_guard lock(mutex_);
    for (auto& slot : slots_) {
        if (slot.texture.Get() == texture) {
            slot.busy = false;
            return;
        }
    }
}

void EncodeSession::submit(int slot, int64_t frameIndex) {
    // The fence marks when the GPU has finished writing this NV12 frame. The encode thread waits on it.
    context_->End(slots_[slot].fence.Get());
    context_->Flush();
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(Job{slot, frameIndex * frameDuration90k()});
    }
    cv_.notify_one();
}

void EncodeSession::encodeLoop() {
    SetThreadDescription(GetCurrentThread(), L"dk-encode");
    std::vector<encode::EncodedPacket> packets;
    for (;;) {
        Job job{};
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                break; // stopping and drained
            }
            job = queue_.front();
            queue_.pop_front();
        }

        // Wait for the GPU to finish the color conversion before the encoder reads the frame.
        while (context_->GetData(slots_[job.slot].fence.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE) {
            SwitchToThread();
        }

        if (job.pts >= keyframeAt_.load()) {
            encoder_->requestKeyframe();
            keyframeAt_ = std::numeric_limits<int64_t>::max();
        }

        packets.clear();
        const bool encoded = !failed_;
        const bool ok = encoded && encoder_->encode(slots_[job.slot].texture.Get(), job.pts, packets);
        // An encoder that retains inputs hands each slot back itself (releaseSlot), once it has read it.
        if (!encoderRetainsInputs_ || !encoded) {
            std::lock_guard lock(mutex_);
            slots_[job.slot].busy = false;
        }
        if (!ok) {
            if (!failed_.exchange(true)) {
                spdlog::error("Encoder failure; frames from here on are dropped");
            }
            dropped_.fetch_add(1);
            continue;
        }
        for (auto& packet : packets) {
            emitVideo(std::move(packet));
        }
        frames_.fetch_add(1);
    }

    packets.clear();
    encoder_->flush(packets);
    for (auto& packet : packets) {
        emitVideo(std::move(packet));
    }
}

void EncodeSession::emitVideo(encode::EncodedPacket&& packet) {
    if (packet.keyframe) {
        std::lock_guard lock(headersMutex_);
        if (headers_.empty()) {
            headers_ = encoder_->headers();
            if (headers_.empty()) {
                headers_ = encode::extractParameterSets(packet.data, config_.codec);
            }
        }
    }
    lastVideoPts_ = packet.pts;
    auto shared = std::make_shared<const encode::EncodedPacket>(std::move(packet));
    std::lock_guard lock(sinkMutex_);
    for (const auto& sink : sinks_) {
        sink->onVideo(shared);
    }
}

std::vector<uint8_t> EncodeSession::videoHeaders() {
    std::lock_guard lock(headersMutex_);
    return headers_;
}

void EncodeSession::writeAudio(int64_t frame, const float* const* tracks, size_t trackCount, int frames) {
    std::lock_guard audioLock(audioMutex_);
    const size_t n = std::min(trackCount, audioEncoders_.size());
    for (size_t i = 0; i < n; ++i) {
        audioScratch_.clear();
        audioEncoders_[i]->encode(tracks[i], frames, frame, audioScratch_);
        if (audioScratch_.empty()) {
            continue;
        }
        std::lock_guard sinkLock(sinkMutex_);
        for (auto& p : audioScratch_) {
            auto shared = std::make_shared<const encode::AudioPacket>(std::move(p));
            for (const auto& sink : sinks_) {
                sink->onAudio(i, shared);
            }
        }
    }
    audioEnd_ = frame + frames;
}

void EncodeSession::addSink(std::shared_ptr<PacketSink> sink) {
    std::lock_guard lock(sinkMutex_);
    sinks_.push_back(std::move(sink));
}

void EncodeSession::removeSink(const PacketSink* sink) {
    std::lock_guard lock(sinkMutex_);
    std::erase_if(sinks_, [sink](const auto& s) { return s.get() == sink; });
}

size_t EncodeSession::sinkCount() {
    std::lock_guard lock(sinkMutex_);
    return sinks_.size();
}

void EncodeSession::stop() {
    if (!encoder_ || stopped_) {
        return;
    }
    stopped_ = true;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable()) {
        thread_.join();
    }
    {
        // The audio engine has detached by now: flush the AAC encoders' last frames.
        std::lock_guard audioLock(audioMutex_);
        for (size_t i = 0; i < audioEncoders_.size(); ++i) {
            audioScratch_.clear();
            audioEncoders_[i]->flush(audioScratch_);
            std::lock_guard sinkLock(sinkMutex_);
            for (auto& p : audioScratch_) {
                auto shared = std::make_shared<const encode::AudioPacket>(std::move(p));
                for (const auto& sink : sinks_) {
                    sink->onAudio(i, shared);
                }
            }
        }
    }
    if (encoder_) {
        encoder_->close();
    }
    spdlog::info("Encode session stopped: {} frames, {} dropped, {} lagged", frames_.load(), dropped_.load(),
                 lagged_.load());
}

} // namespace dk::output
