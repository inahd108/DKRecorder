#include "video/compositor.h"

#include "common/strings.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_map>

#include <d2d1.h>
#include <d3d11_4.h> // ID3D11Multithread
#include <d3dcompiler.h>
#include <dwrite.h>
#include <spdlog/spdlog.h>
#include <wincodec.h>

namespace dk::video {

using Microsoft::WRL::ComPtr;

namespace {

// One quad per draw from SV_VertexID (triangle strip, no vertex buffer). dst is in clip space, uv in
// texture space; colour multiplies the sample (opacity, premultiplied) or is the fill itself.
constexpr char kShaderSource[] = R"(
cbuffer Quad : register(b0) {
    float4 dst;   // left, top, right, bottom (clip space)
    float4 uv;    // u0, v0, u1, v1
    float4 color; // premultiplied
};
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut vs(uint id : SV_VertexID) {
    float2 c = float2(id & 1, id >> 1);
    VSOut o;
    o.pos = float4(lerp(dst.x, dst.z, c.x), lerp(dst.y, dst.w, c.y), 0, 1);
    o.uv = lerp(uv.xy, uv.zw, c);
    return o;
}
Texture2D tex : register(t0);
SamplerState samp : register(s0);
float4 psTexture(VSOut i) : SV_Target { return tex.Sample(samp, i.uv) * color; }
float4 psOpaque(VSOut i) : SV_Target { return float4(tex.Sample(samp, i.uv).rgb, 1) * color; }
float4 psColor(VSOut i) : SV_Target { return color; }
)";

struct QuadConstants {
    float dst[4];
    float uv[4];
    float color[4];
};
static_assert(sizeof(QuadConstants) % 16 == 0);

std::string hrText(HRESULT hr) { return fmt::format("0x{:08X}", static_cast<unsigned>(hr)); }

ComPtr<ID3DBlob> compile(const char* entry, const char* target, std::string& error) {
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> messages;
    const HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "compositor.hlsl", nullptr, nullptr, entry,
                                  target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
    if (FAILED(hr)) {
        error = "Shader " + std::string(entry) + " didn't compile: " +
                (messages ? std::string(static_cast<const char*>(messages->GetBufferPointer()), messages->GetBufferSize())
                          : hrText(hr));
        return nullptr;
    }
    return code;
}

// Premultiplied colour from ARGB, times opacity.
void premultiplied(uint32_t argb, float opacity, float out[4]) {
    const float a = ((argb >> 24) & 0xFF) / 255.0f * opacity;
    out[0] = ((argb >> 16) & 0xFF) / 255.0f * a;
    out[1] = ((argb >> 8) & 0xFF) / 255.0f * a;
    out[2] = (argb & 0xFF) / 255.0f * a;
    out[3] = a;
}

D2D1_COLOR_F d2dColor(uint32_t argb, float alphaScale = 1.0f) {
    return D2D1::ColorF(((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f, (argb & 0xFF) / 255.0f,
                        ((argb >> 24) & 0xFF) / 255.0f * alphaScale);
}

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
};

// CPU pixels (BGRA, premultiplied) for one image or text layer.
struct Pixels {
    std::vector<uint8_t> data;
    uint32_t width = 0, height = 0;
};

constexpr uint32_t kMaxLayerSide = 8192;

bool loadImage(IWICImagingFactory* wic, const std::wstring& path, uint32_t maxW, uint32_t maxH, Pixels& out,
               std::string& error) {
    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                &decoder);
    if (FAILED(hr)) {
        error = hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)
                    ? "The image file is missing"
                    : "Not an image Windows can read (" + hrText(hr) + ")";
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = decoder->GetFrame(0, &frame))) {
        error = "The image has no frames (" + hrText(hr) + ")";
        return false;
    }
    UINT w = 0;
    UINT h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0) {
        error = "The image is empty";
        return false;
    }
    ComPtr<IWICBitmapSource> source = frame;
    // Huge images are scaled down once here: nothing on the canvas needs more pixels than this.
    if (w > maxW || h > maxH) {
        const double s = std::min(static_cast<double>(maxW) / w, static_cast<double>(maxH) / h);
        const UINT sw = std::max(1u, static_cast<UINT>(w * s));
        const UINT sh = std::max(1u, static_cast<UINT>(h * s));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(source.Get(), sw, sh, WICBitmapInterpolationModeHighQualityCubic))) {
            source = scaler;
            w = sw;
            h = sh;
        }
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(hr = wic->CreateFormatConverter(&converter)) ||
        FAILED(hr = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                          0.0, WICBitmapPaletteTypeMedianCut))) {
        error = "The image couldn't be converted (" + hrText(hr) + ")";
        return false;
    }
    out.width = w;
    out.height = h;
    out.data.resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.data.size()), out.data.data()))) {
        error = "The image couldn't be decoded (" + hrText(hr) + ")";
        return false;
    }
    return true;
}

