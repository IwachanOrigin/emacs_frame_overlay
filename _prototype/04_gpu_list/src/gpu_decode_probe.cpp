// SPDX-License-Identifier: GPL-3.0-or-later
// Experimental stand-alone D3D11/DXVA Media Foundation decoder probe.
// This program does not render video and never reads decoded pixels into CPU RAM.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <chrono>
#include <cstdint>
#include <cwchar>
#include <exception>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
template<typename T>
class ComPtr
{
public:
  ComPtr() = default;
  ~ComPtr() { reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  void reset() noexcept
  {
    if (ptr_) ptr_->Release();
    ptr_ = nullptr;
  }

  T* get() const noexcept { return ptr_; }
  T** put() noexcept
  {
    reset();
    return &ptr_;
  }
  T* operator->() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
  T* ptr_ = nullptr;
};

void check(HRESULT hr, const char* operation)
{
  if (SUCCEEDED(hr)) return;
  std::cerr << operation << " failed (HRESULT=0x"
            << std::hex << std::uppercase
            << static_cast<uint32_t>(hr) << std::dec << ")\n";
  throw std::runtime_error(operation);
}

struct Runtime
{
  Runtime()
  {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
    com_ready = true;
    const HRESULT mf_hr = MFStartup(MF_VERSION);
    if (FAILED(mf_hr))
    {
      CoUninitialize();
      com_ready = false;
      check(mf_hr, "MFStartup");
    }
    mf_ready = true;
  }
  ~Runtime()
  {
    if (mf_ready) MFShutdown();
    if (com_ready) CoUninitialize();
  }
  bool com_ready = false;
  bool mf_ready = false;
};

std::wstring guidText(const GUID& id)
{
  wchar_t text[40] = {};
  StringFromGUID2(id, text, 40);
  return text;
}

void listAdapters(IDXGIFactory1* factory)
{
  std::wcout << L"DXGI adapters:\n";
  for (UINT i = 0; ; ++i)
  {
    ComPtr<IDXGIAdapter1> adapter;
    const HRESULT hr = factory->EnumAdapters1(i, adapter.put());
    if (hr == DXGI_ERROR_NOT_FOUND) break;
    check(hr, "IDXGIFactory1::EnumAdapters1");
    DXGI_ADAPTER_DESC1 desc = {};
    check(adapter->GetDesc1(&desc), "IDXGIAdapter1::GetDesc1");
    std::wcout << L"  [" << i << L"] " << desc.Description
               << L"  vendor=0x" << std::hex << desc.VendorId
               << L" device=0x" << desc.DeviceId << std::dec
               << (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE ? L" [software]" : L"")
               << L"\n";
  }
}

struct Options
{
  std::wstring path;
  UINT adapter_index = 0;
  uint32_t max_frames = 600;
};

uint32_t parseUInt(const wchar_t* value)
{
  wchar_t* end = nullptr;
  const unsigned long n = wcstoul(value, &end, 10);
  if (!value[0] || !end || *end != L'\0' || n > 1000000)
    throw std::runtime_error("Expected unsigned integer in range 0..1000000.");
  return static_cast<uint32_t>(n);
}

Options parseOptions(int argc, wchar_t** argv)
{
  if (argc < 2) throw std::runtime_error("Missing input video path.");
  Options options;
  options.path = argv[1];
  for (int i = 2; i < argc; ++i)
  {
    if (wcscmp(argv[i], L"--adapter") == 0 && i + 1 < argc)
      options.adapter_index = parseUInt(argv[++i]);
    else if (wcscmp(argv[i], L"--frames") == 0 && i + 1 < argc)
      options.max_frames = parseUInt(argv[++i]);
    else
      throw std::runtime_error("Unknown argument; expected --adapter N or --frames N.");
  }
  if (options.max_frames == 0)
    throw std::runtime_error("--frames must be greater than zero.");
  return options;
}

void reportType(IMFMediaType* type)
{
  GUID subtype = GUID_NULL;
  UINT32 width = 0, height = 0;
  check(type->GetGUID(MF_MT_SUBTYPE, &subtype), "Output subtype");
  check(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height), "Output frame size");
  std::wcout << L"MF output subtype: " << guidText(subtype) << L"\n";
  std::wcout << L"MF surface size: " << width << L" x " << height << L"\n";

