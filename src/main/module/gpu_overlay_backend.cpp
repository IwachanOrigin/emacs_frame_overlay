// SPDX-License-Identifier: GPL-3.0-or-later
// GPU playback backend for the Emacs Dynamic Module.
// Based on the independently validated Phase 3 D3D11/DirectComposition
// renderer. The worker owns all GPU, MF, COM and HWND resources.
#include "gpu_overlay_backend.hpp"
#include "wasapi_audio_renderer.hpp"
#include <windows.h>
#include <d3d10.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <exception>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <sstream>
#include <vector>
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
    if (pointer_) pointer_->Release();
    pointer_ = nullptr;
  }

  T* get() const noexcept { return pointer_; }
  T** put() noexcept
  {
    reset();
    return &pointer_;
  }

  T* operator->() const noexcept { return pointer_; }
  explicit operator bool() const noexcept { return pointer_ != nullptr; }

private:
  T* pointer_ = nullptr;
};

void check(HRESULT result, const char* action)
{
  if (SUCCEEDED(result)) return;
  std::ostringstream detail;
  detail << action << " failed (HRESULT=0x"
         << std::hex << std::uppercase
         << static_cast<uint32_t>(result) << ")";
  throw std::runtime_error(detail.str());
}

// Read Direct3D 11 debug-layer diagnostics without requiring a debugger.
void dumpD3D11Messages(ID3D11Device* device)
{
  ComPtr<ID3D11InfoQueue> queue;
  if (FAILED(device->QueryInterface(
          IID_ID3D11InfoQueue,
          reinterpret_cast<void**>(queue.put()))))
  {
    std::cerr << "D3D11 debug messages unavailable. Install Windows "
                 "Graphics Tools (optional feature) and retry.\n";
    return;
  }

  const UINT64 count =
      queue->GetNumStoredMessagesAllowedByRetrievalFilter();
  std::cerr << "D3D11 debug messages: " << count << "\n";
  const UINT64 first = count > 24 ? count - 24 : 0;
  for (UINT64 index = first; index < count; ++index)
  {
    SIZE_T byte_count = 0;
    if (FAILED(queue->GetMessage(index, nullptr, &byte_count)) ||
        byte_count == 0)
      continue;

    std::vector<unsigned char> storage(byte_count);
    auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
    if (SUCCEEDED(queue->GetMessage(index, message, &byte_count)))
    {
      std::cerr << "  [severity=" << static_cast<unsigned>(message->Severity)
                << ", id=" << static_cast<unsigned>(message->ID)
                << "] " << message->pDescription << "\n";
    }
  }
}

struct Runtime
{
  Runtime()
  {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
    com_initialized_ = true;
    const HRESULT result = MFStartup(MF_VERSION);
    if (FAILED(result))
    {
      CoUninitialize();
      com_initialized_ = false;
      check(result, "MFStartup");
    }
    mf_initialized_ = true;
  }

  ~Runtime()
  {
    std::cerr << "[shutdown] MFShutdown begin\n" << std::flush;
    if (mf_initialized_) MFShutdown();
    std::cerr << "[shutdown] MFShutdown end; CoUninitialize begin\n"
              << std::flush;
    if (com_initialized_) CoUninitialize();
    std::cerr << "[shutdown] CoUninitialize end\n" << std::flush;
  }

private:
  bool com_initialized_ = false;
  bool mf_initialized_ = false;
};

struct Options
{
  std::wstring video_path;
  UINT adapter_index = 0;
  UINT max_frames = 600;  // Zero: run until end-of-stream or window closure.
  UINT window_width = 1280;
  UINT window_height = 800;  // Aspect-fit creates transparent bars.
  int window_x = 120;
  int window_y = 120;
  UINT click_through = 1;  // 0: interactive, 1: legacy, 2/3: layered experiments.
  UINT topmost = 1;
  UINT vsync = 1;
  float opacity = 1.0f;  // DirectComposition visual opacity, 0..1.
  UINT debug_layer = 0;  // Opt-in diagnostics (do not benchmark with it).
  HWND owner = nullptr;
};

// Scope markers show which resource is about to be released.
// No ownership or release order is changed by these diagnostics.
struct ScopeExitTrace
{
  const char* message;
  ~ScopeExitTrace()
  {
    std::cerr << "[shutdown] " << message << "\n" << std::flush;
  }
};

int parseSigned(const wchar_t* text)
{
  wchar_t* end = nullptr;
  const long value = wcstol(text, &end, 10);
  if (!text[0] || !end || *end || value < -32768 || value > 32767)
    throw std::runtime_error("Expected integer in -32768..32767.");
  return static_cast<int>(value);
}

UINT parseUnsigned(const wchar_t* text)
{
  wchar_t* end = nullptr;
  const unsigned long value = wcstoul(text, &end, 10);
  if (!text[0] || !end || *end || value > 1000000UL)
    throw std::runtime_error("Expected a nonnegative integer (0..1000000).");
  return static_cast<UINT>(value);
}

float parseOpacity(const wchar_t* text)
{
  wchar_t* end = nullptr;
  const double value = std::wcstod(text, &end);
  if (!text[0] || !end || *end != L'\0' ||
      !std::isfinite(value) || value < 0.0 || value > 1.0)
    throw std::runtime_error("--opacity must be a number in 0.0..1.0.");
  return static_cast<float>(value);
}

Options parseOptions(int argc, wchar_t** argv)
{
  if (argc < 2) throw std::runtime_error("Missing video file path.");
  Options options;
  options.video_path = argv[1];

  for (int i = 2; i < argc; ++i)
  {
    if (i + 1 >= argc)
      throw std::runtime_error("An option requires a value.");

    if (wcscmp(argv[i], L"--adapter") == 0)
      options.adapter_index = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--frames") == 0)
      options.max_frames = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--width") == 0)
      options.window_width = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--height") == 0)
      options.window_height = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--vsync") == 0)
      options.vsync = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--debug-layer") == 0)
      options.debug_layer = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--opacity") == 0)
      options.opacity = parseOpacity(argv[++i]);
    else if (wcscmp(argv[i], L"--x") == 0)
      options.window_x = parseSigned(argv[++i]);
    else if (wcscmp(argv[i], L"--y") == 0)
      options.window_y = parseSigned(argv[++i]);
    else if (wcscmp(argv[i], L"--click-through") == 0)
      options.click_through = parseUnsigned(argv[++i]);
    else if (wcscmp(argv[i], L"--topmost") == 0)
      options.topmost = parseUnsigned(argv[++i]);
    else
      throw std::runtime_error("Unknown option.");
  }

  if (options.window_width < 160 || options.window_height < 120 ||
      options.window_width > 8192 || options.window_height > 8192)
    throw std::runtime_error("Window dimensions must be 160..8192 wide and 120..8192 high.");
  if (options.vsync > 1)
    throw std::runtime_error("--vsync must be 0 or 1.");
  if (options.debug_layer > 1)
    throw std::runtime_error("--debug-layer must be 0 or 1.");
  if (options.click_through > 3 || options.topmost > 1)
    throw std::runtime_error("--click-through must be 0..3; --topmost must be 0 or 1.");
  return options;
}