bool rasterizeText(IWICImagingFactory* wic, const SceneItem& item, float canvasW, Pixels& out, std::string& error) {
    if (item.text.empty()) {
        out.width = out.height = 0;
        return true;
    }
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1Factory> d2d;
    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()));
    if (SUCCEEDED(hr)) {
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf());
    }
    if (FAILED(hr)) {
        error = "Text drawing isn't available (" + hrText(hr) + ")";
        return false;
    }
    ComPtr<IDWriteTextFormat> format;
    hr = dwrite->CreateTextFormat(item.font.empty() ? L"Segoe UI" : item.font.c_str(), nullptr,
                                  item.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, item.fontSize, L"", &format);
    if (FAILED(hr)) {
        error = "The font couldn't be loaded (" + hrText(hr) + ")";
        return false;
    }
    const bool wrap = item.w > 0;
    format->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteTextLayout> layout;
    hr = dwrite->CreateTextLayout(item.text.c_str(), static_cast<UINT32>(item.text.size()), format.Get(),
                                  wrap ? item.w : std::max(canvasW, 1.0f) * 4.0f, 100000.0f, &layout);
    if (FAILED(hr)) {
        error = "The text couldn't be laid out (" + hrText(hr) + ")";
        return false;
    }
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    // A soft drop shadow keeps text readable over any game.
    const float shadow = std::max(1.0f, std::round(item.fontSize / 28.0f));
    const float pad = shadow * 2.0f;
    const uint32_t w = std::min(kMaxLayerSide, static_cast<uint32_t>(std::ceil(metrics.width + pad * 2)));
    const uint32_t h = std::min(kMaxLayerSide, static_cast<uint32_t>(std::ceil(metrics.height + pad * 2)));
    if (w == 0 || h == 0) {
        out.width = out.height = 0;
        return true;
    }
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(hr = wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) {
        error = "Out of memory for the text (" + hrText(hr) + ")";
        return false;
    }
    ComPtr<ID2D1RenderTarget> target;
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (FAILED(hr = d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target))) {
        error = "Text drawing failed (" + hrText(hr) + ")";
        return false;
    }
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); // ClearType needs an opaque background
    ComPtr<ID2D1SolidColorBrush> shadowBrush;
    ComPtr<ID2D1SolidColorBrush> textBrush;
    target->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.55f * (((item.color >> 24) & 0xFF) / 255.0f)), &shadowBrush);
    target->CreateSolidColorBrush(d2dColor(item.color), &textBrush);
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0, 0, 0));
    const float originX = pad - metrics.left;
    const float originY = pad - metrics.top;
    if (shadowBrush) {
        target->DrawTextLayout(D2D1::Point2F(originX + shadow, originY + shadow), layout.Get(), shadowBrush.Get());
    }
    if (textBrush) {
        target->DrawTextLayout(D2D1::Point2F(originX, originY), layout.Get(), textBrush.Get());
    }
    if (FAILED(hr = target->EndDraw())) {
        error = "Text drawing failed (" + hrText(hr) + ")";
        return false;
    }
    out.width = w;
    out.height = h;
    out.data.resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(hr = bitmap->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.data.size()), out.data.data()))) {
        error = "Text drawing failed (" + hrText(hr) + ")";
        return false;
    }
    return true;
}

std::string contentKey(const SceneItem& item) {
    switch (item.kind) {
    case SceneItem::Kind::Image: {
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(item.path, ec);
        return "img|" + toUtf8(item.path) + "|" + std::to_string(ec ? 0 : stamp.time_since_epoch().count());
    }
    case SceneItem::Kind::Text:
        return fmt::format("txt|{}|{}|{}|{}|{:08X}|{}", toUtf8(item.text), toUtf8(item.font), item.fontSize, item.bold,
                           item.color, item.w);
    default:
        return {};
    }
}

} // namespace

