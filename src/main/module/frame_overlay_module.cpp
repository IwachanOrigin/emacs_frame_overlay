// SPDX-License-Identifier: GPL-3.0-or-later

#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE

#include <windows.h>
#include <wincodec.h>
#include "video_player.hpp"
#include "playback_controller.hpp"
#include "video_performance.hpp"
#include "gpu_overlay_backend.hpp"
#include <array>
#include <stdint.h>
#include <limits.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include <emacs-module.h>
}

int plugin_is_GPL_compatible;

static HWND g_anchor = NULL;
static HWND g_owner = NULL;
static HWND g_overlay = NULL;

static int g_width = 260;
static int g_height = 180;
static int g_margin_x = 24;
static int g_margin_y = 24;
static BYTE g_alpha = 160;

static HBITMAP g_bitmap = NULL;
static SIZE g_bitmap_size = {0, 0};
static SIZE g_last_client_size = {0, 0};

struct PngSource
{
  std::vector<BYTE> pixels;
  UINT width = 0;
  UINT height = 0;
  UINT stride = 0;

  bool valid() const
  {
    return !pixels.empty() && width > 0 && height > 0 && stride > 0;
  }

  void clear()
  {
    pixels.clear();
    width = 0;
    height = 0;
    stride = 0;
  }
};

static PngSource g_png_source;
static PlaybackController g_playback;
static GpuOverlayBackend g_gpu;

static const wchar_t *kClassName = L"EmacsFrameOverlayPrototypeV2";

enum class OverlayPosition : int
{
  TopLeft = 0,
  TopRight = 1,
  BottomLeft = 2,
  BottomRight = 3,
  Center = 4
};

enum class OverlayMode
{
  None,
  Solid,
  Png,
};

enum class OverlaySizeMode : int
{
  Fixed = 0,
  Fit = 1,
};

static OverlayPosition g_position = OverlayPosition::BottomRight;
static OverlayMode g_overlay_mode = OverlayMode::None;
static OverlaySizeMode g_size_mode = OverlaySizeMode::Fixed;
static double g_scale = 1.0;
static double g_frame_ratio = 0.35;

template <typename T>
class ComPtr
{
public:
  ComPtr() = default;

  ~ComPtr()
  {
    reset();
  }

  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  T* get() const
  {
    return ptr_;
  }

  T** put()
  {
    reset();
    return &ptr_;
  }

  T* operator->() const
  {
    return ptr_;
  }

  explicit operator bool() const
  {
    return ptr_ != nullptr;
  }