void listAdapters(IDXGIFactory1* factory)
{
  std::wcout << L"DXGI adapters:\n";
  for (UINT index = 0; ; ++index)
  {
    ComPtr<IDXGIAdapter1> adapter;
    const HRESULT result = factory->EnumAdapters1(index, adapter.put());
    if (result == DXGI_ERROR_NOT_FOUND) break;
    check(result, "IDXGIFactory1::EnumAdapters1");
    DXGI_ADAPTER_DESC1 description = {};
    check(adapter->GetDesc1(&description), "IDXGIAdapter1::GetDesc1");
    std::wcout << L"  [" << index << L"] " << description.Description
               << L"  vendor=0x" << std::hex << description.VendorId
               << L" device=0x" << description.DeviceId << std::dec
               << (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE
                     ? L" [software]" : L"")
               << L"\n";
  }
}

// A click-through overlay does not receive keyboard focus. The global hotkey
// is handled in pumpMessages() so it can always be stopped.
constexpr int kStopHotkeyId = 0x4F03;
bool g_click_through = true;

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (message == WM_NCHITTEST)
  {
    if (g_click_through)
    {
      return HTTRANSPARENT;
    }
    // In diagnostic non-click-through mode, drag anywhere to move the overlay.
    return HTCAPTION;
  }
  if (message == WM_MOUSEACTIVATE)
  {
    return MA_NOACTIVATE;
  }
    
  if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN)
  {
    std::cerr << "[input] Overlay received mouse button event=0x"
              << std::hex << message << std::dec << "\n" << std::flush;
  }
    
  if (message == WM_KEYDOWN && wparam == VK_ESCAPE)
  {
    DestroyWindow(hwnd);
    return 0;
  }
  if (message == WM_CLOSE)
  {
    std::cerr << "[window] WM_CLOSE" << std::endl;
    DestroyWindow(hwnd);
    return 0;
  }
  if (message == WM_DESTROY)
  {
    std::cerr << "[window] WM_DESTROY" << std::endl;
    PostQuitMessage(0);
    return 0;
  }
  if (message == WM_ERASEBKGND)
  {
    return 1;
  }
    
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

class VideoWindow
{
public:
  explicit VideoWindow(const Options& options)
  {
    instance_ = GetModuleHandleW(nullptr);
    window_class_ = L"FrameOverlayGpuPhase3WindowClass";
    g_click_through = options.click_through != 0;

    WNDCLASSW window_class = {};
    window_class.lpfnWndProc = windowProc;
    window_class.hInstance = instance_;
    window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    window_class.lpszClassName = window_class_;
    if (!RegisterClassW(&window_class))
      throw std::runtime_error("RegisterClassW failed.");
    class_registered_ = true;

    // Compare hit-testing strategies without changing the GPU pipeline.
    // Mode 1 keeps the original DirectComposition-only configuration.
    // Modes 2/3 experimentally add WS_EX_LAYERED, as recommended for
    // top-level WS_EX_TRANSPARENT windows. Their composition behavior must
    // be validated on Windows: WS_EX_LAYERED can affect DComp output.
    const bool layered_hit_test = options.click_through >= 2;
    const bool no_redirection = options.click_through != 3;
    DWORD extended_style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    if (no_redirection)
      extended_style |= WS_EX_NOREDIRECTIONBITMAP;
    if (options.click_through)
      extended_style |= WS_EX_TRANSPARENT;
    if (layered_hit_test)
      extended_style |= WS_EX_LAYERED;
    if (options.topmost)
      extended_style |= WS_EX_TOPMOST;
    std::cerr << "[window] click-through mode=" << options.click_through
              << ", exstyle=0x" << std::hex << extended_style << std::dec
              << "\n" << std::flush;

    hwnd_ = CreateWindowExW(
        extended_style, window_class_,
        L"Frame Overlay GPU",
        WS_POPUP, options.window_x, options.window_y,
        static_cast<int>(options.window_width),
        static_cast<int>(options.window_height),
        options.owner, nullptr, instance_, nullptr);
    if (!hwnd_)
    {
      UnregisterClassW(window_class_, instance_);
      class_registered_ = false;
      throw std::runtime_error("CreateWindowExW failed.");
    }

    if (layered_hit_test &&
        !SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA))
    {
      const DWORD error = GetLastError();
      DestroyWindow(hwnd_);
      hwnd_ = nullptr;
      UnregisterClassW(window_class_, instance_);
      class_registered_ = false;
      throw std::runtime_error(
          "SetLayeredWindowAttributes failed (Win32 error " +
          std::to_string(error) + ").");
    }
    // Show only after the overlay position has been computed.
  }

  ~VideoWindow()
  {
    std::cerr << "[shutdown] VideoWindow DestroyWindow begin\n" << std::flush;
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    if (class_registered_) UnregisterClassW(window_class_, instance_);
    std::cerr << "[shutdown] VideoWindow destructor end\n" << std::flush;
  }

  VideoWindow(const VideoWindow&) = delete;
  VideoWindow& operator=(const VideoWindow&) = delete;

  HWND handle() const noexcept { return hwnd_; }

private:
  HINSTANCE instance_ = nullptr;
  const wchar_t* window_class_ = nullptr;
  HWND hwnd_ = nullptr;
  bool class_registered_ = false;
};

// The overlay cannot be focused when click-through is active, so Esc would
// not work. Use Ctrl+Shift+F12 as an optional system-wide emergency stop.
class StopHotkey
{
public:
  StopHotkey()
  {
    registered_ = RegisterHotKey(
        nullptr, kStopHotkeyId,
        MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F12) != FALSE;
    if (!registered_)
      std::cerr << "[window] Warning: Ctrl+Shift+F12 hotkey unavailable. "
                   "Use --frames N or terminate the process.\n";
  }

