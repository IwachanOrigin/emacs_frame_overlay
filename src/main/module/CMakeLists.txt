
set(FRAME_OVERLAY_MODULE_TARGET frame-overlay-module)

add_library(
  ${FRAME_OVERLAY_MODULE_TARGET}
  MODULE
  frame_overlay_module.cpp
  video_player.cpp
  playback_controller.cpp
  gpu_overlay_backend.cpp
  wasapi_audio_renderer.cpp
)

target_compile_features(
  ${FRAME_OVERLAY_MODULE_TARGET}
  PRIVATE
  cxx_std_20
)

# D3D11/DirectComposition headers and std::min/max need these definitions.
target_compile_definitions(
  ${FRAME_OVERLAY_MODULE_TARGET}
  PRIVATE
  NOMINMAX
  _WIN32_WINNT=0x0A00
)

target_include_directories(
  ${FRAME_OVERLAY_MODULE_TARGET}
  PRIVATE
  "${EMACS_INCLUDE_DIR}"
)

find_package(Threads REQUIRED)

target_link_libraries(
  ${FRAME_OVERLAY_MODULE_TARGET}
  PRIVATE
  gdi32
  user32
  ole32
  uuid
  windowscodecs
  d3d11
  dxgi
  dcomp
  Threads::Threads
  mfplat
  mfreadwrite
  mfuuid
  evr
)

if(MINGW)
  target_link_options(
    ${FRAME_OVERLAY_MODULE_TARGET}
    PRIVATE
    -static-libgcc
    -static-libstdc++
  )
endif()

set_target_properties(
  ${FRAME_OVERLAY_MODULE_TARGET}
  PROPERTIES
  PREFIX ""
  OUTPUT_NAME "frame-overlay-module"
)