  void reset()
  {
    if (ptr_) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

private:
  T* ptr_ = nullptr;
};

static void deleteBitmap()
{
  if (g_bitmap)
  {
    DeleteObject(g_bitmap);
    g_bitmap = NULL;
  }

  g_bitmap_size.cx = 0;
  g_bitmap_size.cy = 0;
}

static void clearPngSource()
{
  g_png_source.clear();
  g_last_client_size.cx = 0;
  g_last_client_size.cy = 0;
}

static LRESULT CALLBACK overlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  switch (msg)
  {
  case WM_NCHITTEST:
    return HTTRANSPARENT;

  case WM_MOUSEACTIVATE:
    return MA_NOACTIVATE;

  case WM_ERASEBKGND:
    return 1;

  case WM_PAINT:
  {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);

    // PNG mode is drawn by UpdateLayeredWindow.
    if (!g_bitmap)
    {
      RECT rc;
      GetClientRect(hwnd, &rc);

      HBRUSH brush = CreateSolidBrush(RGB(255, 64, 128));
      FillRect(dc, &rc, brush);
      DeleteObject(brush);

      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(255, 255, 255));

      const wchar_t *text = L"Emacs Frame Overlay";
      DrawTextW(dc, text, -1, &rc,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    EndPaint(hwnd, &ps);
    return 0;
  }

  case WM_DESTROY:
    if (hwnd == g_overlay)
    {
      g_overlay = NULL;
      g_overlay_mode = OverlayMode::None;
    }
    
    return 0;
  }

  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static bool registerOverlayClass()
{
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = overlayWndProc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
  wc.lpszClassName = kClassName;

  if (RegisterClassExW(&wc))
  {
    return true;
  }
  
  return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

static bool recreateOverlayWindow(OverlayMode mode)
{
  if (!registerOverlayClass())
    return false;

  if (g_overlay && IsWindow(g_overlay))
    DestroyWindow(g_overlay);

  g_overlay = CreateWindowExW(
    WS_EX_LAYERED |
    WS_EX_TRANSPARENT |
    WS_EX_NOACTIVATE |
    WS_EX_TOOLWINDOW,
    kClassName,
    L"",
    WS_POPUP,
    0, 0, 1, 1,
    g_owner,
    NULL,
    GetModuleHandleW(NULL),
    NULL);

  if (!g_overlay)
  {
    g_overlay_mode = OverlayMode::None;
    return false;
  }

  g_overlay_mode = mode;
  return true;
}

static bool ensureOverlayWindow(OverlayMode mode)
{
  // 同じモードのOverlayが既に存在するなら再利用する。
  if (g_overlay &&
      IsWindow(g_overlay) &&
      g_overlay_mode == mode) {
    return true;
  }

  // Solid <-> PNG の切替時だけ作り直す。
  return recreateOverlayWindow(mode);
}

static bool calculateOverlayPosition(
  const SIZE& overlay_size,
  POINT& destination)
{
  if (!g_anchor || !IsWindow(g_anchor))
    return false;

  RECT rc{};
  if (!GetClientRect(g_anchor, &rc))
    return false;

  POINT origin = { rc.left, rc.top };
  if (!ClientToScreen(g_anchor, &origin))
    return false;

  const int client_width = rc.right - rc.left;
  const int client_height = rc.bottom - rc.top;

  const int left = origin.x + g_margin_x;
  const int right = origin.x + client_width - overlay_size.cx - g_margin_x;
  const int top = origin.y + g_margin_y;
  const int bottom = origin.y + client_height - overlay_size.cy - g_margin_y;
  const int center_x = origin.x + (client_width - overlay_size.cx) / 2;
  const int center_y = origin.y + (client_height - overlay_size.cy) / 2;

  int x = right;
  int y = bottom;

  switch (g_position)
  {
  case OverlayPosition::TopLeft:
    x = left;
    y = top;
    break;

  case OverlayPosition::TopRight:
    x = right;
    y = top;
    break;

  case OverlayPosition::BottomLeft:
    x = left;
    y = bottom;
    break;

  case OverlayPosition::BottomRight:
    x = right;
    y = bottom;
    break;

  case OverlayPosition::Center:
    x = center_x;
    y = center_y;
    break;
  }

  // If the image is larger than the frame, keep its top-left corner from
  // moving outside the frame. The image itself may still extend past it.
  if (x < origin.x)
    x = origin.x;

  if (y < origin.y)
    y = origin.y;

  destination.x = x;
  destination.y = y;
  return true;
}

static bool initializeWicFactory(
  ComPtr<IWICImagingFactory>& factory,
  bool& need_co_uninitialize)
{
  const HRESULT init_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  if (FAILED(init_hr) && init_hr != RPC_E_CHANGED_MODE)
    return false;

  need_co_uninitialize = SUCCEEDED(init_hr);

  const HRESULT hr = CoCreateInstance(
    CLSID_WICImagingFactory,
    nullptr,
    CLSCTX_INPROC_SERVER,
    IID_IWICImagingFactory,
    reinterpret_cast<void**>(factory.put()));

  if (FAILED(hr))
  {
    if (need_co_uninitialize)
    {
      CoUninitialize();
      need_co_uninitialize = false;
    }
    return false;
  }

  return true;
}

struct CoUninitializeGuard
{
  bool enabled = false;

  ~CoUninitializeGuard()
  {
    if (enabled)
      CoUninitialize();
  }
};

static bool decodePngSource(const wchar_t* path, PngSource& output)
{
  if (!path || !*path)
    return false;

  bool need_co_uninitialize = false;
  CoUninitializeGuard co_guard;
  ComPtr<IWICImagingFactory> factory;

  if (!initializeWicFactory(factory, need_co_uninitialize))
    return false;

  co_guard.enabled = need_co_uninitialize;

  ComPtr<IWICBitmapDecoder> decoder;
  HRESULT hr = factory->CreateDecoderFromFilename(
    path,
    nullptr,
    GENERIC_READ,
    WICDecodeMetadataCacheOnLoad,
    decoder.put());

  if (FAILED(hr))
    return false;

  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.put());

  if (FAILED(hr))
    return false;

  UINT width = 0;
  UINT height = 0;
  hr = frame->GetSize(&width, &height);

  if (FAILED(hr) || width == 0 || height == 0)
    return false;

  if (width > UINT_MAX / 4)
    return false;

  const UINT stride = width * 4;

  if (height > UINT_MAX / stride)
    return false;

  const UINT buffer_size = stride * height;

  ComPtr<IWICFormatConverter> converter;
  hr = factory->CreateFormatConverter(converter.put());

  if (FAILED(hr))
    return false;

  hr = converter->Initialize(
    frame.get(),
    GUID_WICPixelFormat32bppPBGRA,
    WICBitmapDitherTypeNone,
    nullptr,
    0.0,
    WICBitmapPaletteTypeCustom);

  if (FAILED(hr))
    return false;

  PngSource decoded;
  decoded.width = width;
  decoded.height = height;
  decoded.stride = stride;

  try
  {
    decoded.pixels.resize(buffer_size);
  }
  catch (...)
  {
    return false;
  }

  hr = converter->CopyPixels(
    nullptr,
    stride,
    buffer_size,
    decoded.pixels.data());

  if (FAILED(hr))
    return false;

  output = std::move(decoded);
  return true;
}

static bool getAnchorClientSize(SIZE& size)
{
  if (!g_anchor || !IsWindow(g_anchor))
    return false;

  RECT rc {};
  if (!GetClientRect(g_anchor, &rc))
    return false;

  const LONG width = rc.right - rc.left;
  const LONG height = rc.bottom - rc.top;

  if (width <= 0 || height <= 0)
    return false;

  size.cx = width;
  size.cy = height;
  return true;
}

static bool calculateFixedBitmapSize(
  const PngSource& source,
  double scale,
  SIZE& size)
{
  if (!source.valid() || scale <= 0.0 || !std::isfinite(scale))
    return false;

  const double width_value =
    std::round(static_cast<double>(source.width) * scale);
  const double height_value =
    std::round(static_cast<double>(source.height) * scale);

  if (!std::isfinite(width_value) ||
      !std::isfinite(height_value) ||
      width_value < 1.0 ||
      height_value < 1.0 ||
      width_value > static_cast<double>(LONG_MAX) ||
      height_value > static_cast<double>(LONG_MAX))
  {
    return false;
  }

  size.cx = static_cast<LONG>(width_value);
  size.cy = static_cast<LONG>(height_value);
  return true;
}

static bool calculateFitBitmapSize(
  const PngSource& source,
  const SIZE& client_size,
  double frame_ratio,
  SIZE& size)
{
  if (!source.valid() ||
      client_size.cx <= 0 ||
      client_size.cy <= 0 ||
      frame_ratio <= 0.0 ||
      frame_ratio > 1.0 ||
      !std::isfinite(frame_ratio))
  {
    return false;
  }

  const double max_width =
    static_cast<double>(client_size.cx) * frame_ratio;
  const double max_height =
    static_cast<double>(client_size.cy) * frame_ratio;

  const double width_scale =
    max_width / static_cast<double>(source.width);
  const double height_scale =
    max_height / static_cast<double>(source.height);
  const double scale = std::min({1.0, width_scale, height_scale});

  return calculateFixedBitmapSize(source, scale, size);
}

static bool createBitmapFromSource(
  const PngSource& source,
  const SIZE& target_size,
  HBITMAP& output_bitmap)
{
  video_performance::ScopedMeasure measure(video_performance::Stage::BitmapBuild);
  output_bitmap = NULL;

  if (!source.valid() || target_size.cx <= 0 || target_size.cy <= 0)
    return false;

  const UINT target_width = static_cast<UINT>(target_size.cx);
  const UINT target_height = static_cast<UINT>(target_size.cy);

  if (target_width > UINT_MAX / 4)
    return false;

  const UINT target_stride = target_width * 4;

  if (target_height > UINT_MAX / target_stride)
    return false;

  const UINT target_buffer_size = target_stride * target_height;

  bool need_co_uninitialize = false;
  CoUninitializeGuard co_guard;
  ComPtr<IWICImagingFactory> factory;

  if (!initializeWicFactory(factory, need_co_uninitialize))
    return false;

  co_guard.enabled = need_co_uninitialize;

  if (source.pixels.size() > static_cast<size_t>(UINT_MAX))
    return false;

  ComPtr<IWICBitmap> source_bitmap;
  HRESULT hr = factory->CreateBitmapFromMemory(
    source.width,
    source.height,
    GUID_WICPixelFormat32bppPBGRA,
    source.stride,
    static_cast<UINT>(source.pixels.size()),
    const_cast<BYTE*>(source.pixels.data()),
    source_bitmap.put());

  if (FAILED(hr))
    return false;

  IWICBitmapSource* bitmap_source = source_bitmap.get();
  ComPtr<IWICBitmapScaler> scaler;

  if (target_width != source.width || target_height != source.height)
  {
    hr = factory->CreateBitmapScaler(scaler.put());

    if (FAILED(hr))
      return false;

    hr = scaler->Initialize(
      source_bitmap.get(),
      target_width,
      target_height,
      WICBitmapInterpolationModeFant);

    if (FAILED(hr))
      return false;

    bitmap_source = scaler.get();
  }

  IWICBitmapSource* copy_source = bitmap_source;
  WICPixelFormatGUID pixel_format {};
  hr = bitmap_source->GetPixelFormat(&pixel_format);

  if (FAILED(hr))
    return false;

  ComPtr<IWICFormatConverter> converter;
  if (!IsEqualGUID(pixel_format, GUID_WICPixelFormat32bppPBGRA))
  {
    hr = factory->CreateFormatConverter(converter.put());

    if (FAILED(hr))
      return false;

    hr = converter->Initialize(
      bitmap_source,
      GUID_WICPixelFormat32bppPBGRA,
      WICBitmapDitherTypeNone,
      nullptr,
      0.0,
      WICBitmapPaletteTypeCustom);

    if (FAILED(hr))
      return false;

    copy_source = converter.get();
  }

  BITMAPINFO bitmap_info {};
  bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bitmap_info.bmiHeader.biWidth = static_cast<LONG>(target_width);
  bitmap_info.bmiHeader.biHeight = -static_cast<LONG>(target_height);
  bitmap_info.bmiHeader.biPlanes = 1;
  bitmap_info.bmiHeader.biBitCount = 32;
  bitmap_info.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HDC screen_dc = GetDC(nullptr);

  if (!screen_dc)
    return false;

  HBITMAP bitmap = CreateDIBSection(
    screen_dc,
    &bitmap_info,
    DIB_RGB_COLORS,
    &bits,
    nullptr,
    0);

  ReleaseDC(nullptr, screen_dc);

  if (!bitmap || !bits)
  {
    if (bitmap)
      DeleteObject(bitmap);
    return false;
  }

  {
    video_performance::ScopedMeasure copy_measure(video_performance::Stage::WicCopyPixels);
    hr = copy_source->CopyPixels(
      nullptr,
      target_stride,
      target_buffer_size,
      static_cast<BYTE*>(bits));
  }

  if (FAILED(hr))
  {
    DeleteObject(bitmap);
    return false;
  }

  output_bitmap = bitmap;
  return true;
}

static void replaceBitmap(HBITMAP bitmap, const SIZE& size)
{
  deleteBitmap();
  g_bitmap = bitmap;
  g_bitmap_size = size;
}

static bool EmacsStringToWide(
  emacs_env *env,
  emacs_value value,
  std::wstring& out) noexcept
{
  try
  {
    ptrdiff_t utf8_size = 0;

    if (!env->copy_string_contents(env, value, nullptr, &utf8_size))
      return false;

    if (utf8_size <= 0)
      return false;

    std::string utf8(static_cast<size_t>(utf8_size), '\0');

    if (!env->copy_string_contents(env, value, utf8.data(), &utf8_size))
      return false;

    // copy_string_contents includes the terminating NUL in its size.
    const int source_length = static_cast<int>(utf8_size - 1);

    if (source_length < 0)
      return false;

    if (source_length == 0)
    {
      out.clear();
      return true;
    }

    const int wide_length = MultiByteToWideChar(
      CP_UTF8,
      MB_ERR_INVALID_CHARS,
      utf8.data(),
      source_length,
      nullptr,
      0);

    if (wide_length <= 0)
      return false;

    std::wstring wide(static_cast<size_t>(wide_length), L'\0');

    const int converted = MultiByteToWideChar(
      CP_UTF8,
      MB_ERR_INVALID_CHARS,
      utf8.data(),
      source_length,
      wide.data(),
      wide_length);

    if (converted != wide_length)
      return false;

    out = std::move(wide);
    return true;
  }
  catch (...)
  {
    return false;
  }
}

static bool UpdateOverlayBitmap()
{
  if (!g_overlay || !g_anchor || !g_bitmap)
    return false;

  if (!IsWindow(g_overlay) || !IsWindow(g_anchor))
    return false;

  POINT destination {};
  if (!calculateOverlayPosition(g_bitmap_size, destination))
    return false;

  POINT source = { 0, 0 };
  SIZE size = g_bitmap_size;

  HDC screen_dc = GetDC(nullptr);
  if (!screen_dc)
    return false;

  HDC memory_dc = CreateCompatibleDC(screen_dc);
  if (!memory_dc)
  {
    ReleaseDC(nullptr, screen_dc);
    return false;
  }

  HGDIOBJ old_bitmap = SelectObject(memory_dc, g_bitmap);
  if (!old_bitmap || old_bitmap == HGDI_ERROR)
  {
    DeleteDC(memory_dc);
    ReleaseDC(nullptr, screen_dc);
    return false;
  }

  BLENDFUNCTION blend = {};
  blend.BlendOp = AC_SRC_OVER;
  blend.BlendFlags = 0;
  blend.SourceConstantAlpha = g_alpha;
  blend.AlphaFormat = AC_SRC_ALPHA;

  BOOL updated = FALSE;
  {
    video_performance::ScopedMeasure measure(
      video_performance::Stage::UpdateLayeredWindow);
    updated = UpdateLayeredWindow(
      g_overlay,
      screen_dc,
      &destination,
      &size,
      memory_dc,
      &source,
      0,
      &blend,
      ULW_ALPHA);
  }

  SelectObject(memory_dc, old_bitmap);
  DeleteDC(memory_dc);
  ReleaseDC(nullptr, screen_dc);

  return updated != FALSE;
}

static bool SyncOverlay()
{
  if (!g_overlay || !g_anchor || !IsWindow(g_overlay) || !IsWindow(g_anchor))
    return false;

  if (!g_bitmap && g_overlay_mode == OverlayMode::Png)
    return true; // No decoded video frame has arrived yet.

  if (g_bitmap)
  {
    bool bitmap_changed = false;

    if (g_overlay_mode == OverlayMode::Png &&
        g_size_mode == OverlaySizeMode::Fit &&
        g_png_source.valid())
    {
      SIZE client_size {};
      if (!getAnchorClientSize(client_size))
        return false;

      if (client_size.cx != g_last_client_size.cx ||
          client_size.cy != g_last_client_size.cy)
      {
        SIZE target_size {};
        if (!calculateFitBitmapSize(
              g_png_source,
              client_size,
              g_frame_ratio,
              target_size))
        {
          return false;
        }

        if (target_size.cx != g_bitmap_size.cx ||
            target_size.cy != g_bitmap_size.cy)
        {
          HBITMAP bitmap = NULL;
          if (!createBitmapFromSource(g_png_source, target_size, bitmap))
            return false;

          replaceBitmap(bitmap, target_size);
          bitmap_changed = true;
        }

        g_last_client_size = client_size;
      }
    }

    POINT destination {};
    if (!calculateOverlayPosition(g_bitmap_size, destination))
      return false;

    RECT current_rect {};
    if (!GetWindowRect(g_overlay, &current_rect))
      return false;

    const int current_width = current_rect.right - current_rect.left;
    const int current_height = current_rect.bottom - current_rect.top;

    // A new bitmap or a changed window size requires a layered update.
    // New video frames use UpdateOverlayBitmap() directly in FvideoPump().
    if (bitmap_changed ||
        current_width != g_bitmap_size.cx ||
        current_height != g_bitmap_size.cy)
    {
      return UpdateOverlayBitmap();
    }

    // Neither the pixels nor the window position have changed.
    if (current_rect.left == destination.x &&
        current_rect.top == destination.y)
    {
      return true;
    }

    // Moving an existing layered window does not require re-uploading pixels.
    // Do not change Z-order or accidentally show a hidden overlay.
    return SetWindowPos(
      g_overlay,
      nullptr,
      destination.x,
      destination.y,
      0,
      0,
      SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
      SWP_NOOWNERZORDER) != FALSE;
  }

  SIZE size = { g_width, g_height };
  POINT destination {};

  if (!calculateOverlayPosition(size, destination))
    return false;

  return SetWindowPos(
    g_overlay,
    HWND_TOP,
    destination.x,
    destination.y,
    g_width,
    g_height,
    SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE;
}

static emacs_value Qt(emacs_env *env)
{
  return env->intern(env, "t");
}

static emacs_value Qnil(emacs_env *env)
{
  return env->intern(env, "nil");
}

static int64_t getInteger(emacs_env *env, emacs_value value)
{
  return env->extract_integer(env, value);
}

static double getFloat(emacs_env *env, emacs_value value)
{
  return env->extract_float(env, value);
}

static BYTE clampAlpha(int64_t alpha)
{
  if (alpha < 0)
    return 0;

  if (alpha > 255)
    return 255;

  return static_cast<BYTE>(alpha);
}

static OverlayPosition decodePosition(int64_t position)
{
  switch (position)
  {
  case 0:
    return OverlayPosition::TopLeft;
  case 1:
    return OverlayPosition::TopRight;
  case 2:
    return OverlayPosition::BottomLeft;
  case 4:
    return OverlayPosition::Center;
  case 3:
  default:
    return OverlayPosition::BottomRight;
  }
}

static OverlaySizeMode decodeSizeMode(int64_t size_mode)
{
  switch (size_mode)
  {
  case 1:
    return OverlaySizeMode::Fit;
  case 0:
  default:
    return OverlaySizeMode::Fixed;
  }
}

/*
 * 単色ウィンドウを生成する
 */
static emacs_value Fshow(
  emacs_env *env,
  ptrdiff_t nargs,
  emacs_value *args,
  void *data) noexcept
{
  (void)nargs;
  (void)data;

  g_gpu.shutdown();
  g_playback.stop(); // Solid mode replaces video playback.
  video_performance::Meter::stop();

  const int64_t anchor_value = getInteger(env, args[0]);
  const int64_t owner_value  = getInteger(env, args[1]);
  const int64_t width_value  = getInteger(env, args[2]);
  const int64_t height_value = getInteger(env, args[3]);
  const int64_t alpha_value  = getInteger(env, args[4]);

  g_anchor = (HWND)(uintptr_t)anchor_value;
  g_owner  = (HWND)(uintptr_t)owner_value;

  if (!IsWindow(g_anchor))
    return Qnil(env);

  if (!IsWindow(g_owner))
    g_owner = GetAncestor(g_anchor, GA_ROOT);

  if (!IsWindow(g_owner))
    return Qnil(env);

  g_width = width_value > 1 ? static_cast<int>(width_value) : 260;
  g_height = height_value > 1 ? static_cast<int>(height_value) : 180;
  g_alpha = clampAlpha(alpha_value);
  g_position = OverlayPosition::BottomRight;
  g_margin_x = 24;
  g_margin_y = 24;

  deleteBitmap();
  clearPngSource();

  // Recreate the layered window when switching between the solid mode and
  // UpdateLayeredWindow-based PNG mode.
  if (!ensureOverlayWindow(OverlayMode::Solid))
    return Qnil(env);

  if (!SetLayeredWindowAttributes(g_overlay, 0, g_alpha, LWA_ALPHA))
    return Qnil(env);

  ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
  UpdateWindow(g_overlay);

  return SyncOverlay() ? Qt(env) : Qnil(env);
}

/*
 * PNG画像を表示する
 */
static emacs_value FshowImageFile(
  emacs_env *env,
  ptrdiff_t nargs,
  emacs_value *args,
  void *data,
  bool video) noexcept
{
  (void)data;

  g_gpu.shutdown();
  g_playback.stop(); // PNG or first-frame preview replaces playback.
  video_performance::Meter::stop();

  const int64_t anchor_value = getInteger(env, args[0]);
  g_anchor = (HWND)(uintptr_t)anchor_value;

  if (!IsWindow(g_anchor))
    return Qnil(env);

  // Overlayのownerはemacs FrameのトップレベルHWNDにする
  // これにより、emacsが非アクティブになってもOverlayとframeの
  // Z-order関係はWindows側で維持させる
  // そうしないと、他のウィンドウへフォーカスした際に
  // 画像が見えなくなってしまう
  g_owner = GetAncestor(g_anchor, GA_ROOT);

  if (!IsWindow(g_owner))
  {
    g_owner = g_anchor;
  }

  std::wstring path;
  if (!EmacsStringToWide(env, args[1], path))
    return Qnil(env);

  if (path.empty())
    return Qnil(env);

  // Keep the original two-argument prototype call working. Additional
  // arguments are optional and are supplied by frame-overlay.el.
  double scale = 1.0;
  OverlayPosition position = OverlayPosition::BottomRight;
  int margin_x = 24;
  int margin_y = 24;
  BYTE alpha = 255;
  OverlaySizeMode size_mode = OverlaySizeMode::Fixed;
  double frame_ratio = 0.35;

  if (nargs >= 3)
    scale = getFloat(env, args[2]);

  if (nargs >= 4)
    position = decodePosition(getInteger(env, args[3]));

  if (nargs >= 5)
    margin_x = static_cast<int>(getInteger(env, args[4]));

  if (nargs >= 6)
    margin_y = static_cast<int>(getInteger(env, args[5]));

  if (nargs >= 7)
    alpha = clampAlpha(getInteger(env, args[6]));

  if (nargs >= 8)
    size_mode = decodeSizeMode(getInteger(env, args[7]));

  if (nargs >= 9)
    frame_ratio = getFloat(env, args[8]);

  if (size_mode == OverlaySizeMode::Fixed &&
      (scale <= 0.0 || !std::isfinite(scale)))
  {
    return Qnil(env);
  }

  if (size_mode == OverlaySizeMode::Fit &&
      (frame_ratio <= 0.0 || frame_ratio > 1.0 || !std::isfinite(frame_ratio)))
  {
    return Qnil(env);
  }

  PngSource decoded_source;
  if (video)
  {
    // The player owns Media Foundation and the Source Reader.
    // In this first-frame preview it lives only for this function call.
    VideoPlayer player;
    if (!player.open(path))
    {
      return Qnil(env);
    }

    VideoFrame frame;
   if (player.readNextFrame(frame) != VideoReadResult::Frame)
   {
     return Qnil(env);
   }
   
    // The bitmap-based overlay owns a COPY/MOVE of the decoded pixels.
    // Therefore VideoPlayer can close before UpdateLayeredWindow runs.    
    decoded_source.pixels = std::move(frame.pixels);
    decoded_source.width = frame.width;
    decoded_source.height = frame.height;
    decoded_source.stride = frame.stride;
  }
  else if (!decodePngSource(path.c_str(), decoded_source))
  {
    return Qnil(env);
  }

  SIZE target_size {};
  SIZE client_size {};

  if (size_mode == OverlaySizeMode::Fixed)
  {
    if (!calculateFixedBitmapSize(decoded_source, scale, target_size))
      return Qnil(env);
  }
  else
  {
    if (!getAnchorClientSize(client_size))
      return Qnil(env);

    if (!calculateFitBitmapSize(
          decoded_source,
          client_size,
          frame_ratio,
          target_size))
    {
      return Qnil(env);
    }
  }

  HBITMAP bitmap = NULL;
  if (!createBitmapFromSource(decoded_source, target_size, bitmap))
    return Qnil(env);

  g_position = position;
  g_margin_x = margin_x;
  g_margin_y = margin_y;
  g_alpha = alpha;
  g_size_mode = size_mode;
  g_scale = scale;
  g_frame_ratio = frame_ratio;
  g_png_source = std::move(decoded_source);

  replaceBitmap(bitmap, target_size);

  if (size_mode == OverlaySizeMode::Fit)
  {
    g_last_client_size = client_size;
  }
  else
  {
    g_last_client_size.cx = 0;
    g_last_client_size.cy = 0;
  }

  // PNG同士の切り替えでは既存のOverlay HWNDを再利用する
  // Solid -> Png のようにモードが変わる場合は再生成する
  if (!ensureOverlayWindow(OverlayMode::Png))
  {
    return Qnil(env);
  }
    
  if (!UpdateOverlayBitmap())
  {
    return Qnil(env);
  }

  // 初回表示やhide後だけ表示する
  // すでに表示されている場合はz-orderに余計な変更を加えない
  if (!IsWindowVisible(g_overlay))
  {
    ShowWindow(g_overlay, SW_SHOWNA);
  }

  return Qt(env);
}

// First-frame preview shares the PNG layered-window path.  Full video
// playback will use a dedicated renderer in a later step.
static emacs_value FshowFile(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  return FshowImageFile(env, nargs, args, data, false);
}

static emacs_value FshowVideoFirstFrame(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  return FshowImageFile(env, nargs, args, data, true);
}

// Start continuous decode. Only the Emacs thread creates/owns the HWND.
// The worker inside PlaybackController never touches Win32 drawing or Emacs.
static emacs_value FvideoPlay(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)data;

  const HWND anchor = (HWND)(uintptr_t)getInteger(env, args[0]);
  if (!IsWindow(anchor))
    return Qnil(env);

  std::wstring path;
  if (!EmacsStringToWide(env, args[1], path) || path.empty())
    return Qnil(env);

  // The first 9 arguments have the same meaning as show-file.
  double scale = nargs >= 3 ? getFloat(env, args[2]) : 1.0;
  const OverlayPosition position = nargs >= 4
    ? decodePosition(getInteger(env, args[3])) : OverlayPosition::BottomRight;
  const int margin_x = nargs >= 5 ? static_cast<int>(getInteger(env, args[4])) : 24;
  const int margin_y = nargs >= 6 ? static_cast<int>(getInteger(env, args[5])) : 24;
  const BYTE alpha = nargs >= 7 ? clampAlpha(getInteger(env, args[6])) : 255;
  const OverlaySizeMode size_mode = nargs >= 8
    ? decodeSizeMode(getInteger(env, args[7])) : OverlaySizeMode::Fixed;
  const double ratio = nargs >= 9 ? getFloat(env, args[8]) : 0.35;
  const bool loop = nargs >= 10 && getInteger(env, args[9]) != 0;
  const bool use_gpu = nargs >= 11 && getInteger(env, args[10]) != 0;
  const int gpu_adapter = nargs >= 12
    ? static_cast<int>(getInteger(env, args[11])) : 0;
  const bool audio_enabled = nargs >= 13 && getInteger(env, args[12]) != 0;
  const int64_t audio_volume = nargs >= 14
    ? getInteger(env, args[13]) : 100;
  const bool audio_muted = nargs >= 15 && getInteger(env, args[14]) != 0;
  if (audio_volume < 0 || audio_volume > 100)
    return Qnil(env);

  if (size_mode == OverlaySizeMode::Fixed &&
      (scale <= 0.0 || !std::isfinite(scale)))
    return Qnil(env);
  if (size_mode == OverlaySizeMode::Fit &&
      (ratio <= 0.0 || ratio > 1.0 || !std::isfinite(ratio)))
    return Qnil(env);

  g_playback.stop();
  video_performance::Meter::stop();
  g_gpu.shutdown();
  g_anchor = anchor;
  g_owner = GetAncestor(g_anchor, GA_ROOT);
  if (!IsWindow(g_owner))
    g_owner = g_anchor;

  if (use_gpu)
  {
    GpuOverlaySettings settings;
    settings.anchor = g_anchor;
    settings.owner = g_owner;
    settings.file = std::move(path);
    settings.adapter_index = gpu_adapter;
    settings.position = static_cast<int>(position);
    settings.margin_x = margin_x;
    settings.margin_y = margin_y;
    settings.alpha = alpha;
    settings.size_mode = static_cast<int>(size_mode);
    settings.scale = scale;
    settings.frame_ratio = ratio;
    settings.loop = loop;
    settings.audio_enabled = audio_enabled;
    settings.audio_volume = static_cast<int>(audio_volume);
    settings.audio_muted = audio_muted;
    if (g_overlay && IsWindow(g_overlay))
      ShowWindow(g_overlay, SW_HIDE);
    deleteBitmap();
    clearPngSource();
    return g_gpu.start(settings) ? Qt(env) : Qnil(env);
  }

  if (!ensureOverlayWindow(OverlayMode::Png))
    return Qnil(env);

  g_position = position;
  g_margin_x = margin_x;
  g_margin_y = margin_y;
  g_alpha = alpha;
  g_size_mode = size_mode;
  g_scale = scale;
  g_frame_ratio = ratio;

  // Wait for the first decoded frame before showing the overlay.
  ShowWindow(g_overlay, SW_HIDE);
  deleteBitmap();
  clearPngSource();

  video_performance::Meter::start();
  if (!g_playback.play(path, loop))
  {
    video_performance::Meter::stop();
    return Qnil(env);
  }
  return Qt(env);
}

static emacs_value FvideoStop(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;
  if (g_gpu.active())
    g_gpu.stop(); // Keep the last DComp frame alive on the GPU worker.
  else
    g_playback.stop(); // Keep the last CPU bitmap visible.
  video_performance::Meter::stop();
  return Qt(env);
}

// This function MUST be called by the Emacs/main HWND-owning thread.
// Moving a frame out of the worker's mailbox does not copy its pixels.
static emacs_value FvideoPump(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;

  if (g_gpu.active())
    return Qnil(env);
  video_performance::ScopedMeasure tick_measure(video_performance::Stage::PumpTick);
  VideoFrame frame;
  if (!g_playback.takeLatestFrame(frame))
    return Qnil(env);
  video_performance::ScopedThreadCpu cpu_measure(
    video_performance::CpuRole::FramePresentation);
  video_performance::ScopedMeasure pump_measure(video_performance::Stage::VideoPump);
  if (!IsWindow(g_overlay) || !IsWindow(g_anchor))
    return env->intern(env, "render-error");

  PngSource source;
  source.pixels = std::move(frame.pixels);
  source.width = frame.width;
  source.height = frame.height;
  source.stride = frame.stride;

  SIZE target_size {};
  SIZE client_size {};
  if (g_size_mode == OverlaySizeMode::Fixed)
  {
    if (!calculateFixedBitmapSize(source, g_scale, target_size))
      return env->intern(env, "render-error");
  }
  else
  {
    if (!getAnchorClientSize(client_size) ||
        !calculateFitBitmapSize(source, client_size, g_frame_ratio, target_size))
      return env->intern(env, "render-error");
  }

  HBITMAP bitmap = NULL;
  if (!createBitmapFromSource(source, target_size, bitmap))
    return env->intern(env, "render-error");

  g_png_source = std::move(source); // Keep source pixels for fit-resize.
  replaceBitmap(bitmap, target_size);
  g_last_client_size = client_size;

  if (!UpdateOverlayBitmap())
    return env->intern(env, "render-error");
  if (!IsWindowVisible(g_overlay))
    ShowWindow(g_overlay, SW_SHOWNA);
  video_performance::Meter::presentedFrame(
    static_cast<UINT>(target_size.cx), static_cast<UINT>(target_size.cy));
  return Qt(env);
}

static emacs_value FvideoStatus(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;
  if (g_gpu.active())
  {
    switch (g_gpu.state())
    {
    case GpuOverlayState::Starting: return env->intern(env, "starting");
    case GpuOverlayState::Playing: return env->intern(env, "playing");
    case GpuOverlayState::Finished: return env->intern(env, "finished");
    case GpuOverlayState::Error: return env->intern(env, "error");
    case GpuOverlayState::Stopped:
    default: return env->intern(env, "stopped");
    }
  }
  switch (g_playback.state())
  {
  case PlaybackState::Starting:  return env->intern(env, "starting");
  case PlaybackState::Playing:   return env->intern(env, "playing");
  case PlaybackState::Finished:  return env->intern(env, "finished");
  case PlaybackState::Error:     return env->intern(env, "error");
  case PlaybackState::Stopped:
  default:                       return env->intern(env, "stopped");
  }
}

static emacs_value FvideoLastError(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;
  const std::string message = g_gpu.active()
    ? g_gpu.lastError() : g_playback.lastError();
  return env->make_string(env, message.c_str(),
                          static_cast<ptrdiff_t>(message.size()));
}

// ((STAGE COUNT AVERAGE-MS MAXIMUM-MS TOTAL-MS) ...).
// Snapshot is read-only: results remain available after video-stop.
static emacs_value FvideoPerformance(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;

  struct RowDefinition
  {
    const char* name;
    video_performance::Stage stage;
  };
  constexpr std::array rows = {
    RowDefinition{"pump-tick", video_performance::Stage::PumpTick},
    RowDefinition{"video-pump", video_performance::Stage::VideoPump},
    RowDefinition{"mf-read-sample", video_performance::Stage::ReadSample},
    RowDefinition{"sample-convert", video_performance::Stage::ConvertSample},
    RowDefinition{"rgb32-copy", video_performance::Stage::Rgb32Copy},
    RowDefinition{"bitmap-build", video_performance::Stage::BitmapBuild},
    RowDefinition{"wic-copy-pixels", video_performance::Stage::WicCopyPixels},
    RowDefinition{"update-layered-window", video_performance::Stage::UpdateLayeredWindow}
  };

  std::array<emacs_value, rows.size()> result{};
  const emacs_value list_function = env->intern(env, "list");
  for (std::size_t i = 0; i < rows.size(); ++i)
  {
    const auto sample = video_performance::Meter::snapshot(rows[i].stage);
    emacs_value columns[] = {
      env->intern(env, rows[i].name),
      env->make_integer(env, static_cast<int64_t>(sample.count)),
      env->make_float(env, sample.average_ms),
      env->make_float(env, sample.maximum_ms),
      env->make_float(env, sample.total_ms)
    };
    result[i] = env->funcall(env, list_function, 5, columns);
  }
  return env->funcall(env, list_function,
                      static_cast<ptrdiff_t>(result.size()), result.data());
}

// ((KEY . VALUE) ...).  Query after video-stop for a stable snapshot.
static emacs_value FvideoDiagnostics(
  emacs_env* env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;

  const auto stats = video_performance::Meter::diagnostics();
  const emacs_value cons_function = env->intern(env, "cons");
  const emacs_value list_function = env->intern(env, "list");

  const auto integer_pair = [&](const char* name, std::uint64_t value) {
    emacs_value values[] = {
      env->intern(env, name), env->make_integer(env, static_cast<int64_t>(value))
    };
    return env->funcall(env, cons_function, 2, values);
  };
  const auto float_pair = [&](const char* name, double value) {
    emacs_value values[] = {env->intern(env, name), env->make_float(env, value)};
    return env->funcall(env, cons_function, 2, values);
  };
  const auto size_pair = [&](const char* name, UINT width, UINT height) {
    emacs_value dims[] = {
      env->make_integer(env, width), env->make_integer(env, height)
    };
    const emacs_value size = env->funcall(env, list_function, 2, dims);
    emacs_value values[] = {env->intern(env, name), size};
    return env->funcall(env, cons_function, 2, values);
  };

  emacs_value rows[] = {
    size_pair("decoded-size", stats.decoded_width, stats.decoded_height),
    size_pair("presented-size", stats.presented_width, stats.presented_height),
    integer_pair("decoded-frames", stats.decoded_frames),
    integer_pair("queued-frames", stats.queued_frames),
    integer_pair("overwritten-frames", stats.overwritten_frames),
    integer_pair("consumed-frames", stats.consumed_frames),
    integer_pair("discarded-at-stop", stats.discarded_at_stop),
    integer_pair("presented-frames", stats.presented_frames),
    integer_pair("worker-cpu-samples", stats.worker_cpu.samples),
    float_pair("worker-cpu-user-ms", stats.worker_cpu.user_ms),
    float_pair("worker-cpu-kernel-ms", stats.worker_cpu.kernel_ms),
    float_pair("worker-cpu-total-ms", stats.worker_cpu.total_ms),
    integer_pair("presentation-cpu-samples", stats.presentation_cpu.samples),
    float_pair("presentation-cpu-user-ms", stats.presentation_cpu.user_ms),
    float_pair("presentation-cpu-kernel-ms", stats.presentation_cpu.kernel_ms),
    float_pair("presentation-cpu-total-ms", stats.presentation_cpu.total_ms),
    integer_pair("process-cpu-available", stats.process_cpu_available ? 1 : 0),
    float_pair("process-cpu-user-ms", stats.process_user_ms),
    float_pair("process-cpu-kernel-ms", stats.process_kernel_ms),
    float_pair("process-cpu-total-ms", stats.process_total_ms),
    float_pair("elapsed-ms", stats.elapsed_ms)
  };
  return env->funcall(env, list_function,
                      static_cast<ptrdiff_t>(std::size(rows)), rows);
}

static emacs_value Fsync(
  emacs_env *env,
  ptrdiff_t nargs,
  emacs_value *args,
  void *data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;

  if (g_gpu.active())
    return g_gpu.sync() ? Qt(env) : Qnil(env);
  return SyncOverlay() ? Qt(env) : Qnil(env);
}

static emacs_value FgpuSetOpacity(
  emacs_env *env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)data;
  // Validate before narrowing: direct dynamic-module calls should not
  // wrap an out-of-range 64-bit value into a seemingly valid opacity.
  const int64_t alpha_value = getInteger(env, args[0]);
  if (alpha_value < 0 || alpha_value > 255)
    return Qnil(env);
  return g_gpu.setOpacity(static_cast<int>(alpha_value)) ? Qt(env) : Qnil(env);
}