bool Compositor::init(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height,
                      std::string& error) {
    device_ = device;
    context_ = context;
    width_ = width;
    height_ = height;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = device->CreateTexture2D(&desc, nullptr, &canvas_);
    if (SUCCEEDED(hr)) {
        hr = device->CreateRenderTargetView(canvas_.Get(), nullptr, &canvasTarget_);
    }
    if (FAILED(hr)) {
        error = "Couldn't create the scene canvas (" + hrText(hr) + ")";
        return false;
    }

    auto vsCode = compile("vs", "vs_4_0", error);
    auto psTex = compile("psTexture", "ps_4_0", error);
    auto psOpaque = compile("psOpaque", "ps_4_0", error);
    auto psColor = compile("psColor", "ps_4_0", error);
    if (!vsCode || !psTex || !psOpaque || !psColor) {
        return false;
    }
    if (FAILED(hr = device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(hr = device->CreatePixelShader(psTex->GetBufferPointer(), psTex->GetBufferSize(), nullptr, &psTexture_)) ||
        FAILED(hr = device->CreatePixelShader(psOpaque->GetBufferPointer(), psOpaque->GetBufferSize(), nullptr,
                                              &psOpaque_)) ||
        FAILED(hr = device->CreatePixelShader(psColor->GetBufferPointer(), psColor->GetBufferSize(), nullptr, &psColor_))) {
        error = "Couldn't create the scene shaders (" + hrText(hr) + ")";
        return false;
    }

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(QuadConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; // premultiplied alpha
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(hr = device->CreateBuffer(&cb, nullptr, &constants_)) ||
        FAILED(hr = device->CreateSamplerState(&sd, &sampler_)) || FAILED(hr = device->CreateBlendState(&bd, &blend_)) ||
        FAILED(hr = device->CreateRasterizerState(&rd, &rasterizer_))) {
        error = "Couldn't create the scene render state (" + hrText(hr) + ")";
        return false;
    }
    return true;
}

std::vector<Compositor::LayerInfo> Compositor::setScene(const Scene& scene) {
    std::lock_guard prepareLock(prepareMutex_);
    ComScope com;
    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    // Reuse already-loaded content (moving a layer shouldn't decode its image again).
    std::shared_ptr<const Prepared> previous;
    {
        std::lock_guard lock(sceneMutex_);
        previous = prepared_;
    }
    std::unordered_map<std::string, const Layer*> reusable;
    // Open cameras by the id their layer asked for, so a moved or resized webcam layer keeps streaming.
    std::unordered_map<std::string, std::shared_ptr<capture::CameraCapture>> cameras;
    if (previous) {
        for (const auto& layer : previous->layers) {
            if (layer.ready && !layer.key.empty()) {
                reusable.emplace(layer.key, &layer);
            }
            if (layer.camera) {
                cameras.emplace(layer.camera->requestedId(), layer.camera);
            }
        }
    }
    std::unordered_map<std::string, std::shared_ptr<capture::CameraCapture>> usedCameras;

    auto next = std::make_shared<Prepared>();
    std::vector<LayerInfo> infos;
    for (const auto& item : scene.items) {
        Layer layer;
        layer.item = item;
        LayerInfo info;
        info.id = item.id;
        switch (item.kind) {
        case SceneItem::Kind::Capture:
            layer.ready = true;
            next->usesCapture = next->usesCapture || item.visible;
            break;
        case SceneItem::Kind::Color:
            layer.ready = true;
            break;
        case SceneItem::Kind::Camera: {
            layer.ready = true;
            if (!item.visible) {
                break; // a hidden webcam stays off (and its light with it)
            }
            std::shared_ptr<capture::CameraCapture> camera;
            if (auto it = usedCameras.find(item.device); it != usedCameras.end()) {
                camera = it->second;
            } else if (auto old = cameras.find(item.device); old != cameras.end()) {
                camera = old->second;
            } else {
                camera = std::make_shared<capture::CameraCapture>();
                if (!camera->start(item.device, device_.Get(), cameraErrors_, info.error)) {
                    camera.reset();
                }
            }
            if (camera) {
                usedCameras.emplace(item.device, camera);
                layer.camera = camera;
                uint64_t frame = 0;
                camera->view(layer.width, layer.height, frame);
            }
            break;
        }
        case SceneItem::Kind::Image:
        case SceneItem::Kind::Text: {
            layer.key = contentKey(item);
            if (auto it = reusable.find(layer.key); it != reusable.end()) {
                layer.texture = it->second->texture;
                layer.view = it->second->view;
                layer.width = it->second->width;
                layer.height = it->second->height;
                layer.ready = true;
                break;
            }
            if (!wic) {
                info.error = "Windows Imaging isn't available";
                break;
            }
            Pixels pixels;
            const bool ok = item.kind == SceneItem::Kind::Image
                                ? loadImage(wic.Get(), item.path, std::max(width_ * 2, 256u),
                                            std::max(height_ * 2, 256u), pixels, info.error)
                                : rasterizeText(wic.Get(), item, static_cast<float>(width_), pixels, info.error);
            if (!ok) {
                break;
            }
            layer.width = pixels.width;
            layer.height = pixels.height;
            if (pixels.width == 0) { // empty text: nothing to draw, not an error
                layer.ready = true;
                break;
            }
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = pixels.width;
            desc.Height = pixels.height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA data{pixels.data.data(), pixels.width * 4, 0};
            HRESULT hr = device_->CreateTexture2D(&desc, &data, &layer.texture);
            if (SUCCEEDED(hr)) {
                hr = device_->CreateShaderResourceView(layer.texture.Get(), nullptr, &layer.view);
            }
            if (FAILED(hr)) {
                info.error = "Out of GPU memory for this layer (" + hrText(hr) + ")";
                layer.texture.Reset();
                break;
            }
            layer.ready = true;
            break;
        }
        }
        info.width = layer.width;
        info.height = layer.height;
        if (!info.error.empty()) {
            spdlog::warn("Scene layer \"{}\" skipped: {}", item.id, info.error);
        }
        infos.push_back(std::move(info));
        next->layers.push_back(std::move(layer));
    }

    const bool passThrough = scene.isPassThrough();
    size_t visible = 0;
    for (const auto& item : scene.items) {
        visible += item.visible ? 1 : 0;
    }
    {
        std::lock_guard lock(sceneMutex_);
        next->version = nextVersion_++;
        prepared_ = std::move(next);
    }
    layerCount_ = visible;
    passThrough_ = passThrough;
    // Cameras no layer shows any more turn off now, on this thread (not whenever the render thread lets
    // go of the old scene). The objects live on until then, so a tick still drawing the old scene is safe.
    for (const auto& [id, camera] : cameras) {
        if (!usedCameras.contains(id)) {
            camera->stop();
        }
    }
    spdlog::info("Scene set: {} layers ({} visible){}", scene.items.size(), visible,
                 passThrough ? ", capture only (pass-through)" : "");
    return infos;
}

nlohmann::json Compositor::toJson(const std::vector<LayerInfo>& layers) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& info : layers) {
        nlohmann::json layer = {{"id", info.id}, {"width", info.width}, {"height", info.height}};
        if (!info.error.empty()) {
            layer["error"] = info.error;
        }
        out.push_back(std::move(layer));
    }
    return out;
}

