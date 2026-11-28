find_package(Catch2 3 CONFIG REQUIRED)

add_executable(dk_tests
    test_framing.cpp
    test_protocol.cpp
    test_adapter_policy.cpp
    test_clock.cpp
    test_video.cpp
    test_annexb.cpp
    test_audio.cpp
    test_replay.cpp
    test_scene.cpp
    test_trim.cpp
)
target_link_libraries(dk_tests PRIVATE dkcore Catch2::Catch2WithMain)

include(Catch)
catch_discover_tests(dk_tests)