static emacs_value FgpuSetAudioVolume(
    emacs_env *env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)data;
  const int64_t volume = getInteger(env, args[0]);
  if (volume < 0 || volume > 100) return Qnil(env);
  return g_gpu.setAudioVolume(static_cast<int>(volume)) ? Qt(env) : Qnil(env);
}

static emacs_value FgpuSetAudioMuted(
    emacs_env *env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)data;
  return g_gpu.setAudioMuted(env->is_not_nil(env, args[0]))
      ? Qt(env) : Qnil(env);
}

static emacs_value FgpuAudioStatus(
    emacs_env *env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;
  static const char* states[] = {"off", "starting", "ready", "playing",
                                 "finished", "no-stream", "error"};
  const int state = g_gpu.audioState();
  return env->intern(env, states[(state >= 0 && state < 7) ? state : 6]);
}

static emacs_value FgpuAudioLastError(
    emacs_env *env, ptrdiff_t nargs, emacs_value* args, void* data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;
  const std::string error = g_gpu.audioLastError();
  return env->make_string(env, error.c_str(), error.size());
}

static emacs_value Fhide(
  emacs_env *env,
  ptrdiff_t nargs,
  emacs_value *args,
  void *data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;

  const bool had_gpu = g_gpu.active();
  g_gpu.shutdown();
  g_playback.stop();
  video_performance::Meter::stop();

  if (g_overlay && IsWindow(g_overlay))
  {
    ShowWindow(g_overlay, SW_HIDE);
    return Qt(env);
  }

  return had_gpu ? Qt(env) : Qnil(env);
}