ID3D11ShaderResourceView* Compositor::captureView(ID3D11Texture2D* capture, uint32_t& texW, uint32_t& texH) {
    ++useCounter_;
    for (auto& entry : captureViews_) {
        if (entry.texture == capture) {
            entry.lastUse = useCounter_;
            texW = entry.width;
            texH = entry.height;
            return entry.view.Get();
        }
    }
    D3D11_TEXTURE2D_DESC desc{};
    capture->GetDesc(&desc);
    texW = desc.Width;
    texH = desc.Height;
    if (!(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
        // Can't sample this surface directly: copy it into one we can (one extra copy per frame).
        D3D11_TEXTURE2D_DESC copyDesc{};
        if (captureCopy_) {
            captureCopy_->GetDesc(&copyDesc);
        }
        if (!captureCopy_ || copyDesc.Width != desc.Width || copyDesc.Height != desc.Height ||
            copyDesc.Format != desc.Format) {
            captureCopy_.Reset();
            captureCopyView_.Reset();
            copyDesc = desc;
            copyDesc.MipLevels = 1;
            copyDesc.ArraySize = 1;
            copyDesc.Usage = D3D11_USAGE_DEFAULT;
            copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            copyDesc.CPUAccessFlags = 0;
            copyDesc.MiscFlags = 0;
            if (FAILED(device_->CreateTexture2D(&copyDesc, nullptr, &captureCopy_)) ||
                FAILED(device_->CreateShaderResourceView(captureCopy_.Get(), nullptr, &captureCopyView_))) {
                captureCopy_.Reset();
                captureCopyView_.Reset();
                return nullptr;
            }
            if (!loggedCopyFallback_) {
                loggedCopyFallback_ = true;
                spdlog::info("Compositor: capture surface isn't sampleable, copying it per frame");
            }
        }
        context_->CopyResource(captureCopy_.Get(), capture);
        return captureCopyView_.Get();
    }
    ComPtr<ID3D11ShaderResourceView> view;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.Format = desc.Format;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(capture, &vd, &view))) {
        return nullptr;
    }
    constexpr size_t kMaxViews = 4; // the capture pool rotates through 3 surfaces
    if (captureViews_.size() >= kMaxViews) {
        auto oldest = std::min_element(captureViews_.begin(), captureViews_.end(),
                                       [](const CaptureView& a, const CaptureView& b) { return a.lastUse < b.lastUse; });
        captureViews_.erase(oldest);
    }
    captureViews_.push_back(CaptureView{capture, view, texW, texH, useCounter_});
    return view.Get();
}

