// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

enum class GpuOverlayState
{
  Stopped,
  Starting,
  Playing,
  Finished,
  Error
};

struct GpuOverlaySettings
{
  HWND anchor = nullptr;
  HWND owner = nullptr;
  std::wstring file;
  int adapter_index = 0;
  int position = 3;    // 0 TL, 1 TR, 2 BL, 3 BR, 4 center
  int margin_x = 24;
  int margin_y = 24;
  int alpha = 255;     // 0..255
  int size_mode = 0;   // 0 fixed, 1 fit
  double scale = 1.0;
  double frame_ratio = 0.35;
  bool loop = false;
  bool audio_enabled = false;
  int audio_volume = 100;
  bool audio_muted = false;
};

// GPU resources, COM/MF and the HWND belong exclusively to the worker.
// Only state and command flags are accessed from the Emacs module thread.
// None of the worker functions calls the Emacs module API.
class GpuOverlayBackend
{
public:
  GpuOverlayBackend() = default;
  ~GpuOverlayBackend();

  GpuOverlayBackend(const GpuOverlayBackend&) = delete;
  GpuOverlayBackend& operator=(const GpuOverlayBackend&) = delete;

  bool start(const GpuOverlaySettings& settings) noexcept;
  void stop() noexcept;       // Pause; preserve the last GPU frame.
  void shutdown() noexcept;   // Destroy worker window and join thread.
  bool sync() noexcept;       // Request a frame location/size refresh.
  bool setOpacity(int alpha) noexcept;
  bool setAudioVolume(int volume) noexcept;
  bool setAudioMuted(bool muted) noexcept;
  int audioState() const noexcept;
  std::string audioLastError() const;
  bool active() const noexcept;
  GpuOverlayState state() const noexcept;
  std::string lastError() const;

private:
  void workerMain(GpuOverlaySettings settings) noexcept;
  void setError(const std::string& message) noexcept;

  std::thread worker_;
  std::atomic<bool> quit_{false};
  std::atomic<bool> paused_{false};
  std::atomic<bool> geometry_dirty_{false};
  std::atomic<int> alpha_{255};
  std::atomic<int> audio_volume_{100};
  std::atomic<bool> audio_muted_{false};
  std::atomic<int> audio_state_{0};  // See WasapiAudioRenderer::State.
  std::string audio_error_;
  std::atomic<GpuOverlayState> state_{GpuOverlayState::Stopped};
  mutable std::mutex error_mutex_;
  std::string last_error_;
};
