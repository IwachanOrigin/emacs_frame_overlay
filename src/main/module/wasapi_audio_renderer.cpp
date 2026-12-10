// SPDX-License-Identifier: GPL-3.0-or-later
// Media Foundation PCM decoder -> WASAPI shared/event-driven audio output.
// Deliberately keeps every audio COM object on one dedicated STA thread.
#include "wasapi_audio_renderer.hpp"

#ifdef __MINGW32__
#include <initguid.h>
#endif

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace
{
template <class T> class ComPtr
{
public:
  ~ComPtr() { reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ComPtr() = default;
  void reset() { if (p_) p_->Release(); p_ = nullptr; }
  T* get() const { return p_; }
  T* operator->() const { return p_; }
  T** put() { reset(); return &p_; }
private:
  T* p_ = nullptr;
};

void checked(HRESULT result, const char* what)
{
  if (SUCCEEDED(result)) return;
  std::ostringstream out;
  out << what << ": HRESULT=0x" << std::hex
      << static_cast<uint32_t>(result);
  throw std::runtime_error(out.str());
}

struct MfComRuntime
{
  MfComRuntime()
  {
    checked(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED),
            "Audio CoInitializeEx(STA)");
    com_ = true;
    const HRESULT result = MFStartup(MF_VERSION);
    if (FAILED(result))
    {
      CoUninitialize();
      com_ = false;
      checked(result, "Audio MFStartup");
    }
    mf_ = true;
  }
  ~MfComRuntime()
  {
    if (mf_) MFShutdown();
    if (com_) CoUninitialize();
  }
private:
  bool com_ = false;
  bool mf_ = false;
};

// Convert IMFSourceReader PCM output to a small byte queue. Copy buffers
// before releasing the sample. No COM pointer crosses the thread boundary.
class PcmReader
{
public:
  explicit PcmReader(const std::wstring& path)
  {
    checked(MFCreateSourceReaderFromURL(path.c_str(), nullptr, reader_.put()),
            "Audio MFCreateSourceReaderFromURL");
    checked(reader_->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE),
            "Audio disable streams");
    // A video-only MP4 should simply continue without audio.
    ComPtr<IMFMediaType> native;
    if (FAILED(reader_->GetNativeMediaType(
                 MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, native.put())))
      return;

    checked(reader_->SetStreamSelection(
              MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE),
            "Audio select stream");
    ComPtr<IMFMediaType> requested;
    checked(MFCreateMediaType(requested.put()), "Audio MFCreateMediaType");
    checked(requested->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio),
            "Audio major type");
    checked(requested->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM),
            "Audio PCM subtype");
    checked(reader_->SetCurrentMediaType(
              MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, requested.get()),
            "Audio SetCurrentMediaType(PCM)");
    ComPtr<IMFMediaType> output;
    checked(reader_->GetCurrentMediaType(
              MF_SOURCE_READER_FIRST_AUDIO_STREAM, output.put()),
            "Audio GetCurrentMediaType");

    UINT32 channels = 0, rate = 0, bits = 0;
    checked(output->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels),
            "Audio channels");
    checked(output->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate),
            "Audio sample rate");
    checked(output->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits),
            "Audio bits per sample");
    if (bits != 16 || channels < 1 || channels > 8 ||
        rate < 8000 || rate > 192000)
      throw std::runtime_error("Unsupported decoded PCM format");

    format_.wFormatTag = WAVE_FORMAT_PCM;
    format_.nChannels = static_cast<WORD>(channels);
    format_.nSamplesPerSec = rate;
    format_.wBitsPerSample = 16;
    format_.nBlockAlign = static_cast<WORD>(channels * 2);
    format_.nAvgBytesPerSec = rate * format_.nBlockAlign;
    format_.cbSize = 0;
    valid_ = true;
  }

  bool valid() const noexcept { return valid_; }
  const WAVEFORMATEX& format() const noexcept { return format_; }
  bool eof() const noexcept { return eof_ && consumed_ == pending_.size(); }
  LONGLONG firstTimestamp() const noexcept { return first_timestamp_; }

  // Fill a whole-frame PCM buffer. Caller may submit fewer frames at EOF.
  UINT32 read(BYTE* destination, UINT32 requested_frames)
  {
    const size_t block = format_.nBlockAlign;
    const size_t bytes_needed = static_cast<size_t>(requested_frames) * block;
    size_t bytes_written = 0;
    while (bytes_written < bytes_needed)
    {
      if (consumed_ == pending_.size())
      {
        if (eof_) break;
        readNextSample();
        if (consumed_ == pending_.size()) continue;
      }
      const size_t bytes = std::min(bytes_needed - bytes_written,
                                    pending_.size() - consumed_);
      std::memcpy(destination + bytes_written, pending_.data() + consumed_,
                  bytes);
      consumed_ += bytes;
      bytes_written += bytes;
    }
    return static_cast<UINT32>(bytes_written / block);
  }

  // Fetch initial data before announcing readiness.
  bool prime()
  {
    if (!valid_) return false;
    while (consumed_ == pending_.size() && !eof_)
      readNextSample();
    return consumed_ < pending_.size();
  }

