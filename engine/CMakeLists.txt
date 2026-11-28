find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(FFMPEG REQUIRED)  # vcpkg wrapper: FFMPEG_INCLUDE_DIRS / FFMPEG_LIBRARIES (LGPL, shared)
find_path(FFNVCODEC_INCLUDE_DIR ffnvcodec/nvEncodeAPI.h REQUIRED)

# dkcore: the engine library. No UI dependencies, so tests and future hosts can link it.
add_library(dkcore STATIC
    src/common/strings.cpp
    src/common/log.cpp
    src/common/frame_pacer.cpp
    src/common/paths.cpp
    src/gpu/adapter_policy.cpp
    src/gpu/adapter_selector.cpp
    src/gpu/d3d11_device.cpp
    src/ipc/protocol.cpp
    src/ipc/pipe_server.cpp
    src/platform/process_tuning.cpp
    src/platform/process_stats.cpp
    src/platform/memory_probe.cpp
    src/capture/sources.cpp
    src/capture/game_detector.cpp
    src/capture/wgc_capture.cpp
    src/capture/camera_capture.cpp
    src/audio/wasapi_capture.cpp
    src/audio/audio_engine.cpp
    src/video/video_processor.cpp
    src/video/preview_presenter.cpp
    src/video/video_pipeline.cpp
    src/video/scene.cpp
    src/video/compositor.cpp
    src/encode/nvenc_encoder.cpp
    src/encode/mf_encoder.cpp
    src/encode/annexb.cpp
    src/encode/aac_encoder.cpp
    src/output/mp4_writer.cpp
    src/output/encode_session.cpp
    src/output/file_recording.cpp
    src/output/replay_buffer.cpp
    src/output/stream_output.cpp
    src/output/trim.cpp
    src/platform/sound.cpp
    src/engine_host.cpp
)
target_include_directories(dkcore PUBLIC src)
target_include_directories(dkcore PRIVATE ${FFMPEG_INCLUDE_DIRS} ${FFNVCODEC_INCLUDE_DIR})
target_link_directories(dkcore PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_compile_options(dkcore PRIVATE /bigobj) # C++/WinRT projections
target_link_libraries(dkcore
    PUBLIC
        nlohmann_json::nlohmann_json
        spdlog::spdlog
        ${FFMPEG_LIBRARIES}
        d3d11 d3d12 dxgi dcomp dwmapi windowsapp mfplat mfuuid mmdevapi avrt winmm
        d2d1 dwrite windowscodecs d3dcompiler mf mfreadwrite
)

# dkengine.exe: the headless engine process (tray icon, IPC server).
add_executable(dkengine WIN32
    src/main.cpp
    src/platform/tray_icon.cpp
)
target_link_libraries(dkengine PRIVATE dkcore)
set_target_properties(dkengine PROPERTIES OUTPUT_NAME "dkengine")
