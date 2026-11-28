// stressgame: a reproducible, GPU-bound workload for DKRecorder benchmarks.
//
// It renders a full-screen pixel shader with a fixed per-pixel cost, uncapped, through a flip-model
// swapchain (with tearing where supported), so it behaves like a modern borderless game. The window
// title shows the live fps. Run it under PresentMon with and without a recorder to measure the
// recorder's cost.
//
//   stressgame.exe [--width 1920] [--height 1080] [--load 1024] [--borderless] [--vsync] [--duration 60]
//
// --load sets shader iterations per pixel (higher = heavier GPU load). --duration exits after N seconds.
// Pick a load that keeps the GPU near 100% busy at 150-300 fps. Lighter loads run at thousands of fps and
// end up measuring present and copy overhead (on hybrid laptops, the iGPU copy) instead of the game.
//
// --sync turns it into an A/V sync test pattern: black frames at vsync, and once per second a 50 ms white
// flash with a 50 ms 1 kHz beep started on the same frame (low-latency WASAPI). Record it and compare
// flash and beep onsets in the file (bench/av-sync.ps1). --quiet plays the beep at -50 dBFS.

#include <audioclient.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <shellapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <thread>

using Microsoft::WRL::ComPtr;

// Ask hybrid-graphics drivers to run us on the high-performance GPU, as real games do.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace {

struct Options {
    int width = 1920;
    int height = 1080;
    int load = 1024;
    bool borderless = false;
    bool vsync = false;
    bool sync = false;
    bool background = false; // open behind other windows without taking focus (Windows may throttle it)
    bool corner = false;     // a small always-visible tile in the screen's bottom-right corner, no focus taken
    bool pulse = false;
    double durationSec = 0.0;
};

std::atomic<bool> g_beep{false};
std::atomic<bool> g_audioStop{false};
float g_beepLevel = 0.1f; // -20 dBFS: detectable, not loud. --quiet: -50 dBFS, still clear in a loopback recording
FILE* g_syncLog = nullptr; // %TEMP%\stressgame-sync.csv: QPC timestamps of flashes and beeps

int64_t qpcNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void logSync(const char* what, int64_t qpc, int64_t extra) {
    if (g_syncLog) {
        fprintf(g_syncLog, "%s,%lld,%lld\n", what, static_cast<long long>(qpc), static_cast<long long>(extra));
        fflush(g_syncLog);
    }
}

// Plays silence continuously, and a 50 ms 1 kHz beep whenever g_beep is raised. The shared-mode buffer
// is 20 ms, so a beep reaches the Windows audio engine within about one buffer of the request.
void beepThread() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
        return;
    }
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = 2;
    f.Format.nSamplesPerSec = 48000;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = 8;
    f.Format.nAvgBytesPerSec = 48000 * 8;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    f.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 bufferFrames = 0;
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                  200'000, 0, &f.Format, nullptr)) ||
        FAILED(client->GetBufferSize(&bufferFrames)) || FAILED(client->GetService(IID_PPV_ARGS(&render))) ||
        FAILED(client->SetEventHandle(event)) || FAILED(client->Start())) {
        return;
    }
    int beepLeft = 0;
    double phase = 0.0;
    while (!g_audioStop) {
        WaitForSingleObject(event, 100);
        UINT32 padding = 0;
        client->GetCurrentPadding(&padding);
        const UINT32 frames = bufferFrames - padding;
        BYTE* data = nullptr;
        if (frames == 0 || FAILED(render->GetBuffer(frames, &data))) {
            continue;
        }
        if (g_beep.exchange(false)) {
            beepLeft = 2400; // 50 ms
            phase = 0.0;
            // The beep's first sample follows the `padding` frames already queued.
            logSync("beep_write", qpcNow(), padding);
        }
        auto* out = reinterpret_cast<float*>(data);
        for (UINT32 i = 0; i < frames; ++i) {
            float s = 0.0f;
            if (beepLeft > 0) {
                s = g_beepLevel * static_cast<float>(std::sin(phase));
                phase += 2.0 * 3.14159265358979 * 1000.0 / 48000.0;
                --beepLeft;
            }
            out[i * 2] = out[i * 2 + 1] = s;
        }
        render->ReleaseBuffer(frames, 0);
    }
    client->Stop();
    CloseHandle(event);
    CoUninitialize();
}

struct alignas(16) Constants {
    float time;
    float iterations;
    float resX;
    float resY;
};

