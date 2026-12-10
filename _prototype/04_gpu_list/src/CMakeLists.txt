cmake_minimum_required(VERSION 3.20)
project(frame_overlay_gpu_probe LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This probe requires Windows 10/11.")
endif()

add_executable(frame-overlay-gpu-probe gpu_decode_probe.cpp)
target_compile_features(frame-overlay-gpu-probe PRIVATE cxx_std_20)
target_compile_definitions(frame-overlay-gpu-probe
  PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(frame-overlay-gpu-probe
  PRIVATE d3d11 dxgi mfplat mfreadwrite mfuuid ole32 uuid)

if(MINGW)
  target_link_options(frame-overlay-gpu-probe PRIVATE
    -municode -static-libgcc -static-libstdc++)
endif()