private:
  void readNextSample()
  {
    pending_.clear();
    consumed_ = 0;
    // Media Foundation may yield stream ticks without sample data.
    for (unsigned tries = 0; tries < 64; ++tries)
    {
      DWORD stream = 0, flags = 0;
      LONGLONG timestamp = 0;
      ComPtr<IMFSample> sample;
      checked(reader_->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0,
                                  &stream, &flags, &timestamp, sample.put()),
              "Audio ReadSample");
      if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
        throw std::runtime_error("Audio format changed during playback");
      if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
        eof_ = true;
      if (!sample.get())
      {
        if (eof_) return;
        continue;
      }
      if (!timestamp_set_)
      {
        first_timestamp_ = timestamp;
        timestamp_set_ = true;
      }
      ComPtr<IMFMediaBuffer> buffer;
      checked(sample->ConvertToContiguousBuffer(buffer.put()),
              "Audio ConvertToContiguousBuffer");
      BYTE* data = nullptr;
      DWORD max_bytes = 0, length = 0;
      checked(buffer->Lock(&data, &max_bytes, &length), "Audio Lock");
      // Always unlock, even if the decoded sample is malformed.
      if (length % format_.nBlockAlign != 0)
      {
        buffer->Unlock();
        throw std::runtime_error("Audio PCM sample is not frame-aligned");
      }
      try
      {
        pending_.assign(data, data + length);
      }
      catch (...)
      {
        buffer->Unlock();
        throw;
      }
      checked(buffer->Unlock(), "Audio Unlock");
      if (!pending_.empty()) return;
      if (eof_) return;
    }
    throw std::runtime_error("Audio decoder returned too many empty samples");
  }

  ComPtr<IMFSourceReader> reader_;
  WAVEFORMATEX format_{};
  bool valid_ = false;
  bool eof_ = false;
  bool timestamp_set_ = false;
  LONGLONG first_timestamp_ = 0;
  std::vector<BYTE> pending_;
  size_t consumed_ = 0;
};

void submitPcm(IAudioRenderClient* renderer, PcmReader& pcm,
               UINT32 count)
{
  if (count == 0) return;
  BYTE* data = nullptr;
  checked(renderer->GetBuffer(count, &data), "WASAPI GetBuffer");
  UINT32 written = 0;
  try
  {
    written = pcm.read(data, count);
  }
  catch (...)
  {
    renderer->ReleaseBuffer(0, 0);
    throw;
  }
  // Release the full packet; the short final PCM chunk is padded with
  // silence, as required by the WASAPI GetBuffer/ReleaseBuffer contract.
  if (written < count)
    std::memset(data + static_cast<size_t>(written) * pcm.format().nBlockAlign,
                0, static_cast<size_t>(count - written) *
                pcm.format().nBlockAlign);
  checked(renderer->ReleaseBuffer(count, 0), "WASAPI ReleaseBuffer");
}

// Convert device clock units to the Media Foundation 100ns timebase.
LONGLONG deviceClockToHns(UINT64 units, UINT64 frequency)
{
  // The device units are bounded by playback duration and frequency.
  // Floating point conversion avoids intermediate integer overflow.
  return static_cast<LONGLONG>(
    static_cast<long double>(units) * 10000000.0L / frequency);
}
} // namespace

WasapiAudioRenderer::WasapiAudioRenderer(
  std::atomic<int>& volume, std::atomic<bool>& muted,
  const std::atomic<bool>& video_quit,
  const std::atomic<bool>& video_paused)
  : volume_(volume), muted_(muted),
    video_quit_(video_quit), video_paused_(video_paused)
{}

