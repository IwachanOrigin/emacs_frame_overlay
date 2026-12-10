// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef FRAME_OVERLAY_VIDEO_PERFORMANCE_HPP_
#define FRAME_OVERLAY_VIDEO_PERFORMANCE_HPP_

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

// Wall-clock profiling, using QPC. The totals of nested stages overlap.
// All stages can be updated on the decoder worker or the Emacs thread.
namespace video_performance
{
enum class Stage : std::size_t
{
  PumpTick,
  VideoPump,
  ReadSample,
  ConvertSample,
  Rgb32Copy,
  BitmapBuild,
  WicCopyPixels,
  UpdateLayeredWindow,
  Count
};

struct Snapshot
{
  std::uint64_t count = 0;
  double average_ms = 0.0;
  double maximum_ms = 0.0;
  double total_ms = 0.0;
};

// CPU usage is measured in 100-ns units by GetThreadTimes/GetProcessTimes.
// Unlike QPC durations, these counters exclude thread sleep/wait time.
enum class CpuRole : std::size_t
{
  DecodeWorker,
  FramePresentation,
  Count
};

struct CpuSnapshot
{
  std::uint64_t samples = 0;
  double user_ms = 0.0;
  double kernel_ms = 0.0;
  double total_ms = 0.0;
};

struct VideoDiagnostics
{
  UINT decoded_width = 0;
  UINT decoded_height = 0;
  UINT presented_width = 0;
  UINT presented_height = 0;
  std::uint64_t decoded_frames = 0;
  std::uint64_t queued_frames = 0;
  std::uint64_t overwritten_frames = 0;
  std::uint64_t consumed_frames = 0;
  std::uint64_t discarded_at_stop = 0;
  std::uint64_t presented_frames = 0;
  CpuSnapshot worker_cpu;
  CpuSnapshot presentation_cpu;
  bool process_cpu_available = false;
  double process_user_ms = 0.0;
  double process_kernel_ms = 0.0;
  double process_total_ms = 0.0;
  double elapsed_ms = 0.0;
};

struct CpuCounters
{
  std::atomic<std::uint64_t> samples{0};
  std::atomic<std::uint64_t> user_100ns{0};
  std::atomic<std::uint64_t> kernel_100ns{0};
};

struct CpuTimes
{
  std::uint64_t user_100ns = 0;
  std::uint64_t kernel_100ns = 0;
  bool available = false;
};

inline std::uint64_t fileTimeTo100ns(const FILETIME& value) noexcept
{
  return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32)
         | value.dwLowDateTime;
}

inline CpuTimes currentThreadCpu() noexcept
{
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
    return {};
  return {fileTimeTo100ns(user), fileTimeTo100ns(kernel), true};
}

inline CpuTimes currentProcessCpu() noexcept
{
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    return {};
  return {fileTimeTo100ns(user), fileTimeTo100ns(kernel), true};
}

struct Counters
{
  std::atomic<std::uint64_t> count{0};
  std::atomic<std::uint64_t> total_ticks{0};
  std::atomic<std::uint64_t> max_ticks{0};
};

class Meter
{
public:
  // Reset only when the previous playback worker has been joined.
  static void start() noexcept
  {
    enabled_.store(false, std::memory_order_relaxed);
    for (auto& value : values_)
    {
      value.count.store(0, std::memory_order_relaxed);
      value.total_ticks.store(0, std::memory_order_relaxed);
      value.max_ticks.store(0, std::memory_order_relaxed);
    }
    for (auto& cpu : cpu_values_)
    {
      cpu.samples.store(0, std::memory_order_relaxed);
      cpu.user_100ns.store(0, std::memory_order_relaxed);
      cpu.kernel_100ns.store(0, std::memory_order_relaxed);
    }
    decoded_width_.store(0, std::memory_order_relaxed);
    decoded_height_.store(0, std::memory_order_relaxed);
    presented_width_.store(0, std::memory_order_relaxed);
    presented_height_.store(0, std::memory_order_relaxed);
    decoded_frames_.store(0, std::memory_order_relaxed);
    queued_frames_.store(0, std::memory_order_relaxed);
    overwritten_frames_.store(0, std::memory_order_relaxed);
    consumed_frames_.store(0, std::memory_order_relaxed);
    discarded_at_stop_.store(0, std::memory_order_relaxed);
    presented_frames_.store(0, std::memory_order_relaxed);
    process_start_ = currentProcessCpu();
    process_end_ = {};
    LARGE_INTEGER now{};
    start_wall_ticks_ = QueryPerformanceCounter(&now) ? now.QuadPart : 0;
    end_wall_ticks_ = 0;
    enabled_.store(true, std::memory_order_release);
  }

