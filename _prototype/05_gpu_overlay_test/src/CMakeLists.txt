cmake_minimum_required(VERSION 3.20)
project(frame_overlay_gpu_phase2 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "Phase 2 is a Windows-only D3D11/Media Foundation experiment.")
endif()

# Keep the verified Phase 1 probe unchanged for side-by-side comparison.
add_executable(frame-overlay-gpu-probe gpu_decode_probe.cpp)
target_compile_features(frame-overlay-gpu-probe PRIVATE cxx_std_20)
target_compile_definitions(frame-overlay-gpu-probe
  PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(frame-overlay-gpu-probe
  PRIVATE d3d11 dxgi mfplat mfreadwrite mfuuid ole32 uuid)

# Phase 2: GPU decoding, NV12 -> BGRA video processing, HWND presentation.
add_executable(frame-overlay-gpu-player gpu_video_player.cpp)
target_compile_features(frame-overlay-gpu-player PRIVATE cxx_std_20)
target_compile_definitions(frame-overlay-gpu-player
  PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(frame-overlay-gpu-player
  PRIVATE d3d11 dxgi mfplat mfreadwrite mfuuid ole32 uuid user32 gdi32)


# Phase 3: GPU decode + NV12 video processing + DirectComposition alpha overlay.
# Phase 2 remains available for performance/regression comparisons.
add_executable(frame-overlay-gpu-overlay gpu_overlay_player.cpp)
target_compile_features(frame-overlay-gpu-overlay PRIVATE cxx_std_20)
target_compile_definitions(frame-overlay-gpu-overlay
  PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_libraries(frame-overlay-gpu-overlay
  PRIVATE d3d11 dxgi dcomp mfplat mfreadwrite mfuuid ole32 uuid user32 gdi32)

if(MINGW)
  foreach(target_name frame-overlay-gpu-probe frame-overlay-gpu-player frame-overlay-gpu-overlay)
    target_link_options(${target_name} PRIVATE
      -municode -static-libgcc -static-libstdc++)
  endforeach()
endif()