WasapiAudioRenderer::~WasapiAudioRenderer() { stop(); }

void WasapiAudioRenderer::setState(State state, const std::string& error) noexcept
{
  if (!error.empty())
  {
    std::lock_guard<std::mutex> guard(error_mutex_);
    error_ = error;
  }
  state_.store(state);
}

std::string WasapiAudioRenderer::lastError() const
{
  std::lock_guard<std::mutex> guard(error_mutex_);
  return error_;
}

bool WasapiAudioRenderer::open(const std::wstring& path) noexcept
{
  stop();
  clock_valid_.store(false);
  clock_pts_.store(0);
  clock_qpc_.store(0);
  clock_frequency_.store(0);
  {
    std::lock_guard<std::mutex> guard(error_mutex_);
    error_.clear();
  }
  stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  play_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ready_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!stop_event_ || !play_event_ || !ready_event_)
  {
    setState(State::Error, "CreateEventW for audio failed");
    stop();
    return false;
  }
  state_.store(State::Starting);
  try
  {
    thread_ = std::thread([this, path] { workerMain(path); });
  }
  catch (...)
  {
    setState(State::Error, "Could not start the audio thread");
    stop();
    return false;
  }
  // Startup barrier: the video worker must not enter an audio-clock wait
  // until there is an initialized audio stream (or known absence/error).
  const DWORD result = WaitForSingleObject(ready_event_, 5000);
  if (result != WAIT_OBJECT_0)
  {
    setState(State::Error, "Audio initialization timed out");
    stop();
    return false;
  }
  return state_.load() == State::Ready;
}

void WasapiAudioRenderer::play() noexcept
{
  if (state_.load() == State::Ready && play_event_)
    SetEvent(play_event_);
}

void WasapiAudioRenderer::stop() noexcept
{
  if (stop_event_) SetEvent(stop_event_);
  if (thread_.joinable()) thread_.join();
  if (ready_event_) { CloseHandle(ready_event_); ready_event_ = nullptr; }
  if (play_event_) { CloseHandle(play_event_); play_event_ = nullptr; }
  if (stop_event_) { CloseHandle(stop_event_); stop_event_ = nullptr; }
  clock_valid_.store(false);
}

bool WasapiAudioRenderer::mediaTime(LONGLONG& timestamp) const noexcept
{
  if (!clock_valid_.load()) return false;
  const auto status = state_.load();
  if (status != State::Playing && status != State::Finished)
    return false;
  const LONGLONG frequency = clock_frequency_.load();
  const LONGLONG updated = clock_qpc_.load();
  if (frequency <= 0 || updated <= 0) return false;
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  const LONGLONG elapsed = std::max<LONGLONG>(0, now.QuadPart - updated);
  timestamp = clock_pts_.load() +
    static_cast<LONGLONG>(static_cast<long double>(elapsed) *
                          10000000.0L / frequency);
  return true;
}