constexpr char kShader[] = R"(
cbuffer C : register(b0) { float time; float iterations; float2 res; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut vs(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uv;
    return o;
}

// Fixed iteration count with no early exit, so every pixel costs the same and the load is stable.
float4 ps(VSOut i) : SV_Target {
    float2 p = (i.uv - 0.5) * float2(res.x / res.y, 1.0) * 3.0;
    float2 q = p;
    float3 acc = 0;
    int n = (int)iterations;
    [loop] for (int k = 0; k < n; ++k) {
        q = float2(sin(q.y * 1.7 + time), cos(q.x * 1.3 - time * 0.7)) + p * 0.5;
        acc += float3(q.x, q.y, q.x * q.y) * 0.5 + 0.5;
    }
    acc /= max(n, 1);
    return float4(saturate(acc * float3(0.9, 0.6, 1.1)), 1);
}
)";

Options parseOptions() {
    Options o;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto next = [&](double fallback) { return i + 1 < argc ? _wtof(argv[++i]) : fallback; };
        if (a == L"--width") {
            o.width = static_cast<int>(next(o.width));
        } else if (a == L"--height") {
            o.height = static_cast<int>(next(o.height));
        } else if (a == L"--load") {
            o.load = static_cast<int>(next(o.load));
        } else if (a == L"--duration") {
            o.durationSec = next(0.0);
        } else if (a == L"--borderless") {
            o.borderless = true;
        } else if (a == L"--vsync") {
            o.vsync = true;
        } else if (a == L"--sync") {
            o.sync = true;
            o.vsync = true; // one flash frame per refresh, at a steady cadence
        } else if (a == L"--quiet") {
            g_beepLevel = 0.00316f; // -50 dBFS
        } else if (a == L"--background") {
            o.background = true;
        } else if (a == L"--corner") {
            o.corner = true;
        } else if (a == L"--pulse") {
            o.pulse = true; // --sync frames fade through greys, so every frame differs (capture-rate tests)
        }
    }
    LocalFree(argv);
    if (o.width < 64) o.width = 64;
    if (o.height < 64) o.height = 64;
    if (o.load < 1) o.load = 1;
    return o;
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void fail(const wchar_t* what, HRESULT hr) {
    wchar_t msg[256];
    swprintf_s(msg, L"%s failed (hr=0x%08X)", what, static_cast<unsigned>(hr));
    MessageBoxW(nullptr, msg, L"stressgame", MB_ICONERROR);
    ExitProcess(1);
}

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code, errors;
    const HRESULT hr = D3DCompile(kShader, sizeof(kShader) - 1, "stressgame", nullptr, nullptr, entry, target,
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(hr)) {
        if (errors) {
            OutputDebugStringA(static_cast<const char*>(errors->GetBufferPointer()));
        }
        fail(L"Shader compile", hr);
    }
    return code;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const Options opt = parseOptions();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DKStressGame";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW;
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = opt.width, h = opt.height;
    if (opt.borderless) {
        // Borderless full-screen on the primary monitor, the most common way modern games run.
        style = WS_POPUP;
        x = 0;
        y = 0;
        w = GetSystemMetrics(SM_CXSCREEN);
        h = GetSystemMetrics(SM_CYSCREEN);
    } else if (opt.corner) {
        // Borderless tile above the taskbar's corner: visible (so Windows keeps compositing it), out of the
        // way, and never activated.
        style = WS_POPUP;
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        w = opt.width;
        h = opt.height;
        x = work.right - w - 8;
        y = work.bottom - h - 8;
    } else {
        RECT r{0, 0, opt.width, opt.height};
        AdjustWindowRect(&r, style, FALSE);
        w = r.right - r.left;
        h = r.bottom - r.top;
    }
    HWND hwnd = CreateWindowExW(opt.corner ? (WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW) : 0,
                                wc.lpszClassName, L"stressgame", style, x, y, w, h, nullptr, nullptr, instance, nullptr);
    if (opt.corner) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    } else if (opt.background) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    } else {
        ShowWindow(hwnd, show);
    }

    RECT client;
    GetClientRect(hwnd, &client);
    const UINT width = static_cast<UINT>(client.right - client.left);
    const UINT height = static_cast<UINT>(client.bottom - client.top);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                   &device, nullptr, &ctx);
    if (FAILED(hr)) fail(L"D3D11CreateDevice", hr);

    ComPtr<IDXGIDevice> dxgiDevice;
    device.As(&dxgiDevice);
    ComPtr<IDXGIAdapter> adapter;
    dxgiDevice->GetAdapter(&adapter);
    ComPtr<IDXGIFactory2> factory;
    adapter->GetParent(IID_PPV_ARGS(&factory));

    BOOL tearing = FALSE;
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory.As(&factory5))) {
        factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
    }

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = width;
    scd.Height = height;
    scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    ComPtr<IDXGISwapChain1> swapChain;
    hr = factory->CreateSwapChainForHwnd(device.Get(), hwnd, &scd, nullptr, nullptr, &swapChain);
    if (FAILED(hr)) fail(L"CreateSwapChainForHwnd", hr);
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    ComPtr<ID3D11Texture2D> backBuffer;
    swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    ComPtr<ID3D11RenderTargetView> rtv;
    device->CreateRenderTargetView(backBuffer.Get(), nullptr, &rtv);

    auto vsBlob = compile("vs", "vs_5_0");
    auto psBlob = compile("ps", "ps_5_0");
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(Constants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> cb;
    device->CreateBuffer(&cbd, nullptr, &cb);

    const D3D11_VIEWPORT vp{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const auto start = std::chrono::steady_clock::now();
    auto fpsWindow = start;
    int frames = 0;
    const UINT presentFlags = (!opt.vsync && tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const UINT syncInterval = opt.vsync ? 1 : 0;
    std::thread audio;
    UINT flashPresentId = 0; // DXGI present count of the latest flash frame, until its display time is logged
    if (opt.sync) {
        wchar_t path[MAX_PATH];
        GetTempPathW(MAX_PATH, path);
        wcscat_s(path, L"stressgame-sync.csv");
        _wfopen_s(&g_syncLog, path, L"w");
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        logSync("qpc_freq", f.QuadPart, 0);
        audio = std::thread(beepThread);
    }
    bool flashing = false;

    MSG msg{};
    for (;;) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g_audioStop = true;
                if (audio.joinable()) {
                    audio.join();
                }
                if (g_syncLog) {
                    fclose(g_syncLog);
                }
                return static_cast<int>(msg.wParam);
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const auto now = std::chrono::steady_clock::now();
        const double t = std::chrono::duration<double>(now - start).count();
        if (opt.durationSec > 0 && t >= opt.durationSec) {
            DestroyWindow(hwnd);
            continue;
        }

        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            *static_cast<Constants*>(mapped.pData) =
                Constants{static_cast<float>(t), static_cast<float>(opt.load), static_cast<float>(width),
                          static_cast<float>(height)};
            ctx->Unmap(cb.Get(), 0);
        }

        // Flip-discard unbinds the back buffer after Present, so rebind every frame.
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        bool flashStart = false;
        if (opt.sync) {
            const bool flash = t > 1.0 && std::fmod(t, 1.0) < 0.05;
            if (flash && !flashing) {
                g_beep = true; // the beep starts with the first white frame
                flashStart = true;
            }
            flashing = flash;
            const float white[4] = {1, 1, 1, 1};
            const float g = opt.pulse ? 0.1f + 0.05f * static_cast<float>(std::sin(t * 6.0)) : 0.0f;
            const float dark[4] = {g, g, g, 1};
            ctx->ClearRenderTargetView(rtv.Get(), flash ? white : dark);
        } else {
            ctx->RSSetViewports(1, &vp);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs.Get(), nullptr, 0);
            ctx->PSSetShader(ps.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
            ctx->Draw(3, 0);
        }

        const int64_t presentQpc = qpcNow();
        hr = swapChain->Present(syncInterval, presentFlags);
        if (FAILED(hr)) fail(L"Present", hr);
        if (opt.sync) {
            if (flashStart) {
                swapChain->GetLastPresentCount(&flashPresentId);
                logSync("flash_present", presentQpc, flashPresentId);
            }
            // When the flash frame reaches the screen, DXGI reports the vblank it was shown at.
            DXGI_FRAME_STATISTICS stats{};
            if (flashPresentId && SUCCEEDED(swapChain->GetFrameStatistics(&stats)) && stats.PresentCount >= flashPresentId) {
                const int64_t later = static_cast<int64_t>(stats.PresentCount) - flashPresentId;
                logSync("flash_display", stats.SyncQPCTime.QuadPart, later); // > 0: display of a later present
                flashPresentId = 0;
            }
        }

        ++frames;
        const double windowSec = std::chrono::duration<double>(now - fpsWindow).count();
        if (windowSec >= 0.5) {
            wchar_t title[128];
            swprintf_s(title, L"stressgame - %.0f fps - load %d - %ux%u%s", frames / windowSec, opt.load, width,
                       height, tearing ? L" - tearing" : L"");
            SetWindowTextW(hwnd, title);
            frames = 0;
            fpsWindow = now;
        }
    }
}
