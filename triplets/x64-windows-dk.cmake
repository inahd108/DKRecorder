# DKRecorder triplet: static libraries with the dynamic CRT, so the engine ships as one exe.
# FFmpeg is the exception. It must stay a replaceable DLL to meet the LGPL.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

if(PORT MATCHES "^ffmpeg$")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