  ~StopHotkey()
  {
    if (registered_)
      UnregisterHotKey(nullptr, kStopHotkeyId);
  }

private:
  bool registered_ = false;
};

// Process all available window messages, including Esc and close requests.
bool pumpMessages()
{
  MSG message = {};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
  {
    if (message.message == WM_QUIT)
      return false;
    if (message.message == WM_HOTKEY &&
        message.wParam == kStopHotkeyId)
    {
      std::cerr << "[window] Global hotkey stop requested.\n";
      return false;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return true;
}

struct MediaGeometry
{
  UINT32 surface_width = 0;
  UINT32 surface_height = 0;
  LONG visible_left = 0;
  LONG visible_top = 0;
  UINT32 visible_width = 0;
  UINT32 visible_height = 0;
  UINT32 frame_rate_numerator = 60;
  UINT32 frame_rate_denominator = 1;
  bool bt709 = true;
};

MediaGeometry readGeometry(IMFMediaType* media_type)
{
  MediaGeometry geometry;
  GUID subtype = GUID_NULL;
  check(media_type->GetGUID(MF_MT_SUBTYPE, &subtype), "MF_MT_SUBTYPE");
  if (subtype != MFVideoFormat_NV12)
    throw std::runtime_error("Media Foundation output is not NV12.");

  check(MFGetAttributeSize(media_type, MF_MT_FRAME_SIZE,
        &geometry.surface_width, &geometry.surface_height),
        "MF_MT_FRAME_SIZE");
  geometry.visible_width = geometry.surface_width;
  geometry.visible_height = geometry.surface_height;

  MFVideoArea aperture = {};
  UINT32 actual_bytes = 0;
  if (SUCCEEDED(media_type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
          reinterpret_cast<UINT8*>(&aperture), sizeof(aperture),
          &actual_bytes)) &&
      actual_bytes == sizeof(aperture) &&
      aperture.Area.cx > 0 && aperture.Area.cy > 0)
  {
    geometry.visible_left = aperture.OffsetX.value;
    geometry.visible_top = aperture.OffsetY.value;
    geometry.visible_width = static_cast<UINT32>(aperture.Area.cx);
    geometry.visible_height = static_cast<UINT32>(aperture.Area.cy);
  }

  UINT32 numerator = 0, denominator = 0;
  if (SUCCEEDED(MFGetAttributeRatio(media_type, MF_MT_FRAME_RATE,
          &numerator, &denominator)) && numerator && denominator)
  {
    geometry.frame_rate_numerator = numerator;
    geometry.frame_rate_denominator = denominator;
  }
  // HD video normally uses BT.709, but a production implementation must
  // honor MF_MT_YUV_MATRIX / color metadata and dynamic color-space changes.
  geometry.bt709 = geometry.visible_height >= 720;

  std::wcout << L"NV12 surface: "
             << geometry.surface_width << L"x" << geometry.surface_height
             << L", visible: " << geometry.visible_width
             << L"x" << geometry.visible_height
             << L" at (" << geometry.visible_left
             << L"," << geometry.visible_top << L")"
             << L", fps: " << geometry.frame_rate_numerator
             << L"/" << geometry.frame_rate_denominator
             << L", matrix: " << (geometry.bt709 ? L"BT.709" : L"BT.601")
             << L" (heuristic)\n";
  return geometry;
}

RECT visibleRect(const MediaGeometry& geometry,
                 const D3D11_TEXTURE2D_DESC& texture)
{
  const LONG left = std::clamp(geometry.visible_left,
      0L, static_cast<LONG>(texture.Width) - 1);
  const LONG top = std::clamp(geometry.visible_top,
      0L, static_cast<LONG>(texture.Height) - 1);

  const LONG right = std::clamp(
      left + static_cast<LONG>(geometry.visible_width),
      left + 1, static_cast<LONG>(texture.Width));
  const LONG bottom = std::clamp(
      top + static_cast<LONG>(geometry.visible_height),
      top + 1, static_cast<LONG>(texture.Height));
  return RECT{left, top, right, bottom};
}

RECT aspectFitRect(const RECT& source, UINT target_width, UINT target_height)
{
  const double source_width = static_cast<double>(source.right - source.left);
  const double source_height = static_cast<double>(source.bottom - source.top);
  const double factor = std::min(
      static_cast<double>(target_width) / source_width,
      static_cast<double>(target_height) / source_height);

  const LONG width = static_cast<LONG>(std::round(source_width * factor));
  const LONG height = static_cast<LONG>(std::round(source_height * factor));
  const LONG left = (static_cast<LONG>(target_width) - width) / 2;
  const LONG top = (static_cast<LONG>(target_height) - height) / 2;
  return RECT{left, top, left + width, top + height};
}

class GpuVideoRenderer
{
public:
  GpuVideoRenderer(ID3D11Device* device,
                   ID3D11DeviceContext* context,
                   IDXGISwapChain1* swapchain, HWND window, UINT vsync)
    : device_(device), context_(context), swapchain_(swapchain),
      window_(window), vsync_(vsync)
  {
    check(device_->QueryInterface(IID_ID3D11VideoDevice,
          reinterpret_cast<void**>(video_device_.put())),
          "QueryInterface(ID3D11VideoDevice)");
    check(context_->QueryInterface(IID_ID3D11VideoContext,
          reinterpret_cast<void**>(video_context_.put())),
          "QueryInterface(ID3D11VideoContext)");

    DXGI_SWAP_CHAIN_DESC1 description = {};
    check(swapchain_->GetDesc1(&description), "SwapChain::GetDesc1");
    current_width_ = description.Width;
    current_height_ = description.Height;
  }

  ~GpuVideoRenderer()
  {
    std::cerr << "[shutdown] GpuVideoRenderer destructor begin\n"
              << std::flush;
    // COM members are released immediately after the destructor body.
  }

  bool draw(IMFDXGIBuffer* dxgi_buffer, const MediaGeometry& geometry,
            bool trace)
  {
    RECT client = {};
    GetClientRect(window_, &client);
    const LONG client_width = client.right - client.left;
    const LONG client_height = client.bottom - client.top;
    if (client_width < 1 || client_height < 1 || IsIconic(window_))
      return false;

    if (trace) std::cerr << "[frame] GetResource begin" << std::endl;
    ComPtr<ID3D11Texture2D> input_texture;
    check(dxgi_buffer->GetResource(IID_ID3D11Texture2D,
          reinterpret_cast<void**>(input_texture.put())),
          "IMFDXGIBuffer::GetResource");
    UINT subresource_index = 0;
    check(dxgi_buffer->GetSubresourceIndex(&subresource_index),
          "IMFDXGIBuffer::GetSubresourceIndex");
    D3D11_TEXTURE2D_DESC input_description = {};
    input_texture->GetDesc(&input_description);
    if (input_description.Format != DXGI_FORMAT_NV12)
      throw std::runtime_error("GPU texture format changed from NV12.");
    if (trace) std::cerr << "[frame] GetResource end" << std::endl;

    const UINT mip_levels = std::max(1U, input_description.MipLevels);
    const UINT array_slice = subresource_index / mip_levels;
    const UINT mip_slice = subresource_index % mip_levels;
    if (array_slice >= input_description.ArraySize)
      throw std::runtime_error("MF supplied an out-of-range subresource index.");

    const UINT width = static_cast<UINT>(client_width);
    const UINT height = static_cast<UINT>(client_height);
    if (trace) std::cerr << "[frame] ensureRenderTargets begin" << std::endl;
    ensureRenderTargets(
        input_description.Width, input_description.Height,
        width, height, geometry.frame_rate_numerator,
        geometry.frame_rate_denominator, geometry.bt709);
    if (trace) std::cerr << "[frame] ensureRenderTargets end" << std::endl;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_view_description = {};
    input_view_description.FourCC = 0;
    input_view_description.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    input_view_description.Texture2D.MipSlice = mip_slice;
    input_view_description.Texture2D.ArraySlice = array_slice;

    if (trace) std::cerr << "[frame] CreateVideoProcessorInputView begin" << std::endl;
    ComPtr<ID3D11VideoProcessorInputView> input_view;
    check(video_device_->CreateVideoProcessorInputView(
          input_texture.get(), enumerator_.get(),
          &input_view_description, input_view.put()),
          "CreateVideoProcessorInputView(NV12)");
    if (trace) std::cerr << "[frame] CreateVideoProcessorInputView end" << std::endl;

    const RECT source_rect = visibleRect(geometry, input_description);
    const RECT destination_rect = aspectFitRect(source_rect, width, height);
    const RECT output_rect = {0, 0,
        static_cast<LONG>(width), static_cast<LONG>(height)};
    video_context_->VideoProcessorSetStreamSourceRect(
        processor_.get(), 0, TRUE, &source_rect);
    video_context_->VideoProcessorSetStreamDestRect(
        processor_.get(), 0, TRUE, &destination_rect);
    video_context_->VideoProcessorSetOutputTargetRect(
        processor_.get(), TRUE, &output_rect);

    D3D11_VIDEO_PROCESSOR_STREAM stream = {};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.get();
    // One decoded progressive sample is presented independently per call.
    // Do not use global playback-frame numbers as stream-local indices.
    stream.InputFrameOrField = 0;
    stream.OutputIndex = 0;

    ComPtr<ID3D11InfoQueue> info_queue;
    if (SUCCEEDED(device_->QueryInterface(
            IID_ID3D11InfoQueue,
            reinterpret_cast<void**>(info_queue.put()))))
      info_queue->ClearStoredMessages();

    if (trace)
      std::cerr << "[frame] VideoProcessorBlt begin\n" << std::flush;
    const HRESULT blt_result = video_context_->VideoProcessorBlt(
        processor_.get(), output_view_.get(), 0, 1, &stream);
    if (trace)
      std::cerr << "[frame] VideoProcessorBlt end, HRESULT=0x"
                << std::hex << static_cast<unsigned>(blt_result)
                << std::dec << "\n" << std::flush;
    if (FAILED(blt_result))
    {
      std::cerr << "VideoProcessorBlt input NV12 "
                << input_description.Width << "x" << input_description.Height
                << " (array=" << input_description.ArraySize
                << ", bind=0x" << std::hex << input_description.BindFlags
                << ", misc=0x" << input_description.MiscFlags << std::dec
                << ", subresource=" << subresource_index << "), output BGRA "
                << width << "x" << height
                << ", source rect=(" << source_rect.left << ","
                << source_rect.top << "," << source_rect.right << ","
                << source_rect.bottom << "), target rect=("
                << destination_rect.left << "," << destination_rect.top
                << "," << destination_rect.right << ","
                << destination_rect.bottom << ")\n";
      dumpD3D11Messages(device_);
    }
    check(blt_result, "VideoProcessorBlt");

    ComPtr<ID3D11Texture2D> back_buffer;
    check(swapchain_->GetBuffer(0, IID_ID3D11Texture2D,
          reinterpret_cast<void**>(back_buffer.put())),
          "SwapChain::GetBuffer");

    // Transparent background (premultiplied alpha 0). Do not copy the
    // Video Processor's opaque background into the composition swap chain.
    ComPtr<ID3D11RenderTargetView> render_target;
    check(device_->CreateRenderTargetView(
          back_buffer.get(), nullptr, render_target.put()),
          "CreateRenderTargetView(composition buffer)");
    const FLOAT transparent[4] = {0.f, 0.f, 0.f, 0.f};
    context_->ClearRenderTargetView(render_target.get(), transparent);
    render_target.reset();

    // The NV12 video is opaque. Only copy the fitted video rectangle.
    // Everything outside stays alpha=0 and reveals the desktop/Emacs.
    D3D11_BOX video_box = {};
    video_box.left = static_cast<UINT>(destination_rect.left);
    video_box.top = static_cast<UINT>(destination_rect.top);
    video_box.front = 0;
    video_box.right = static_cast<UINT>(destination_rect.right);
    video_box.bottom = static_cast<UINT>(destination_rect.bottom);
    video_box.back = 1;
    if (trace)
      std::cerr << "[frame] CopySubresourceRegion begin\n" << std::flush;
    context_->CopySubresourceRegion(
        back_buffer.get(), 0,
        video_box.left, video_box.top, 0,
        output_texture_.get(), 0, &video_box);
    if (trace)
      std::cerr << "[frame] CopySubresourceRegion end\n" << std::flush;

    // Release the back buffer before a subsequent ResizeBuffers().
    back_buffer.reset();
    if (trace)
      std::cerr << "[frame] Present begin\n" << std::flush;
    const HRESULT present_result = swapchain_->Present(vsync_, 0);
    if (trace)
      std::cerr << "[frame] Present end, HRESULT=0x"
                << std::hex << static_cast<unsigned>(present_result)
                << std::dec << "\n" << std::flush;
    if (FAILED(present_result))
    {
      const HRESULT removed_reason = device_->GetDeviceRemovedReason();
      std::cerr << "[d3d11] GetDeviceRemovedReason=0x"
                << std::hex << std::uppercase
                << static_cast<uint32_t>(removed_reason)
                << std::dec << "\n" << std::flush;
      dumpD3D11Messages(device_);
    }
    check(present_result, "SwapChain::Present");
    ++frame_index_;
    return true;
  }

private:
  void ensureRenderTargets(UINT input_width, UINT input_height,
                           UINT output_width, UINT output_height,
                           UINT frame_rate_numerator,
                           UINT frame_rate_denominator, bool bt709)
  {
    const bool target_changed =
        current_width_ != output_width ||
        current_height_ != output_height;

    const bool processor_changed =
        !processor_ ||
        target_changed ||
        input_width_ != input_width ||
        input_height_ != input_height ||
        frame_rate_numerator_ != frame_rate_numerator ||
        frame_rate_denominator_ != frame_rate_denominator ||
        bt709_ != bt709;

    if (!processor_changed) return;

    // Release GPU views before resizing a flip-model swap chain.
    output_view_.reset();
    output_texture_.reset();
    processor_.reset();
    enumerator_.reset();

    if (target_changed)
    {
      context_->ClearState();
      check(swapchain_->ResizeBuffers(0, output_width, output_height,
            DXGI_FORMAT_UNKNOWN, 0), "SwapChain::ResizeBuffers");
      current_width_ = output_width;
      current_height_ = output_height;
      std::wcout << L"Window resized: " << current_width_
                 << L"x" << current_height_ << L"\n";
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content = {};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = DXGI_RATIONAL{
        frame_rate_numerator, frame_rate_denominator};
    content.InputWidth = input_width;
    content.InputHeight = input_height;
    content.OutputFrameRate = DXGI_RATIONAL{
        frame_rate_numerator, frame_rate_denominator};
    content.OutputWidth = output_width;
    content.OutputHeight = output_height;
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    check(video_device_->CreateVideoProcessorEnumerator(
          &content, enumerator_.put()),
          "CreateVideoProcessorEnumerator");

    UINT input_support = 0, output_support = 0;
    check(enumerator_->CheckVideoProcessorFormat(
          DXGI_FORMAT_NV12, &input_support),
          "CheckVideoProcessorFormat(NV12)");
    check(enumerator_->CheckVideoProcessorFormat(
          DXGI_FORMAT_B8G8R8A8_UNORM, &output_support),
          "CheckVideoProcessorFormat(BGRA)");
    if (!(input_support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
        !(output_support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
      throw std::runtime_error(
          "Selected GPU video processor does not support NV12 -> BGRA.");

    check(video_device_->CreateVideoProcessor(
          enumerator_.get(), 0, processor_.put()),
          "CreateVideoProcessor");

    D3D11_TEXTURE2D_DESC output_description = {};
    output_description.Width = output_width;
    output_description.Height = output_height;
    output_description.MipLevels = 1;
    output_description.ArraySize = 1;
    output_description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    output_description.SampleDesc.Count = 1;
    output_description.Usage = D3D11_USAGE_DEFAULT;
    output_description.BindFlags = D3D11_BIND_RENDER_TARGET;
    check(device_->CreateTexture2D(
          &output_description, nullptr, output_texture_.put()),
          "CreateTexture2D(BGRA output)");

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view_description = {};
    output_view_description.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    output_view_description.Texture2D.MipSlice = 0;
    check(video_device_->CreateVideoProcessorOutputView(
          output_texture_.get(), enumerator_.get(),
          &output_view_description, output_view_.put()),
          "CreateVideoProcessorOutputView");

    // Force the RGB output video rectangle to be fully opaque. The
    // surrounding pixels in the composition back buffer remain alpha=0.
    video_context_->VideoProcessorSetOutputAlphaFillMode(
        processor_.get(), D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE, 0);

    video_context_->VideoProcessorSetStreamFrameFormat(
        processor_.get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    video_context_->VideoProcessorSetStreamAutoProcessingMode(
        processor_.get(), 0, FALSE);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE source_color = {};
    source_color.YCbCr_Matrix = bt709 ? 1U : 0U;
    source_color.Nominal_Range = 1; // Conventional video range (16..235).
    video_context_->VideoProcessorSetStreamColorSpace(
        processor_.get(), 0, &source_color);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE destination_color = {};
    destination_color.RGB_Range = 0; // Full-range RGB (0..255).
    video_context_->VideoProcessorSetOutputColorSpace(
        processor_.get(), &destination_color);

    D3D11_VIDEO_COLOR black = {};
    black.RGBA.R = 0.0f;
    black.RGBA.G = 0.0f;
    black.RGBA.B = 0.0f;
    black.RGBA.A = 1.0f;
    video_context_->VideoProcessorSetOutputBackgroundColor(
        processor_.get(), FALSE, &black);

    input_width_ = input_width;
    input_height_ = input_height;
    frame_rate_numerator_ = frame_rate_numerator;
    frame_rate_denominator_ = frame_rate_denominator;
    bt709_ = bt709;
  }

  ID3D11Device* device_;                  // Borrowed; owned by runPlayer().
  ID3D11DeviceContext* context_;          // Borrowed.
  IDXGISwapChain1* swapchain_;            // Borrowed.
  HWND window_;
  UINT vsync_;

  ComPtr<ID3D11VideoDevice> video_device_;
  ComPtr<ID3D11VideoContext> video_context_;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  ComPtr<ID3D11VideoProcessor> processor_;
  ComPtr<ID3D11Texture2D> output_texture_;
  ComPtr<ID3D11VideoProcessorOutputView> output_view_;

  UINT current_width_ = 0;
  UINT current_height_ = 0;
  UINT input_width_ = 0;
  UINT input_height_ = 0;
  UINT frame_rate_numerator_ = 0;
  UINT frame_rate_denominator_ = 0;
  bool bt709_ = true;
  UINT frame_index_ = 0;
};

// Keep all Win32/D3D/MF lifetime on the GPU worker, never on Emacs' Lisp thread.
class WorkerClock
{
public:
  void reset() noexcept { started_ = false; }

  bool wait(LONGLONG timestamp,
            const std::atomic<bool>& quit,
            const std::atomic<bool>& paused)
  {
    const auto now = std::chrono::steady_clock::now();
    if (!started_)
    {
      base_ = now;
      first_ = timestamp;
      started_ = true;
    }
    const auto due = base_ +
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<double>(
              static_cast<double>(std::max<LONGLONG>(0, timestamp - first_)) /
              10000000.0));

    while (std::chrono::steady_clock::now() < due)
    {
      if (quit.load() || paused.load() || !pumpMessages())
        return false;
      const auto remaining = due - std::chrono::steady_clock::now();
      const auto milliseconds = std::chrono::duration_cast<
          std::chrono::milliseconds>(remaining).count();
      MsgWaitForMultipleObjectsEx(
          0, nullptr, static_cast<DWORD>(
              std::clamp<int64_t>(milliseconds, 1, 20)),
          QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return !quit.load() && !paused.load() && pumpMessages();
  }

private:
  bool started_ = false;
  LONGLONG first_ = 0;
  std::chrono::steady_clock::time_point base_{};
};

// Calculate the same fixed/fit behavior as the existing CPU overlay.
bool synchronizeGpuWindow(HWND window, const GpuOverlaySettings& settings,
                          const MediaGeometry& geometry)
{
  if (!IsWindow(settings.anchor) || !IsWindow(settings.owner) ||
      !IsWindow(window))
    return false;

  if (IsIconic(settings.owner) || !IsWindowVisible(settings.owner))
  {
    ShowWindow(window, SW_HIDE);
    return true;
  }

  RECT client{};
  if (!GetClientRect(settings.anchor, &client))
    return false;
  POINT origin{client.left, client.top};
  if (!ClientToScreen(settings.anchor, &origin))
    return false;

  const int client_width = client.right - client.left;
  const int client_height = client.bottom - client.top;
  if (client_width <= 0 || client_height <= 0 ||
      geometry.visible_width == 0 || geometry.visible_height == 0)
    return false;

  const double source_width = geometry.visible_width;
  const double source_height = geometry.visible_height;
  const double factor = settings.size_mode == 0
      ? settings.scale
      : std::min({1.0,
          (client_width * settings.frame_ratio) / source_width,
          (client_height * settings.frame_ratio) / source_height});

  if (!std::isfinite(factor) || factor <= 0.0)
    return false;

  const int width = std::clamp(
      static_cast<int>(std::lround(source_width * factor)), 1, 16384);
  const int height = std::clamp(
      static_cast<int>(std::lround(source_height * factor)), 1, 16384);

  const int left = origin.x + settings.margin_x;
  const int right = origin.x + client_width - width - settings.margin_x;
  const int top = origin.y + settings.margin_y;
  const int bottom = origin.y + client_height - height - settings.margin_y;
  int x = left;
  int y = top;
  switch (settings.position)
  {
  case 1: x = right; y = top; break;
  case 2: x = left; y = bottom; break;
  case 3: x = right; y = bottom; break;
  case 4:
    x = origin.x + (client_width - width) / 2;
    y = origin.y + (client_height - height) / 2;
    break;
  default: break;
  }

  // Match the CPU overlay: oversized fixed-scale videos must not place
  // their top/left corner outside the Emacs frame client area.
  x = std::max<int>(x, origin.x);
  y = std::max<int>(y, origin.y);

  RECT current{};
  if (!GetWindowRect(window, &current))
    return false;
  const bool visible = IsWindowVisible(window) != FALSE;
  if (visible && current.left == x && current.top == y &&
      current.right - current.left == width &&
      current.bottom - current.top == height)
    return true;

  UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW;
  HWND insert_after = nullptr;
  if (visible)
  {
    // Geometry changes must not raise the overlay above other applications.
    flags |= SWP_NOZORDER;
  }
  else
  {
    // Each new video creates a hidden popup. Place it immediately above
    // its owner, not at the top of the desktop's normal window group.
    const bool owner_topmost =
        (GetWindowLongPtrW(settings.owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const bool overlay_topmost =
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    HWND previous = GetWindow(settings.owner, GW_HWNDPREV);
    if (previous == window && owner_topmost == overlay_topmost)
    {
      flags |= SWP_NOZORDER;
    }
    else
    {
      if (previous == window)
        previous = GetWindow(window, GW_HWNDPREV);

      // Inserting after a topmost window would make this popup topmost.
      // At the boundary of the two Z-order groups, use the group head.
      if (!previous || (!owner_topmost &&
          (GetWindowLongPtrW(previous, GWL_EXSTYLE) & WS_EX_TOPMOST)))
      {
        insert_after = owner_topmost ? HWND_TOPMOST :
            (overlay_topmost ? HWND_NOTOPMOST : HWND_TOP);
      }
      else
        insert_after = previous;
    }
  }

  return SetWindowPos(window, insert_after, x, y, width, height,
      flags) != FALSE;
}

} // namespace

GpuOverlayBackend::~GpuOverlayBackend()
{
  shutdown();
}

bool GpuOverlayBackend::start(const GpuOverlaySettings& settings) noexcept
{
  shutdown();

  if (!IsWindow(settings.anchor) || !IsWindow(settings.owner) ||
      settings.file.empty() || settings.adapter_index < 0 ||
      settings.alpha < 0 || settings.alpha > 255 ||
      settings.audio_volume < 0 || settings.audio_volume > 100)
    return false;

  quit_.store(false);
  paused_.store(false);
  geometry_dirty_.store(true);
  alpha_.store(settings.alpha);
  audio_volume_.store(settings.audio_volume);
  audio_muted_.store(settings.audio_muted);
  audio_state_.store(0);
  {
    std::lock_guard<std::mutex> guard(error_mutex_);
    audio_error_.clear();
  }
  state_.store(GpuOverlayState::Starting);
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    last_error_.clear();
  }

  try
  {
    worker_ = std::thread([this, settings] { workerMain(settings); });
    return true;
  }
  catch (...)
  {
    state_.store(GpuOverlayState::Error);
    setError("Failed to create the GPU playback thread");
    return false;
  }
}

void GpuOverlayBackend::stop() noexcept
{
  // The worker remains alive to keep the last video texture visible.
  paused_.store(true);
  const auto current = state_.load();
  if (current == GpuOverlayState::Playing ||
      current == GpuOverlayState::Starting ||
      current == GpuOverlayState::Finished)
    state_.store(GpuOverlayState::Stopped);
}

void GpuOverlayBackend::shutdown() noexcept
{
  quit_.store(true);
  if (worker_.joinable())
    worker_.join();
  state_.store(GpuOverlayState::Stopped);
  geometry_dirty_.store(false);
  audio_state_.store(0);
}

bool GpuOverlayBackend::sync() noexcept
{
  if (!worker_.joinable())
    return false;
  geometry_dirty_.store(true);
  return true;
}

bool GpuOverlayBackend::setOpacity(int alpha) noexcept
{
  if (alpha < 0 || alpha > 255 || !worker_.joinable())
    return false;
  alpha_.store(alpha);
  return true;
}

bool GpuOverlayBackend::setAudioVolume(int volume) noexcept
{
  if (volume < 0 || volume > 100 || !worker_.joinable())
    return false;
  audio_volume_.store(volume);
  return true;
}

bool GpuOverlayBackend::setAudioMuted(bool muted) noexcept
{
  if (!worker_.joinable()) return false;
  audio_muted_.store(muted);
  return true;
}

int GpuOverlayBackend::audioState() const noexcept
{
  return audio_state_.load();
}

std::string GpuOverlayBackend::audioLastError() const
{
  std::lock_guard<std::mutex> guard(error_mutex_);
  return audio_error_;
}

bool GpuOverlayBackend::active() const noexcept
{
  return worker_.joinable();
}

GpuOverlayState GpuOverlayBackend::state() const noexcept
{
  return state_.load();
}

std::string GpuOverlayBackend::lastError() const
{
  std::lock_guard<std::mutex> lock(error_mutex_);
  return last_error_;
}

void GpuOverlayBackend::setError(const std::string& message) noexcept
{
  try
  {
    std::lock_guard<std::mutex> lock(error_mutex_);
    last_error_ = message;
  }
  catch (...)
  {
  }
}

void GpuOverlayBackend::workerMain(GpuOverlaySettings settings) noexcept
{
  try
  {
    // Runtime initializes and tears down COM + Media Foundation on this thread.
    Runtime runtime;
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_IDXGIFactory1,
          reinterpret_cast<void**>(factory.put())),
          "CreateDXGIFactory1");
    ComPtr<IDXGIAdapter1> adapter;
    check(factory->EnumAdapters1(
          static_cast<UINT>(settings.adapter_index), adapter.put()),
          "EnumAdapters1");
    DXGI_ADAPTER_DESC1 adapter_desc{};
    check(adapter->GetDesc1(&adapter_desc), "IDXGIAdapter1::GetDesc1");
    if (adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
      throw std::runtime_error("Software adapter is not supported");

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    constexpr UINT create_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT |
                                  D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    check(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
          create_flags, nullptr, 0, D3D11_SDK_VERSION,
          device.put(), &level, context.put()), "D3D11CreateDevice");

    // Required when MF decoder and our GPU renderer share the device.
    ComPtr<ID3D10Multithread> multithread;
    check(context->QueryInterface(IID_ID3D10Multithread,
          reinterpret_cast<void**>(multithread.put())),
          "QueryInterface(ID3D10Multithread)");
    multithread->SetMultithreadProtected(TRUE);

    ComPtr<IMFDXGIDeviceManager> manager;
    UINT reset_token = 0;
    check(MFCreateDXGIDeviceManager(&reset_token, manager.put()),
          "MFCreateDXGIDeviceManager");
    check(manager->ResetDevice(device.get(), reset_token), "ResetDevice");

    ComPtr<IMFAttributes> attributes;
    check(MFCreateAttributes(attributes.put(), 4), "MFCreateAttributes");
    check(attributes->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.get()),
          "MF_SOURCE_READER_D3D_MANAGER");
    check(attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE),
          "MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS");
    check(attributes->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, FALSE),
          "MF_SOURCE_READER_DISABLE_DXVA");
    check(attributes->SetUINT32(MF_READWRITE_D3D_OPTIONAL, FALSE),
          "MF_READWRITE_D3D_OPTIONAL");

    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromURL(
          settings.file.c_str(), attributes.get(), reader.put()),
          "MFCreateSourceReaderFromURL");
    check(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE),
          "Disable non-video streams");
    check(reader->SetStreamSelection(
          MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE),
          "Select video stream");

    ComPtr<IMFMediaType> desired_type;
    check(MFCreateMediaType(desired_type.put()), "MFCreateMediaType");
    check(desired_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video),
          "Set media type major");
    check(desired_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12),
          "Set media type subtype");
    check(reader->SetCurrentMediaType(
          MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, desired_type.get()),
          "SetCurrentMediaType(NV12)");

    ComPtr<IMFMediaType> negotiated_type;
    check(reader->GetCurrentMediaType(
          MF_SOURCE_READER_FIRST_VIDEO_STREAM, negotiated_type.put()),
          "GetCurrentMediaType");
    MediaGeometry geometry = readGeometry(negotiated_type.get());

    Options window_options;
    window_options.owner = settings.owner;
    window_options.window_width = 1;
    window_options.window_height = 1;
    window_options.window_x = 0;
    window_options.window_y = 0;
    window_options.click_through = 2; // Verified layered+DComp mode.
    window_options.topmost = 0;
    window_options.vsync = 1;
    VideoWindow window(window_options);

    ComPtr<IDXGIFactory2> factory2;
    check(factory->QueryInterface(IID_IDXGIFactory2,
          reinterpret_cast<void**>(factory2.put())),
          "QueryInterface(IDXGIFactory2)");
    DXGI_SWAP_CHAIN_DESC1 swapchain_desc{};
    swapchain_desc.Width = 1;
    swapchain_desc.Height = 1;
    swapchain_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    swapchain_desc.SampleDesc.Count = 1;
    swapchain_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapchain_desc.BufferCount = 2;
    swapchain_desc.Scaling = DXGI_SCALING_STRETCH;
    swapchain_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    swapchain_desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    ComPtr<IDXGISwapChain1> swapchain;
    check(factory2->CreateSwapChainForComposition(
          device.get(), &swapchain_desc, nullptr, swapchain.put()),
          "CreateSwapChainForComposition");

    ComPtr<IDXGIDevice> dxgi_device;
    check(device->QueryInterface(IID_IDXGIDevice,
          reinterpret_cast<void**>(dxgi_device.put())),
          "QueryInterface(IDXGIDevice)");
    ComPtr<IDCompositionDevice> composition;
    check(DCompositionCreateDevice(dxgi_device.get(),
          __uuidof(IDCompositionDevice),
          reinterpret_cast<void**>(composition.put())),
          "DCompositionCreateDevice");
    ComPtr<IDCompositionTarget> target;
    check(composition->CreateTargetForHwnd(
          window.handle(), TRUE, target.put()),
          "CreateTargetForHwnd");
    ComPtr<IDCompositionVisual> visual;
    check(composition->CreateVisual(visual.put()), "CreateVisual");
    check(visual->SetContent(swapchain.get()), "SetContent");

    // Create once; opacity changes never require GPU pixel readback.
    ComPtr<IDCompositionEffectGroup> opacity_effect;
    check(composition->CreateEffectGroup(opacity_effect.put()),
          "CreateEffectGroup");
    int applied_alpha = alpha_.load();
    check(opacity_effect->SetOpacity(applied_alpha / 255.0f),
          "SetOpacity");
    check(visual->SetEffect(opacity_effect.get()), "SetEffect");
    check(target->SetRoot(visual.get()), "SetRoot");
    check(composition->Commit(), "Commit");

    GpuVideoRenderer renderer(device.get(), context.get(),
                             swapchain.get(), window.handle(), 1);
    WorkerClock clock;
    std::unique_ptr<WasapiAudioRenderer> audio;
    const auto openAudio = [&] {
      audio.reset();
      if (!settings.audio_enabled) return;
      audio = std::make_unique<WasapiAudioRenderer>(
          audio_volume_, audio_muted_, quit_, paused_);
      const bool ready = audio->open(settings.file);
      audio_state_.store(static_cast<int>(audio->state()));
      if (!ready)
      {
        std::lock_guard<std::mutex> guard(error_mutex_);
        audio_error_ = audio->lastError();
        if (!audio_error_.empty())
          std::cerr << "[audio] playback disabled: " << audio_error_ << "\n";
      }
    };
    openAudio();
    bool audio_start_requested = false;
    bool visible_sample = false;
    ComPtr<IMFDXGIBuffer> last_buffer;
    if (!paused_.load())
      state_.store(GpuOverlayState::Playing);

    while (!quit_.load())
    {
      if (!pumpMessages())
        break;
      if (audio)
      {
        audio_state_.store(static_cast<int>(audio->state()));
        if (audio->state() == WasapiAudioRenderer::State::Error)
        {
          std::lock_guard<std::mutex> guard(error_mutex_);
          audio_error_ = audio->lastError();
        }
      }

      // These commands are applied only on the worker's window/D3D thread.
      const int requested_alpha = alpha_.load();
      if (applied_alpha != requested_alpha)
      {
        check(opacity_effect->SetOpacity(requested_alpha / 255.0f),
              "SetOpacity(dynamic)");
        check(composition->Commit(), "Commit(dynamic opacity)");
        applied_alpha = requested_alpha;
      }

      const bool geometry_changed = geometry_dirty_.exchange(false);
      if (geometry_changed || !visible_sample)
      {
        if (geometry_changed || last_buffer)
        {
          if (synchronizeGpuWindow(window.handle(), settings, geometry) &&
              last_buffer && !IsIconic(settings.owner))
            renderer.draw(last_buffer.get(), geometry, false);
        }
      }

      if (paused_.load() || state_.load() == GpuOverlayState::Finished)
      {
        // No video or Lisp timer runs when stopped; retained DComp frame stays.
        MsgWaitForMultipleObjectsEx(0, nullptr, 100,
                                    QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        continue;
      }

      DWORD actual_stream = 0;
      DWORD flags = 0;
      LONGLONG timestamp = 0;
      ComPtr<IMFSample> sample;
      check(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
            &actual_stream, &flags, &timestamp, sample.put()), "ReadSample");

      if (flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED |
                   MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED))
      {
        ComPtr<IMFMediaType> updated_type;
        check(reader->GetCurrentMediaType(
              MF_SOURCE_READER_FIRST_VIDEO_STREAM, updated_type.put()),
              "GetCurrentMediaType(after change)");
        geometry = readGeometry(updated_type.get());
        geometry_dirty_.store(true);
      }

      if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
      {
        if (settings.loop && !quit_.load())
        {
          PROPVARIANT seek_position{};
          seek_position.vt = VT_I8;
          seek_position.hVal.QuadPart = 0;
          check(reader->SetCurrentPosition(GUID_NULL, seek_position),
                "SetCurrentPosition(loop)");
          clock.reset();
          openAudio();
          audio_start_requested = false;
          continue;
        }
        state_.store(GpuOverlayState::Finished);
        paused_.store(true);
        continue;
      }

      if (!sample)
        continue;
      ComPtr<IMFMediaBuffer> buffer;
      check(sample->GetBufferByIndex(0, buffer.put()),
            "GetBufferByIndex");
      ComPtr<IMFDXGIBuffer> dxgi_buffer;
      check(buffer->QueryInterface(IID_IMFDXGIBuffer,
            reinterpret_cast<void**>(dxgi_buffer.put())),
            "IMFDXGIBuffer: hardware output required");

      if (audio && !audio_start_requested &&
          audio->state() == WasapiAudioRenderer::State::Ready)
      {
        // Gate the sound until the first video sample is available.
        audio->play();
        audio_start_requested = true;
      }
      // Audio is master when its hardware clock is available. In the
      // startup gap and for silent content retain the existing video clock.
      LONGLONG audio_pts = 0;
      if (audio && audio->mediaTime(audio_pts))
      {
        while (timestamp > audio_pts + 10000) // 1ms timing tolerance.
        {
          if (quit_.load() || paused_.load() || !pumpMessages()) break;
          const DWORD wait_ms = static_cast<DWORD>(
              std::clamp<LONGLONG>((timestamp - audio_pts) / 10000, 1, 10));
          MsgWaitForMultipleObjectsEx(0, nullptr, wait_ms,
              QS_ALLINPUT, MWMO_INPUTAVAILABLE);
          if (!audio->mediaTime(audio_pts)) break;
        }
      }
      else if (!clock.wait(timestamp, quit_, paused_))
        continue;
      if (quit_.load() || paused_.load())
        continue;

      if (!IsWindow(settings.anchor) || !IsWindow(settings.owner))
        break;

      // The first real sample may update the display aperture (1088->1080).
      if (!visible_sample || geometry_dirty_.exchange(false))
        synchronizeGpuWindow(window.handle(), settings, geometry);

      if (renderer.draw(dxgi_buffer.get(), geometry, false))
      {
        last_buffer.reset();
        dxgi_buffer->AddRef();
        *last_buffer.put() = dxgi_buffer.get();
        visible_sample = true;
      }
    }
  }
  catch (const std::exception& error)
  {
    setError(error.what());
    state_.store(GpuOverlayState::Error);
    return;
  }
  catch (...)
  {
    setError("Unknown error in the GPU playback thread");
    state_.store(GpuOverlayState::Error);
    return;
  }

  if (!quit_.load() && state_.load() != GpuOverlayState::Error)
    state_.store(GpuOverlayState::Stopped);
}