void WasapiAudioRenderer::workerMain(std::wstring path) noexcept
{
  // This thread owns ALL of its COM/WASAPI objects (and is always STA).
  HANDLE notify_event = nullptr;
  try
  {
    MfComRuntime runtime;
    PcmReader pcm(path);
    if (!pcm.valid() || !pcm.prime())
    {
      setState(State::NoStream);
      SetEvent(ready_event_);
      return;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    checked(CoCreateInstance(CLSID_MMDeviceEnumerator,
                             nullptr,
                             CLSCTX_ALL,
                             IID_IMMDeviceEnumerator,
                             reinterpret_cast<void**>(enumerator.put())),
            "WASAPI IMMDeviceEnumerator");
    ComPtr<IMMDevice> device;
    checked(enumerator->GetDefaultAudioEndpoint(eRender, eConsole,
                                                device.put()), "WASAPI default render endpoint");
    ComPtr<IAudioClient> client;
    checked(device->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                             reinterpret_cast<void**>(client.put())),
            "WASAPI Activate IAudioClient");
    // The PCM decoder produces packed 16-bit samples at the source rate.
    // Windows' shared audio engine handles rate/channel conversion.
    constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
      AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    checked(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags,
                               0, 0, &pcm.format(), nullptr), "WASAPI shared Initialize");
    notify_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!notify_event)
      throw std::runtime_error("WASAPI notify event creation failed");
    checked(client->SetEventHandle(notify_event), "WASAPI SetEventHandle");
    UINT32 buffer_frames = 0;
    checked(client->GetBufferSize(&buffer_frames), "WASAPI GetBufferSize");
    ComPtr<IAudioRenderClient> renderer;
    checked(client->GetService(IID_IAudioRenderClient,
                               reinterpret_cast<void**>(renderer.put())),
            "WASAPI GetService(IAudioRenderClient)");
    ComPtr<ISimpleAudioVolume> session_volume;
    checked(client->GetService(IID_ISimpleAudioVolume,
                               reinterpret_cast<void**>(session_volume.put())),
            "WASAPI GetService(ISimpleAudioVolume)");
    ComPtr<IAudioClock> clock;
    checked(client->GetService(IID_IAudioClock,
                               reinterpret_cast<void**>(clock.put())),
            "WASAPI GetService(IAudioClock)");
    UINT64 audio_clock_frequency = 0;
    checked(clock->GetFrequency(&audio_clock_frequency),
            "WASAPI IAudioClock::GetFrequency");
    if (!audio_clock_frequency)
      throw std::runtime_error("WASAPI audio clock frequency is zero");
    LARGE_INTEGER qpc_frequency{};
    QueryPerformanceFrequency(&qpc_frequency);
    clock_frequency_.store(qpc_frequency.QuadPart);

    setState(State::Ready);
    SetEvent(ready_event_);
    HANDLE controls[] = {stop_event_, play_event_};
    if (WaitForMultipleObjects(2, controls, FALSE, INFINITE) != WAIT_OBJECT_0 + 1 ||
        video_quit_.load() || video_paused_.load())
    {
      setState(State::Idle);
      CloseHandle(notify_event);
      return;
    }

    const auto changeVolume = [&] {
      const float v = std::clamp(volume_.load(), 0, 100) / 100.0f;
      checked(session_volume->SetMasterVolume(v, nullptr),
              "WASAPI SetMasterVolume");
      checked(session_volume->SetMute(muted_.load(), nullptr),
              "WASAPI SetMute");
    };
    changeVolume();
    int applied_volume = volume_.load();
    bool applied_muted = muted_.load();
    // Prime the endpoint buffer before Start, per Microsoft guidance.
    submitPcm(renderer.get(), pcm, buffer_frames);
    checked(client->Start(), "WASAPI Start");
    setState(State::Playing);

    const auto publishClock = [&] {
      UINT64 units = 0;
      if (SUCCEEDED(clock->GetPosition(&units, nullptr)))
      {
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        clock_pts_.store(pcm.firstTimestamp() +
                         deviceClockToHns(units, audio_clock_frequency));
        clock_qpc_.store(qpc.QuadPart);
        clock_valid_.store(true);
      }
    };
    publishClock();
    HANDLE waiting[] = {stop_event_, notify_event};
    while (!video_quit_.load() && !video_paused_.load())
    {
      const DWORD result = WaitForMultipleObjects(2, waiting, FALSE, 100);
      if (result == WAIT_OBJECT_0) break;
      if (result != WAIT_OBJECT_0 + 1 && result != WAIT_TIMEOUT)
        throw std::runtime_error("WASAPI WaitForMultipleObjects failed");

      if (volume_.load() != applied_volume || muted_.load() != applied_muted)
      {
        changeVolume();
        applied_volume = volume_.load();
        applied_muted = muted_.load();
      }
      publishClock();
      UINT32 padding = 0;
      checked(client->GetCurrentPadding(&padding),
              "WASAPI GetCurrentPadding");
      if (pcm.eof())
      {
        if (padding == 0) break;
        continue;
      }
      if (padding < buffer_frames)
        submitPcm(renderer.get(), pcm, buffer_frames - padding);
    }
    publishClock();
    checked(client->Stop(), "WASAPI Stop");
    // A trailing video frame can continue on the last audio-derived clock.
    setState((video_quit_.load() || video_paused_.load())
             ? State::Idle : State::Finished);
    CloseHandle(notify_event);
    notify_event = nullptr;
  }
  catch (const std::exception& error)
  {
    setState(State::Error, error.what());
    std::cerr << "[audio] " << error.what() << "\n" << std::flush;
    if (ready_event_) SetEvent(ready_event_);
  }
  catch (...)
  {
    setState(State::Error, "Unknown WASAPI audio error");
    if (ready_event_) SetEvent(ready_event_);
  }
  if (notify_event) CloseHandle(notify_event);
}
