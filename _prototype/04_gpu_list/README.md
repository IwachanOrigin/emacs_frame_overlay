# Frame Overlay GPU Decode Probe（Phase 1）

## 目的

Frame Overlay v0.3.0 の CPU 版は変更せず、Media Foundation + D3D11/DXVA で MP4 を読み込んで、
**GPU 上の NV12 テクスチャを取得できるか**を検証する、独立した Windows/C++20 コマンドライン実験。

この段階では画面表示、クリック透過、Emacs連携、音声再生は実装しない。
GPUテクスチャをCPUへ読み戻さない。`IMFDXGIBuffer::GetResource()` の成功と
`DXGI_FORMAT`、解像度、サンプル数を記録する。

## Media Foundation設定（重要）

1. DXGIアダプターを選択して `D3D11CreateDevice()`。`D3D11_CREATE_DEVICE_VIDEO_SUPPORT` を指定。
2. `MFCreateDXGIDeviceManager()` / `ResetDevice()` でそのGPUを関連付ける。
3. Source Reader生成時に `MF_SOURCE_READER_D3D_MANAGER` と
   `MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS=TRUE` を渡す。
4. `MF_SOURCE_READER_DISABLE_DXVA=FALSE`、`MF_READWRITE_D3D_OPTIONAL=FALSE` を指定。
5. **`MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING` は TRUE にしない。**
6. 出力を `MFVideoFormat_NV12` に設定し、`ReadSample()` でサンプル取得。
7. バッファの `IMFDXGIBuffer` を取得してD3D11 Texture2Dを検査する。

`MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS` だけでは DXVA デコードは有効にならず、
`MF_SOURCE_READER_D3D_MANAGER` の設定が重要。

## ビルド

Windows 11、MSYS2 UCRT64、CMake + Ninja または MinGW Makefiles:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

Visual Studio 2022 x64 Developer Command Prompt の場合:

```bat
cmake -S . -B build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build build-msvc --config Release
```

**重要**: この配布版はLinux環境で作成しており、Windows/MSYS2での実コンパイルとGPU動作は未検証。

## 実行

```powershell
# GPU一覧だけ表示（引数なし）
.\build\frame-overlay-gpu-probe.exe

# 再生したいMP4を指定して最大600サンプル読む
.\build\frame-overlay-gpu-probe.exe "C:\Users\<User Name>\Videos\mf_test.mp4"

# 2番目のGPU (インデックス1) で検証
.\build\frame-overlay-gpu-probe.exe "C:\Users\<User Name>\Videos\mf_test.mp4" --adapter 1 --frames 1200
```

`--adapter N` の N は起動時のDXGIアダプター一覧から選択する。
Visual Studio マルチ構成ビルドでは `build-msvc\Release\frame-overlay-gpu-probe.exe` を使用。

**成功の目安**：
- `MF output subtype` はNV12に相当するGUID。
- `First GPU texture` に幅・高さ・`DXGI_FORMAT`・サブリソース番号が出る。
- `DXGI texture samples` が正の値（理想的にはほぼ全数）。
- `CPU-backed samples` がほぼ0。

**注意**：DXGIテクスチャ取得は「GPU上の出力バッファを受け取れた」証拠だが、
**GPUによるハードウェアデコードが必ず動作した証拠ではない。**
タスクマネージャーの該当GPUの「Video Decode」エンジンまたはETW/WPAのGPU解析と組み合わせる。
この試験は再生時刻に合わせて待機しないので、ここでのプロセスCPU使用率を
現行Frame Overlayの10〜13% / 6%と直接比較してはいけない。

10-bit H.264 High 10 などハードウェア未対応の形式では失敗することがある。
まず以前動作確認した8-bit H.264 MP4を使用すること。

## 今後の実装

- **Phase 2**: 取得したNV12テクスチャをD3D11 Shader Resource Viewまたは
  D3D11 Video Processorで色変換・縮小し、CPU ReadbackなしでGPU描画。
  NV12のUV配列をCPUでY/U/Vへ分解しない。入力のピッチとクロップ領域にも対応。
- **Phase 3**: `CreateSwapChainForComposition`（BGRA + premultiplied alpha）と
  DirectCompositionによる透明な独立HWNDで表示。現在の透過・クリック透過、
  PNG表示、Frame追従（Emacs標準フック）が維持されることを実機確認。
- **Phase 4**: `VideoPlayer` のCPU版をフォールバックとして残し、
  GPU版を別クラスとしてEmacsモジュールへ統合。`PlaybackController`との
  スレッド・GPUリソース寿命を設計し、フレーム上書き率とCPU/GPU負荷を比較。
- **別研究**: D3D12 Video Decode (`ID3D12VideoDevice`)、AMD VCN、
  USBデバイスキャプチャへのNV12取り回しの逆輸入。

現行の `src/main/module/video_player.cpp` は
`MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING=TRUE` + RGB32のCPU系パス。
このプロトタイプは直接そのファイルを上書きせず、GPUルートの成立条件を検証する。

## 参考資料

- https://learn.microsoft.com/en-us/windows/win32/medfound/mf-source-reader-d3d-manager
- https://learn.microsoft.com/en-us/windows/win32/medfound/supporting-direct3d-11-video-decoding-in-media-foundation
- https://learn.microsoft.com/en-us/windows/win32/api/mfobjects/nn-mfobjects-imfdxgibuffer
- https://learn.microsoft.com/en-us/windows/win32/medfound/direct3d-12-video-overview