void Compositor::draw(const RectF& dst, const float uv[4], const float color[4], ID3D11PixelShader* ps,
                      ID3D11ShaderResourceView* view) {
    // Whole pixels keep natural-size text and images crisp.
    const float left = std::round(dst.left);
    const float top = std::round(dst.top);
    const float right = std::round(dst.right);
    const float bottom = std::round(dst.bottom);
    if (right <= left || bottom <= top || right <= 0 || bottom <= 0 || left >= width_ || top >= height_) {
        return;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    QuadConstants q{};
    q.dst[0] = left / width_ * 2.0f - 1.0f;
    q.dst[1] = 1.0f - top / height_ * 2.0f;
    q.dst[2] = right / width_ * 2.0f - 1.0f;
    q.dst[3] = 1.0f - bottom / height_ * 2.0f;
    std::copy(uv, uv + 4, q.uv);
    std::copy(color, color + 4, q.color);
    memcpy(mapped.pData, &q, sizeof(q));
    context_->Unmap(constants_.Get(), 0);
    context_->PSSetShader(ps, nullptr, 0);
    context_->PSSetShaderResources(0, 1, &view);
    context_->Draw(4, 0);
}

uint64_t Compositor::cameraStamp(const Prepared& scene) const {
    uint64_t stamp = 0;
    uint64_t salt = 1;
    for (const auto& layer : scene.layers) {
        if (layer.camera && layer.item.visible) {
            uint32_t w = 0;
            uint32_t h = 0;
            uint64_t frame = 0;
            layer.camera->view(w, h, frame);
            stamp += frame * salt;
            salt = salt * 1000003u + 7u;
        }
    }
    return stamp;
}

ID3D11Texture2D* Compositor::render(ID3D11Texture2D* capture, const RECT& srcRect, uint64_t captureFrameId,
                                    bool& readCapture) {
    readCapture = false;
    std::shared_ptr<const Prepared> scene;
    {
        std::lock_guard lock(sceneMutex_);
        scene = prepared_;
    }
    if (!scene || !canvas_) {
        return nullptr;
    }
    const bool hasCapture = scene->usesCapture && capture;
    const uint64_t cameras = cameraStamp(*scene);
    const bool dirty = scene->version != renderedVersion_ || hasCapture != renderedHadCapture_ ||
                       cameras != renderedCameraStamp_ ||
                       (hasCapture && (captureFrameId != renderedFrame_ || srcRect.left != renderedSrc_.left ||
                                       srcRect.top != renderedSrc_.top || srcRect.right != renderedSrc_.right ||
                                       srcRect.bottom != renderedSrc_.bottom));
    if (!dirty) {
        return canvas_.Get(); // nothing new: the canvas already holds this frame
    }

    // The encoder MFTs share this context from their own threads: hold the device lock across the whole
    // state setup + draws so nothing interleaves.
    ComPtr<ID3D11Multithread> multithread;
    context_.As(&multithread);
    if (multithread) {
        multithread->Enter();
    }
    const float black[4] = {0, 0, 0, 1};
    context_->ClearRenderTargetView(canvasTarget_.Get(), black);
    ID3D11RenderTargetView* target = canvasTarget_.Get();
    context_->OMSetRenderTargets(1, &target, nullptr);
    const float blendFactor[4] = {0, 0, 0, 0};
    context_->OMSetBlendState(blend_.Get(), blendFactor, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_), 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->RSSetState(rasterizer_.Get());
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    ID3D11Buffer* cb = constants_.Get();
    context_->VSSetConstantBuffers(0, 1, &cb);
    context_->PSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* sampler = sampler_.Get();
    context_->PSSetSamplers(0, 1, &sampler);

    const float cw = static_cast<float>(width_);
    const float ch = static_cast<float>(height_);
    for (const auto& layer : scene->layers) {
        const SceneItem& item = layer.item;
        if (!item.visible || !layer.ready || item.opacity <= 0.0f) {
            continue;
        }
        float color[4];
        switch (item.kind) {
        case SceneItem::Kind::Capture: {
            if (!capture) {
                break;
            }
            uint32_t texW = 0;
            uint32_t texH = 0;
            ID3D11ShaderResourceView* view = captureView(capture, texW, texH);
            if (!view || texW == 0 || texH == 0) {
                break;
            }
            const float srcW = static_cast<float>(srcRect.right - srcRect.left);
            const float srcH = static_cast<float>(srcRect.bottom - srcRect.top);
            const float uv[4] = {srcRect.left / static_cast<float>(texW), srcRect.top / static_cast<float>(texH),
                                 srcRect.right / static_cast<float>(texW), srcRect.bottom / static_cast<float>(texH)};
            const float o = item.opacity;
            const float tint[4] = {o, o, o, o};
            draw(layoutItem(item, srcW, srcH, cw, ch), uv, tint, psOpaque_.Get(), view);
            readCapture = true;
            break;
        }
        case SceneItem::Kind::Image:
        case SceneItem::Kind::Text: {
            if (!layer.view) {
                break;
            }
            const float uv[4] = {0, 0, 1, 1};
            const float o = item.opacity;
            const float tint[4] = {o, o, o, o};
            draw(layoutItem(item, static_cast<float>(layer.width), static_cast<float>(layer.height), cw, ch), uv, tint,
                 psTexture_.Get(), layer.view.Get());
            break;
        }
        case SceneItem::Kind::Color: {
            premultiplied(item.fill, item.opacity, color);
            const float uv[4] = {0, 0, 1, 1};
            draw(layoutItem(item, 0, 0, cw, ch), uv, color, psColor_.Get(), nullptr);
            break;
        }
        case SceneItem::Kind::Camera: {
            if (!layer.camera) {
                break;
            }
            uint32_t w = 0;
            uint32_t h = 0;
            uint64_t frame = 0;
            const auto view = layer.camera->view(w, h, frame);
            if (!view || w == 0 || h == 0) {
                break; // no picture yet
            }
            const float uv[4] = {item.mirror ? 1.0f : 0.0f, 0.0f, item.mirror ? 0.0f : 1.0f, 1.0f};
            const float o = item.opacity;
            const float tint[4] = {o, o, o, o};
            draw(layoutItem(item, static_cast<float>(w), static_cast<float>(h), cw, ch), uv, tint, psOpaque_.Get(),
                 view.Get());
            break;
        }
        }
    }
    // Unbind so the canvas can be read (scaler, preview) and the capture surface isn't held by the pipeline.
    ID3D11ShaderResourceView* noView = nullptr;
    context_->PSSetShaderResources(0, 1, &noView);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    if (multithread) {
        multithread->Leave();
    }

    renderedVersion_ = scene->version;
    renderedCameraStamp_ = cameras;
    renderedHadCapture_ = hasCapture;
    renderedFrame_ = captureFrameId;
    renderedSrc_ = srcRect;
    return canvas_.Get();
}

} // namespace dk::video