static emacs_value Fdestroy(
  emacs_env *env,
  ptrdiff_t nargs,
  emacs_value *args,
  void *data) noexcept
{
  (void)nargs;
  (void)args;
  (void)data;

  g_gpu.shutdown();
  g_playback.stop();
  video_performance::Meter::stop();

  if (g_overlay && IsWindow(g_overlay))
  {
    DestroyWindow(g_overlay);
  }
  
  g_overlay = NULL;
  g_anchor = NULL;
  g_owner = NULL;
  g_overlay_mode = OverlayMode::None;

  deleteBitmap();
  clearPngSource();

  return Qt(env);
}

static void BindFunction(
  emacs_env *env,
  const char *name,
  emacs_value function)
{
  emacs_value symbol = env->intern(env, name);
  emacs_value args[] = { symbol, function };

  env->funcall(env, env->intern(env, "fset"), 2, args);
}

static emacs_value MakeFunction(
  emacs_env *env,
  ptrdiff_t min_arity,
  ptrdiff_t max_arity,
  emacs_value (*fn)(emacs_env *, ptrdiff_t, emacs_value *, void *) noexcept,
  const char *doc)
{
  return env->make_function(env, min_arity, max_arity, fn, doc, NULL);
}

extern "C" int emacs_module_init(struct emacs_runtime *runtime) noexcept
{
  emacs_env *env = runtime->get_environment(runtime);

  BindFunction(
    env,
    "frame-overlay-module-show",
    MakeFunction(env, 5, 5, Fshow,
                 "Show the solid prototype overlay."));

  BindFunction(
    env,
    "frame-overlay-module-show-file",
    MakeFunction(env, 2, 9, FshowFile,
                 "Show PNG FILE on HWND. Optional SCALE, POSITION, MARGIN-X, MARGIN-Y, ALPHA, SIZE-MODE and FRAME-RATIO configure the image."));

  BindFunction(
    env,
    "frame-overlay-module-video-first-frame",
    MakeFunction(env, 2, 9, FshowVideoFirstFrame,
                 "Decode and show the first video frame using Media Foundation."));

  BindFunction(env, "frame-overlay-module-video-play",
               MakeFunction(env, 2, 15, FvideoPlay,
                            "Start video decoding on a worker thread."));
  BindFunction(env, "frame-overlay-module-gpu-set-opacity",
               MakeFunction(env, 1, 1, FgpuSetOpacity,
                            "Change GPU video opacity (alpha 0..255)."));
  BindFunction(env, "frame-overlay-module-gpu-set-volume",
               MakeFunction(env, 1, 1, FgpuSetAudioVolume,
                            "Set GPU audio volume (0..100)."));
  BindFunction(env, "frame-overlay-module-gpu-set-muted",
               MakeFunction(env, 1, 1, FgpuSetAudioMuted,
                            "Mute/unmute GPU audio."));
  BindFunction(env, "frame-overlay-module-gpu-audio-status",
               MakeFunction(env, 0, 0, FgpuAudioStatus,
                            "Return GPU audio state."));
  BindFunction(env, "frame-overlay-module-gpu-audio-last-error",
               MakeFunction(env, 0, 0, FgpuAudioLastError,
                            "Return last WASAPI audio error."));
  BindFunction(env, "frame-overlay-module-video-stop",
               MakeFunction(env, 0, 0, FvideoStop,
                            "Stop playback; keep last video image."));
  BindFunction(env, "frame-overlay-module-video-pump",
               MakeFunction(env, 0, 0, FvideoPump,
                            "Present the latest video frame on the Emacs thread."));
  BindFunction(env, "frame-overlay-module-video-status",
               MakeFunction(env, 0, 0, FvideoStatus,
                            "Return playback state as a symbol."));
  BindFunction(env, "frame-overlay-module-video-last-error",
               MakeFunction(env, 0, 0, FvideoLastError,
                            "Return the last decode error as a string."));
  BindFunction(env, "frame-overlay-module-video-performance",
               MakeFunction(env, 0, 0, FvideoPerformance,
                            "Return decoded-video timing rows (stage count avg max total ms)."));

  BindFunction(env, "frame-overlay-module-video-diagnostics",
               MakeFunction(env, 0, 0, FvideoDiagnostics,
                            "Return video sizes, frame losses and thread CPU time."));

  BindFunction(
    env,
    "frame-overlay-module-sync",
    MakeFunction(env, 0, 0, Fsync,
                 "Synchronize the overlay with the Emacs frame."));

  BindFunction(
    env,
    "frame-overlay-module-hide",
    MakeFunction(env, 0, 0, Fhide,
                 "Hide the overlay."));

  BindFunction(
    env,
    "frame-overlay-module-destroy",
    MakeFunction(env, 0, 0, Fdestroy,
                 "Destroy the overlay window and loaded bitmap."));

  emacs_value provide_args[] = {
    env->intern(env, "frame-overlay-module")
  };

  env->funcall(env, env->intern(env, "provide"), 1, provide_args);

  return 0;
}