  static void stop() noexcept
  {
    if (!enabled_.exchange(false, std::memory_order_acq_rel))
      return;
    LARGE_INTEGER now{};
    end_wall_ticks_ = QueryPerformanceCounter(&now) ? now.QuadPart : 0;
    process_end_ = currentProcessCpu();
  }

  static bool enabled() noexcept
  {
    return enabled_.load(std::memory_order_relaxed);
  }

  static void record(Stage stage, std::uint64_t ticks) noexcept
  {
    auto& value = values_[static_cast<std::size_t>(stage)];
    value.total_ticks.fetch_add(ticks, std::memory_order_relaxed);
    value.count.fetch_add(1, std::memory_order_relaxed);
    auto maximum = value.max_ticks.load(std::memory_order_relaxed);
    while (maximum < ticks &&
           !value.max_ticks.compare_exchange_weak(
             maximum, ticks, std::memory_order_relaxed))
    {
    }
  }

  static Snapshot snapshot(Stage stage) noexcept
  {
    const auto& value = values_[static_cast<std::size_t>(stage)];
    const auto count = value.count.load(std::memory_order_relaxed);
    const auto total = value.total_ticks.load(std::memory_order_relaxed);
    const auto maximum = value.max_ticks.load(std::memory_order_relaxed);
    const double to_ms = 1000.0 / static_cast<double>(frequency());
    return { count,
             count ? static_cast<double>(total) * to_ms / count : 0.0,
             static_cast<double>(maximum) * to_ms,
             static_cast<double>(total) * to_ms };
  }

  // These are diagnostic counters, not an unbounded frame history.
  // Read them after stopping playback for a consistent snapshot.
  static void decodedFrame(UINT width, UINT height) noexcept
  {
    if (!enabled()) return;
    decoded_width_.store(width, std::memory_order_relaxed);
    decoded_height_.store(height, std::memory_order_relaxed);
    decoded_frames_.fetch_add(1, std::memory_order_relaxed);
  }

  static void queuedFrame(bool overwrote_previous) noexcept
  {
    if (!enabled()) return;
    queued_frames_.fetch_add(1, std::memory_order_relaxed);
    if (overwrote_previous)
      overwritten_frames_.fetch_add(1, std::memory_order_relaxed);
  }

  static void consumedFrame() noexcept
  {
    if (enabled()) consumed_frames_.fetch_add(1, std::memory_order_relaxed);
  }

  static void discardedPendingFrame() noexcept
  {
    if (enabled()) discarded_at_stop_.fetch_add(1, std::memory_order_relaxed);
  }

  static void presentedFrame(UINT width, UINT height) noexcept
  {
    if (!enabled()) return;
    presented_width_.store(width, std::memory_order_relaxed);
    presented_height_.store(height, std::memory_order_relaxed);
    presented_frames_.fetch_add(1, std::memory_order_relaxed);
  }

  static void recordThreadCpu(CpuRole role, const CpuTimes& begin,
                              const CpuTimes& end) noexcept
  {
    if (!begin.available || !end.available ||
        end.user_100ns < begin.user_100ns ||
        end.kernel_100ns < begin.kernel_100ns)
      return;
    auto& cpu = cpu_values_[static_cast<std::size_t>(role)];
    cpu.user_100ns.fetch_add(end.user_100ns - begin.user_100ns,
                            std::memory_order_relaxed);
    cpu.kernel_100ns.fetch_add(end.kernel_100ns - begin.kernel_100ns,
                              std::memory_order_relaxed);
    cpu.samples.fetch_add(1, std::memory_order_relaxed);
  }

  static CpuSnapshot threadCpu(CpuRole role) noexcept
  {
    const auto& cpu = cpu_values_[static_cast<std::size_t>(role)];
    const double user = static_cast<double>(cpu.user_100ns.load()) / 10'000.0;
    const double kernel = static_cast<double>(cpu.kernel_100ns.load()) / 10'000.0;
    return {cpu.samples.load(), user, kernel, user + kernel};
  }

