# stressgame: an uncapped, GPU-bound D3D11 "game" so benchmarks are reproducible without real titles.
add_executable(stressgame WIN32 main.cpp)
target_link_libraries(stressgame PRIVATE d3d11 dxgi d3dcompiler ole32)
