// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

// An optional, independent audio path. All MF/WASAPI/COM interfaces remain
// on the dedicated STA worker. No Emacs API calls from this worker.
class WasapiAudioRenderer
{
public:
  enum class State { Idle, Starting, Ready, Playing, Finished, NoStream, Error };

  WasapiAudioRenderer(std::atomic<int>& volume,
                      std::atomic<bool>& muted,
                      const std::atomic<bool>& video_quit,
                      const std::atomic<bool>& video_paused);
  ~WasapiAudioRenderer();
  WasapiAudioRenderer(const WasapiAudioRenderer&) = delete;
  WasapiAudioRenderer& operator=(const WasapiAudioRenderer&) = delete;

  // Returns true only if an audio stream and a WASAPI endpoint are ready.
  // Returns false (without affecting video) for video-only content or errors.
  bool open(const std::wstring& path) noexcept;
  void play() noexcept;       // Called when the first video sample is ready.
  void stop() noexcept;       // Idempotent. Joins the audio worker.
  State state() const noexcept { return state_.load(); }
  std::string lastError() const;
  // A/V clock in Media Foundation 100-nanosecond timestamp units.
  // Valid after the playback state becomes Playing.
  bool mediaTime(LONGLONG& timestamp) const noexcept;

private:
  void workerMain(std::wstring path) noexcept;
  void setState(State state, const std::string& error = "") noexcept;

  std::atomic<int>& volume_;
  std::atomic<bool>& muted_;
  const std::atomic<bool>& video_quit_;
  const std::atomic<bool>& video_paused_;
  std::thread thread_;
  // Owned by the control thread, closed only after joining thread_.
  HANDLE stop_event_ = nullptr;
  HANDLE play_event_ = nullptr;
  HANDLE ready_event_ = nullptr;
  std::atomic<State> state_{State::Idle};
  std::atomic<bool> clock_valid_{false};
  std::atomic<LONGLONG> clock_pts_{0};
  std::atomic<LONGLONG> clock_qpc_{0};
  std::atomic<LONGLONG> clock_frequency_{0};
  mutable std::mutex error_mutex_;
  std::string error_;
};
