# Horizon (Minecraft Education 26.32 Client)

Flarial / Latite のアーキテクチャを参考にした、UWP 版 Minecraft Education 26.32 向けクライアント DLL（仮名: Horizon）です。

## 現在の実装状況（Step 1〜2）

- **Step 1（基盤）**:
  - CMake + MSVC (`/MT` 静的ランタイム / UWP AppContainer 対応)
  - MinHook によるフック管理（`src/core/hook_manager.cpp`）
  - UWP 書き込み可能パス（`%TEMP%\Horizon\horizon.log`）および `OutputDebugStringA` へのロガー（`src/core/logger.cpp`）
- **Step 2（DirectX フック & ImGui HUD）**:
  - **DX12 / DX11 自動判定**対応（`IDXGISwapChain::Present`, `IDXGISwapChain1::Present1`, `IDXGISwapChain::ResizeBuffers`, `ID3D12CommandQueue::ExecuteCommandLists` をフック）
  - UWP の `OutputWindow == NULL` 環境に対応したバックバッファ解像度取得
  - ウィンドウリサイズ時のレンダーターゲット再構築・DX12 フェンス同期
  - 画面左上に `HORIZON | v0.1 | FPS | DX12/DX11 | 解像度` のテスト HUD を表示（`F8` で表示 ON/OFF）

## ビルド方法

Visual Studio Build Tools（x64）環境で以下を実行します：

```powershell
cmd /c '"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && cmake -S c:\Project\edudll\Horizon -B c:\Project\edudll\Horizon\build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build c:\Project\edudll\Horizon\build --config Release'
```

出力先: `c:\Project\edudll\Horizon\build\bin\Horizon.dll`

## テスト方法（EducationDLL 経由）

1. `c:\Project\edudll\Horizon\build\bin\Horizon.dll` を `c:\Project\edudll\EducationDLL\mods\` にコピーします。
2. `c:\Project\edudll\EducationDLL\EducationDLL.exe` を起動します。
3. Minecraft Education 起動後、画面左上に Horizon の HUD が表示されることを確認します（`F8` で表示切替）。
4. ログは UWP パッケージの `AC\Temp\Horizon\horizon.log`（または DebugView）に出力されます。