  MFVideoArea area = {};
  UINT32 actual = 0;
  if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
      reinterpret_cast<UINT8*>(&area), sizeof(area), &actual)) &&
      actual == sizeof(area))
  {
    std::wcout << L"Minimum display aperture: "
               << area.Area.cx << L" x " << area.Area.cy << L"\n";
  }
  else
  {
    std::wcout << L"Display aperture: unavailable (surface may contain padding).\n";
  }
}

void runProbe(const Options& options, IDXGIFactory1* factory)
{
  Runtime runtime;

  ComPtr<IDXGIAdapter1> adapter;
  check(factory->EnumAdapters1(options.adapter_index, adapter.put()),
        "IDXGIFactory1::EnumAdapters1 (selected GPU)");
  DXGI_ADAPTER_DESC1 adapter_desc = {};
  check(adapter->GetDesc1(&adapter_desc), "IDXGIAdapter1::GetDesc1");
  if (adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
    throw std::runtime_error("Selected adapter is not a hardware GPU.");
  std::wcout << L"Using GPU: " << adapter_desc.Description << L"\n";

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL feature_level = {};
  const UINT device_flags =
    D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;

  check(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        device_flags, nullptr, 0, D3D11_SDK_VERSION,
        device.put(), &feature_level, context.put()),
        "D3D11CreateDevice");
  std::wcout << L"D3D11 feature level: 0x"
             << std::hex << static_cast<unsigned>(feature_level)
             << std::dec << L"\n";

  ComPtr<IMFDXGIDeviceManager> manager;
  UINT reset_token = 0;
  check(MFCreateDXGIDeviceManager(&reset_token, manager.put()),
        "MFCreateDXGIDeviceManager");
  check(manager->ResetDevice(device.get(), reset_token),
        "IMFDXGIDeviceManager::ResetDevice");

  ComPtr<IMFAttributes> attributes;
  check(MFCreateAttributes(attributes.put(), 4), "MFCreateAttributes");
  check(attributes->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.get()),
        "Set MF_SOURCE_READER_D3D_MANAGER");
  check(attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE),
        "Enable hardware transforms");
  check(attributes->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, FALSE),
        "Enable DXVA");
  check(attributes->SetUINT32(MF_READWRITE_D3D_OPTIONAL, FALSE),
        "Require DXGI surfaces");
  // Do NOT use MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING: it forces
  // CPU-oriented YUV-to-RGB32 conversion and conflicts with D3D_MANAGER.

  ComPtr<IMFSourceReader> reader;
  check(MFCreateSourceReaderFromURL(options.path.c_str(), attributes.get(),
        reader.put()), "MFCreateSourceReaderFromURL");

  check(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE),
        "Disable other streams");
  check(reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE),
        "Select video stream");

  ComPtr<IMFMediaType> output_type;
  check(MFCreateMediaType(output_type.put()), "MFCreateMediaType");
  check(output_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set video major type");
  check(output_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "Set NV12 subtype");
  check(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
        nullptr, output_type.get()), "SetCurrentMediaType(NV12)");

  ComPtr<IMFMediaType> negotiated_type;
  check(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
        negotiated_type.put()), "GetCurrentMediaType");
  reportType(negotiated_type.get());

  uint64_t total_samples = 0;
  uint64_t dxgi_samples = 0;
  uint64_t cpu_samples = 0;
  UINT32 first_width = 0, first_height = 0;
  DXGI_FORMAT first_format = DXGI_FORMAT_UNKNOWN;
  bool printed_surface = false;
  bool eos = false;

  const auto start = std::chrono::steady_clock::now();
  while (total_samples < options.max_frames)
  {
    DWORD selected_stream = 0, flags = 0;
    LONGLONG timestamp = 0;
    ComPtr<IMFSample> sample;
    check(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
        0, &selected_stream, &flags, &timestamp, sample.put()), "ReadSample");

    if (flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED |
                 MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED))
    {
      ComPtr<IMFMediaType> changed;
      check(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
            changed.put()), "GetCurrentMediaType after stream change");
      reportType(changed.get());
    }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
    {
      eos = true;
      break;
    }
    if (!sample) continue;
    ++total_samples;

    DWORD buffer_count = 0;
    check(sample->GetBufferCount(&buffer_count), "IMFSample::GetBufferCount");
    bool has_gpu_texture = false;
    for (DWORD b = 0; b < buffer_count; ++b)
    {
      ComPtr<IMFMediaBuffer> buffer;
      check(sample->GetBufferByIndex(b, buffer.put()),
            "IMFSample::GetBufferByIndex");
      ComPtr<IMFDXGIBuffer> dxgi_buffer;
      const HRESULT query_hr = buffer->QueryInterface(
        IID_IMFDXGIBuffer, reinterpret_cast<void**>(dxgi_buffer.put()));
      if (FAILED(query_hr)) continue;

      ComPtr<ID3D11Texture2D> texture;
      check(dxgi_buffer->GetResource(IID_ID3D11Texture2D,
            reinterpret_cast<void**>(texture.put())),
            "IMFDXGIBuffer::GetResource(ID3D11Texture2D)");

      UINT subresource_index = 0;
      check(dxgi_buffer->GetSubresourceIndex(&subresource_index),
            "IMFDXGIBuffer::GetSubresourceIndex");
      D3D11_TEXTURE2D_DESC description = {};
      texture->GetDesc(&description);
      has_gpu_texture = true;
      if (!printed_surface)
      {
        first_width = description.Width;
        first_height = description.Height;
        first_format = description.Format;
        std::wcout << L"First GPU texture: " << first_width << L"x" << first_height
                   << L" DXGI_FORMAT=" << static_cast<unsigned>(first_format)
                   << L" subresource=" << subresource_index << L"\n";
        printed_surface = true;
      }
      break;
    }
    if (has_gpu_texture) ++dxgi_samples;
    else ++cpu_samples;

    if (total_samples % 120 == 0)
      std::wcout << L"Samples=" << total_samples << L", DXGI=" << dxgi_samples
                 << L", CPU-buffers=" << cpu_samples << L"\n";
  }

  const auto stop = std::chrono::steady_clock::now();
  const auto seconds = std::chrono::duration<double>(stop - start).count();
  std::wcout << L"\nResults:\n"
             << L"  decoded samples      : " << total_samples << L"\n"
             << L"  DXGI texture samples : " << dxgi_samples << L"\n"
             << L"  CPU-backed samples   : " << cpu_samples << L"\n"
             << L"  elapsed seconds      : " << std::fixed << std::setprecision(3)
             << seconds << L"\n"
             << L"  decode throughput    : " << (seconds > 0 ? total_samples / seconds : 0)
             << L" samples/sec\n"
             << L"  end-of-stream        : " << (eos ? L"yes" : L"no") << L"\n";

  if (dxgi_samples == 0)
  {
    std::wcout << L"WARNING: no GPU-backed output buffers observed.\n"
                  L"This does not establish that hardware decoding was used.\n";
  }
  else
  {
    std::wcout << L"GPU-resident MF output verified. To verify HARDWARE decoding,\n"
                  L"also check Windows GPU Video Decode engine / ETW GPU counters.\n";
  }
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
  try
  {
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_IDXGIFactory1,
          reinterpret_cast<void**>(factory.put())), "CreateDXGIFactory1");
    listAdapters(factory.get());

    if (argc < 2)
    {
      std::wcout << L"\nUsage: frame-overlay-gpu-probe.exe <video.mp4>"
                    L" [--adapter 0] [--frames 600]\n";
      return 0;
    }
    runProbe(parseOptions(argc, argv), factory.get());
    return 0;
  }
  catch (const std::exception& e)
  {
    std::cerr << "GPU probe aborted: " << e.what() << '\n';
    return 1;
  }
}
