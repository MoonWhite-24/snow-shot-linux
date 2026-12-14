# Snow Shot Linux 移植（非官方）

本仓库是基于上游 [mg-chao/snow-shot](https://github.com/mg-chao/snow-shot) 的
Linux 移植版本，由 MoonWhite-24 维护，**不是上游官方发布，也不代表原作者**。

- 上游基线：`221aa2e`（2026-12-11）
- 移植改造记录：见 [`PATCHES.md`](PATCHES.md)
- 构建/安装脚本：`build-linux.sh`、`install-linux.sh`、`package-deb.sh`

## 功能

完整保留上游的截图、标注、贴图、OCR、翻译、录制、裁剪、滚动截图、MCP 等功能，
并增加 Linux 桌面自适应后端：

- KDE Plasma：KWin ScreenShot2、KWin 手势插件、KGlobalAccel、portal。
- 其他 X11 桌面：X11 原生截图、滚动截图、全局快捷键、全局鼠标手势、RECORD
  录制输入特效；`libXtst`/`libXext` 仅在启用对应后端时加载。
- GNOME 等非 KDE Wayland：快捷键/截图/录制走 portal；全局鼠标手势、录制输入
  特效、滚动截图受平台协议限制不可用。

详细功能与限制见 `PATCHES.md`。

## 构建

需要系统 Qt 6、CMake、Ninja、FFmpeg 开发库、OpenCV、libx11/libxext/libxtst
开发头文件等。可先用 `build-linux.sh` 构建 Debug/测试树：

```bash
./linux-port/build-linux.sh
```

Release 构建示例（具体依赖配置以本机 CMake 缓存为准）：

```bash
cmake -S . -B build/linux-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DSNOW_SHOT_BUILD_TESTS=OFF \
  -DSNOW_SHOT_LINUX_QT_SHIM=ON \
  -DSNOW_SHOT_LINUX_SYSTEM_ZLIB=ON \
  -DSNOW_SHOT_LINUX_DISABLE_UPDATER=ON \
  -DSNOW_FFMPEG_ROOT=/usr
cmake --build build/linux-release --target snow_shot -j"$(nproc)"
```

生成 Debian 包：

```bash
./linux-port/package-deb.sh --build-dir "$PWD/build/linux-release"
```

## 许可证与再分发

本项目沿用上游的多许可证结构，完整许可证和版权声明随仓库保留：

- `LICENSE.md`：仓库级许可证范围
- `snow_shot/COPYRIGHT`、`snow_shot/LICENSE`：GPL-3.0-or-later
- 各组件目录的 `COPYRIGHT`、`THIRD_PARTY_NOTICES.md`
- `licenses/` 下的第三方许可证原文

本移植的修改部分同样按 **GPL-3.0-or-later** 发布。分发二进制时请同时提供本
仓库源码或对应的完整源码包；不得移除上游版权、许可证和第三方声明。

OCR 模型来自上游 `mgchao/SnowShotOCR` / ModelScope，遵循其上游模型许可；
PaddleOCR 相关代码为 Apache-2.0，详见 `linux-port/assets/ocr/README.md` 和
`snow_shot/THIRD_PARTY_NOTICES.md`。