  static VideoDiagnostics diagnostics() noexcept
  {
    VideoDiagnostics result;
    result.decoded_width = decoded_width_.load();
    result.decoded_height = decoded_height_.load();
    result.presented_width = presented_width_.load();
    result.presented_height = presented_height_.load();
    result.decoded_frames = decoded_frames_.load();
    result.queued_frames = queued_frames_.load();
    result.overwritten_frames = overwritten_frames_.load();
    result.consumed_frames = consumed_frames_.load();
    result.discarded_at_stop = discarded_at_stop_.load();
    result.presented_frames = presented_frames_.load();
    result.worker_cpu = threadCpu(CpuRole::DecodeWorker);
    result.presentation_cpu = threadCpu(CpuRole::FramePresentation);

    const auto end_process = end_wall_ticks_ ? process_end_ : currentProcessCpu();
    if (process_start_.available && end_process.available &&
        end_process.user_100ns >= process_start_.user_100ns &&
        end_process.kernel_100ns >= process_start_.kernel_100ns)
    {
      result.process_cpu_available = true;
      result.process_user_ms = static_cast<double>(
        end_process.user_100ns - process_start_.user_100ns) / 10'000.0;
      result.process_kernel_ms = static_cast<double>(
        end_process.kernel_100ns - process_start_.kernel_100ns) / 10'000.0;
      result.process_total_ms = result.process_user_ms + result.process_kernel_ms;
    }
    LARGE_INTEGER now{};
    const std::int64_t end_wall = end_wall_ticks_ ? end_wall_ticks_
      : (QueryPerformanceCounter(&now) ? now.QuadPart : 0);
    if (start_wall_ticks_ > 0 && end_wall >= start_wall_ticks_)
      result.elapsed_ms = 1000.0 * static_cast<double>(end_wall - start_wall_ticks_)
                          / static_cast<double>(frequency());
    return result;
  }

private:
  static std::int64_t frequency() noexcept
  {
    static const std::int64_t result = [] {
      LARGE_INTEGER value{};
      return QueryPerformanceFrequency(&value) && value.QuadPart > 0
        ? value.QuadPart : std::int64_t{1};
    }();
    return result;
  }

  static inline std::atomic<bool> enabled_{false};
  static inline std::array<Counters, static_cast<std::size_t>(Stage::Count)> values_{};
  static inline std::array<CpuCounters, static_cast<std::size_t>(CpuRole::Count)> cpu_values_{};
  static inline std::atomic<UINT> decoded_width_{0}, decoded_height_{0};
  static inline std::atomic<UINT> presented_width_{0}, presented_height_{0};
  static inline std::atomic<std::uint64_t> decoded_frames_{0}, queued_frames_{0};
  static inline std::atomic<std::uint64_t> overwritten_frames_{0}, consumed_frames_{0};
  static inline std::atomic<std::uint64_t> discarded_at_stop_{0}, presented_frames_{0};
  // start(), stop(), and diagnostics() are invoked on the Emacs thread.
  static inline CpuTimes process_start_{}, process_end_{};
  static inline std::int64_t start_wall_ticks_ = 0, end_wall_ticks_ = 0;
};

// Accumulate actual user/kernel CPU time of this calling thread.
// DecodeWorker covers worker lifetime; FramePresentation covers frame rendering
// only, not unrelated Emacs redisplay or idle timer callbacks.
class ScopedThreadCpu
{
public:
  explicit ScopedThreadCpu(CpuRole role) noexcept
    : role_(role), active_(Meter::enabled())
  {
    if (active_)
      start_ = currentThreadCpu();
  }

  ~ScopedThreadCpu() noexcept
  {
    if (active_ && start_.available)
      Meter::recordThreadCpu(role_, start_, currentThreadCpu());
  }

  ScopedThreadCpu(const ScopedThreadCpu&) = delete;
  ScopedThreadCpu& operator=(const ScopedThreadCpu&) = delete;

private:
  CpuRole role_;
  bool active_;
  CpuTimes start_{};
};

class ScopedMeasure
{
public:
  explicit ScopedMeasure(Stage stage) noexcept
    : stage_(stage), active_(Meter::enabled())
  {
    if (active_)
      QueryPerformanceCounter(&start_);
  }

  ~ScopedMeasure() noexcept
  {
    if (!active_)
      return;
    LARGE_INTEGER end{};
    if (QueryPerformanceCounter(&end) && end.QuadPart >= start_.QuadPart)
      Meter::record(stage_, static_cast<std::uint64_t>(end.QuadPart - start_.QuadPart));
  }

  ScopedMeasure(const ScopedMeasure&) = delete;
  ScopedMeasure& operator=(const ScopedMeasure&) = delete;

private:
  Stage stage_;
  bool active_;
  LARGE_INTEGER start_{};
};
} // namespace video_performance

#endif // FRAME_OVERLAY_VIDEO_PERFORMANCE_HPP_
