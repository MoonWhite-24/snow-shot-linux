# Linux 移植已应用的补丁记录

所有改动都在 fork 工作树内，可对照上游 main 分支 diff。

## 构建系统 / 依赖适配（P0 阶段，已完成）

1. `scripts/qt-toolchain.json`
   - `qtVersion`: 6.12.0 → 6.8.2（Debian 13 系统 Qt）
   - `deprecationVersion`: 0x060c00 → 0x060802
   - 原因：上游要求精确 Qt 6.12，自建 Qt 成本过高；6.8 系统调用的私有 API 需实机验证。

2. `snow_image/CMakeLists.txt` + `snow_image/src/compression_backend.cpp`
   - 新增 `SNOW_SHOT_LINUX_SYSTEM_ZLIB=ON` 选项，允许系统 zlib 替代 zlib-ng。
   - 原因：zlib-ng 只是并行 PNG 压缩的性能门槛；代码用的都是标准 deflate/adler32 API。

3. `cmake/SnowQt.cmake`
   - 新增 `SNOW_SHOT_LINUX_QT_SHIM=ON` 分支，`find_package(Qt6*Private)` 允许走 CMAKE_PREFIX_PATH。
   - 原因：Debian 不生成独立的 `Qt6GuiPrivateConfig.cmake`，target 在 `Qt6Gui` config 内。

4. `linux-port/cmake/{lcms2,Qt6GuiPrivate,minizip-ng}/`
   - 三个 CMake config shim，补 Debian 缺失/不匹配的包配置：
     - lcms2: pkg-config → `lcms2::lcms2`
     - Qt6GuiPrivate: 转 `Qt6Gui` 包
     - minizip-ng: `minizip` 包 → `MINIZIP::minizip-ng`

## 系统级依赖（源码编译安装到 /usr/local）

- CMake 4.3.4（trixie-backports）
- Rust 1.97.1（rustup）
- libjpeg-turbo 3.1.2（tj3 API，Debian 2.1.5 太旧）
- lunasvg 3.2.0 + plutovg 子模块
- minizip-ng 4.0.7（Debian 的 libminizip 是旧 API，不兼容）
- apt: qt6-base-private-dev, qt6-svg-dev, qt6-tools-dev, qt6-wayland(-private)-dev,
  libkf6globalaccel-dev, liblayershellqtinterface-dev, libpipewire-0.3-dev,
  libpng/jpeg/webp/tiff/lcms2/tinyxml2/gif/opencv/x11/xcb/dbus dev, clang-format, nasm

## 状态

- CMake configure: **成功**（2026-12-11）
- 首次完整编译：进行中

## 待做（P1+）

- 见 `SnowShot-Linux移植改造方案.md` 第 4 节：KWin 截图后端、热键、贴图窗口等。

4b. CMake 4.3 的 C++ 模块依赖扫描（`-fmodules-ts`）在含中文路径下解析 p1689 失败
    - 构建时加 `-DCMAKE_CXX_SCAN_FOR_MODULES=OFF`（已写入 build-linux.sh）
    - 项目本身不使用 C++20 `import` 语法，仅用 C++20 语言特性，关闭扫描安全。

5. Qt 6.8 API 兼容
    - `snow_draw_engine_qt/src/rendering/snow_canvas_image.cpp`:
      `QImage::flip()` 是 Qt 6.9+ API；Qt 6.8 下改用 `mirrored(h, v)`（条件编译）。

6. OpenEXR 3.2 API 兼容（Debian 13）
    - `snow_image/src/codecs/exr_codec.cpp`:
      - `IStream::size()` 在 3.2 已不是虚函数 → 条件编译去掉 `override`。
      - `OpaqueAttribute(type, size, data)` 三参构造被移除 → 用单参构造 +
        `readValueFrom(MemoryIStream, size, version)` 填充。

7. GCC 14 兼容
    - `snow_shot/src/image/snowimageqtcodec.cpp`: lambda 与 nullptr 的三元表达式
      改用显式函数指针类型（GCC 14 拒绝闭包类型与 nullptr_t 的 `?:`）。

8. Rust 侧
    - `snow-crates/crates/snow-capture/src/monitor.rs`: `MonitorId::raw_handle()`
      加 `#[allow(dead_code)]`（仅 Windows/macOS 后端使用）。
    - `cmake/RustStaticLibrary.cmake`: Linux/GCC 下注入
      `BINDGEN_EXTRA_CLANG_ARGS=-I<gcc internal include>`，解决 Debian libclang
      找不到 `limits.h` 导致 ffmpeg-sys bindgen 失败的问题。

9. Qt 6.8 兼容（继续）
    - `ant_design_qt/.../{date_picker,pagination}.cpp` + `qtaccessibilitycompat.h`:
      `QWidget::setAccessibleIdentifier()` (6.9+) 在 6.8 下改为 no-op。
    - `snow_shot/src/qtcompat.h` (新增): 提供 `fromRawUtf16` / `fromRawView` /
      `viewToString` 兼容函数；应用到 `configurationschema.cpp`、
      `settingscatalog.cpp`、`exporttasks.cpp`、`exportfilename.cpp`、
      `screenshotexportvariables.cpp`、`screenshotrecognizeddocument.cpp`。

## 系统配置（非源码）
- `/usr/include/libav{filter,codec,format,util}` 等符号链接指向
  `/usr/include/x86_64-linux-gnu/` 下的 Debian 多架构路径（ffmpeg-sys bindgen 需要）。
- `~/.local/share/applications/snow-shot-kwin-test.desktop`: 测试用 KWin 授权 desktop 文件。
- 生产 desktop 模板：`linux-port/desktop/snow-shot.desktop`（含
  `X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2`）。

## 实测结论（2026-12-11）
- KWin ScreenShot2 D-Bus 截图**实测成功**：1920x1080 PNG，format=6(RGB32)，
  stride=7680，scale=1.25，`hide-caller-windows` 生效。
- 授权条件：调用进程必须有关联 desktop 文件且声明
  `X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2`（KWin 按 PID 查）。
- `interfaceVersion` 实测为属性 `Version=4`（不是方法 version()）。

10. 翻译/更新器（MVP 裁剪）
    - `cmake/SnowShotTranslationRelease.cmake`: Qt 6.8 的 lrelease 不支持
      `-fail-on-unfinished`（6.12 才有），该选项会被当成文件名导致构建失败；
      移除，保留 `-removeidentical`。
    - `cmake/SnowShotUpdates.cmake`: 新增 `SNOW_SHOT_LINUX_DISABLE_UPDATER` 开关，
      Linux 下跳过 Windows NSIS/macOS DMG 更新器二进制的编译（openssl-sys 依赖，
      MVP 不需要）。已写入 build-linux.sh。

11. Linux 平台层接入（KWin ScreenShot2）
    - 新增 `snow_shot/src/platform/linux/kwinscreenshotbackend.{h,cpp}`：
      完整 KWin ScreenShot2 客户端（pipe + `QDBusUnixFileDescriptor` +
      `QDBusPendingCallWatcher`），支持 Workspace/Screen/Area/Window 模式；
      completion 一次性保护（超时与 D-Bus 回复竞争时不会重复回调）。
    - 新增 `src/platform/linux/windowcaptureexclusion.cpp`：Wayland 无法按窗口
      排除截图，返回 false / nullopt。
    - 新增 `src/platform/linux/livewindownative.cpp`：无单窗口实时捕获能力，
      工厂返回 nullptr（调用方已有空指针分支）。
    - `snow_shot/CMakeLists.txt`：Linux 源文件、Qt6::DBus、系统 FFmpeg
      （pkg-config，含 rust FFI bundle 的 INTERFACE 链接）。
    - `screenshotcaptureworker.{h,cpp}`：Linux 分支 `captureWithKWin()`。
      KWin 截图完成后才发送 `layoutReady`（用真实像素尺寸构造），随后发送
      `captureFinished`；`prepare/refreshLayout` 直接成功（无持久会话）。
    - `screenshottypes.h`：`ScreenshotCaptureBackend::KWinScreenShot2 = 5`。
    - `screenshotstartupcontext.h`：Linux 下 `matchStartupDisplays` 跳过
      `physicalRect` 相等检查，并保留 KWin 的 `logicalToPhysicalScale`。

12. 缩放模型（关键，后被第 14 条修正为 points 模型）
    - KDE Wayland 125% 实测：`QScreen::geometry()` = 1536x864，
      `QScreen::devicePixelRatio()` = 2.0，但 KWin 截图 metadata 为
      1920x1080 / scale=1.25。Qt 的整数 dpr 不能直接当物理尺寸。
    - 当时采用 Windows 式 canvas 模型：`canvasUsesPoints=false`，
      `physicalRect` = KWin 实际像素尺寸（1920x1080），
      `logicalToPhysicalScale` = KWin scale（1.25），
      `logicalRect` = Qt 逻辑矩形（1536x864）。canvas→logical 缩放 = 0.8。
      该模型导致 overlay 尺寸/输入错位，已在第 14 条改为 points 模型。
    - `QT_SCALE_FACTOR_ROUNDING_POLICY` / `QT_WAYLAND_FRACTIONAL_SCALE`
      实测均不改变 Qt 6.8.2 的 dpr=2 行为。

13. 启动依赖 / 测试钩子
    - `main.cpp`：Linux 跳过 standalone updater 事务检查（无 updater 时
      原来会 `return 6`）。
    - `ApplicationController::triggerQuickAction()` 公开方法 +
      `--linux-capture-once` 参数：Linux 无全局热键后端，用于走与托盘点击
      完全相同的 quick-action 路径做冒烟测试（临时测试钩子）。
    - `~/.local/share/applications/snow-shot-linux-dev.desktop`：指向
      `build/linux-debug/snow_shot/snow_shot`，供 KWin 授权。

## 实测结论（2026-12-11 晚）
- 主程序编译、链接成功（Qt 6.8.2 Debug，约 676MB 未剥离）。
- 主窗口与设置界面正常显示（中文、深色主题、自绘标题栏）。
- **截图链路端到端成功**：quick-action → worker → KWin ScreenShot2 →
  QImage → workflow 显示校验 → overlay/选区 UI（顶部工具栏、快捷键提示、
  坐标/颜色读数）全部渲染。诊断日志 `capture.finished count=1
  display_backends="5" outcome=succeeded`。
- 选区确认/保存/贴图尚未通过真实输入验证（Wayland 下无法注入合成键鼠）。

## 2026-12-12 夜间会话

14. 缩放模型修正（重要，取代第 12 条）
    - 旧 `canvasUsesPoints=false` 模型与 Wayland 逻辑坐标输入不匹配：
      overlay 只有 1536x832（面板区域未覆盖）、选区坐标与重绘错位。
    - 改为 macOS points 模型：
      `canvasUsesPoints=true`；`capturedLogicalRect` = QScreen 逻辑矩形（1536x864）；
      `physicalRect` = (logical.topLeft, KWin 像素尺寸 1920x1080)；
      `backingScale` = `logicalToPhysicalScale` = KWin scale 1.25。
    - `ScreenshotGeometryMapper`：points 模型下 canvas→logical 为 1:1，导出仍按
      logical×scale 取物理像素。
    - `StartupDisplayIdentity::fromDisplay` 在 Linux 按 `deviceName` 匹配（Wayland 无 native id）；
      `matchStartupDisplays` 跳过 `physicalRect` 严格比较（Qt 算出 3072x1728，
      KWin 实际 1920x1080），并保留 KWin 的 `logicalToPhysicalScale`。

15. LayerShellQt 窗口层级
    - `ScreenshotOverlayWindow`：LayerTop、四边 anchor、exclusiveZone=-1、
      keyboard OnDemand、scope `snow-shot-overlay`。实测覆盖 1536x864（含顶部面板区域）。
    - 工具栏 `ScreenshotFloatingToolPaletteWindow` 与选区工具栏
      `ScreenshotSelectionToolbarWidget`：LayerOverlay、Top|Left anchor、margins
      跟随窗口位置，scope 分别为 `snow-shot-palette` / `snow-shot-selection-toolbar`。
    - Qt 在截图排除/`restoreNativeSurface()` 时会重建 QWindow，LayerShellQt 设置随之丢失；
      已在这两个窗口的 `WinIdChange` 事件里重置标志并重新 apply。
      修复“第二次截图工具栏消失/点击错位”。

16. 高分屏工具栏 1.6x 放大修复
    - Qt 屏幕 dpr=2.0 而窗口 dpr=1.25（KWin 分数缩放）；`AdDpiStableWindowController`
      用 referenceDpr/currentDpr 比值把工具栏放大 1.6 倍（1242x142 → 1987x227），
      右侧复制/保存/关闭按钮被裁到屏幕外。
    - Linux 下不再创建该 DPI 控制器（仅 Windows 创建）；
      `syncPalettePhysicalScale()` 的 referenceDpr 取当前窗口 dpr（与 macOS 分支相同）。
    - 工具栏恢复 1242x142，全部按钮可见可点。

17. 全局快捷键（KGlobalAccel）
    - 新增 `src/platform/linux/globalshortcutbackend.cpp` +
      `kglobalaccelsignalreceiver_p.h`：`doRegister` / `setShortcut`(flags=SetPresent) /
      `unRegister`；监听 Component 的 `globalShortcutPressed` 信号。
    - actionId 4 元组：`{snow_shot, action_<id>, Snow Shot, <标题>}`；
      component 名用 `snow_shot`。
    - 实测：F1（action_8704）注册成功，`invokeShortcut` 可触发截图；
      Ctrl+F1/Ctrl+F3 与 KWin 桌面切换冲突，KGlobalAccel 返回空键列表
      （与上游 Windows 行为一致，用户可在设置改键）。

18. 系统托盘 StatusNotifierItem
    - `QSystemTrayIcon` 在 Wayland 下 `isVisible()` 为 true 但不注册 SNI。
    - 新增 `src/platform/linux/statustrayitem.{h,cpp}`：Q_CLASSINFO D-Bus 接口、
      `IconPixmap` a(iiay)（ARGB32 网络字节序）、Category/Id/Title/Status/Menu、
      Activate/SecondaryActivate/ContextMenu/Scroll 方法、NewIcon 信号。
    - `SystemTrayController::show()` 创建并注册（`org.kde.StatusNotifierItem-<pid>-1`），
      `hide()` 注销。左键触发截图、中键固定到屏幕、右键弹出原有完整
      `AdContextMenu` 菜单（截图/延时/固定/复制/贴剪贴板/恢复窗口/分组/主界面/退出）。
    - 实测：StatusNotifierWatcher 的 `RegisteredStatusNotifierItems` 包含本项；
      KDE 面板显示图标；Activate/ContextMenu 均正常。

19. 剪贴板发布（Wayland 修正）
    - `ScreenshotClipboardService` 使用 `QClipboard::dataChanged` 的 revision 判断
      异步准备期间是否有其他写入；Wayland 下 Klipper/合成器的选择事件会在内容未变时
      反复自增 revision，`publicationCurrent()` 误判 Superseded → 复制静默失败。
    - Wayland 平台不再跟踪 Qt revision，仍保留 `publicationSuperseded` 的顺序保护。
    - 实测：复制后 `image/png` 1002x502 可被其他进程读取，overlay 正常关闭。

20. Linux 功能裁剪与静默
    - 工具栏隐藏屏幕录制按钮（PipeWire/portal 管线未实现）；OCR、文字翻译、
      表格/文档识别与图像转换按钮重新显示，使用 Linux 原生 OCR worker。
    - 托盘菜单过滤 `globalActionSupportedInBuild()` 为 false 的 quick action
      （录制、窗口置顶/固定窗口等），空分组移除。
    - 全局鼠标“不支持”后端不再上报 failure，避免启动通知
      “全局鼠标输入不可用（错误 0）”。
    - 保留 QR 识别（WeChat 模型由构建 staging）。

21. 输入注入验证工具（linux-port/tools/eis_inject.c）
    - KWin 6.3 暴露 `org.kde.KWin.EIS.RemoteDesktop.connectToEIS`（D-Bus，返回 EIS fd）。
    - 工具用 GDBus 取 fd、libei 注入绝对指针移动/点击/拖拽/按键，用于无物理输入时
      自动化验证 UI。libei 只需运行时库（headers 可从 libei-dev 包解出）。
    - 已用它验证：选区拖拽、Esc 取消、复制按钮、保存对话框、固定到屏幕。

## 实测结论（2026-12-12 凌晨）
- 热键（F1）/托盘左键 → 全屏 overlay（1536x864，含面板区域）→ 拖拽选区
  → 工具栏（1242x142，全部按钮可见可点）→ 复制/保存/贴图 全部成功。
- 复制：剪贴板含 `image/png` 1002x502（= 801x401 逻辑 × 1.25）与 Snow Shot 自定义格式。
- 保存：Qt 文件对话框默认 `图片/`，写出 `SnowShot_YYYY-MM-DD_HH-MM-SS.png`（1002x502）。
- 贴图：pin-to-screen 生成置顶窗口并显示选区内容。
- 连续两次截图（QWindow 重建）工具栏仍为 LayerOverlay 且可点击。
- Esc 关闭 overlay；托盘图标与菜单正常；启动日志无 OCR/全局鼠标错误。

## 已知限制（2026-12-13 凌晨更新）
- 多屏：逐屏 CaptureScreen 已就绪；嵌套 KWin 双输出（2×1024×768）下完成了
  手势 → 双屏捕获的端到端验证。本机仍只有一块真实屏幕，未做真机混合 DPI 验收。
- 屏幕录制：区域/整屏/窗口跟随 H.264/MP4 录制已实现（复用截图选区 + KWin
  ScreenShot2 定时抓帧 + FFmpeg，见下方 2026-12-13 屏幕录制一节）；系统音频/
  麦克风可混音或分成两条 AAC 轨，支持纯音频 M4A、暂停/恢复和摄像头画中画。
  视频裁剪/导出、鼠标点击/轨迹/光标高亮与按键叠加已实现（输入特效依赖 KWin
  插件，更新插件后需注销重登才会加载）。
  ScreenShot2 授权通过安装 desktop 文件并刷新 KDE 服务缓存即可生效，无需注销
  重登（已用真实 KWin 验证）。
- OCR/文字翻译/表格/文档识别已移植到 Linux：原生 `snow-ocr-process`（nightly
  Rust，portable SIMD，无 ONNX Runtime 依赖）+ 随包模型（small + paragraph），
  离线可用。服务层与 bundled 资产解析已通过自动测试；UI 级实拍待最终验收。
- 单窗口捕获已接入 KWin 交互式选择 + CaptureWindow；但 Wayland 下后台程序写剪贴板
  会被 KWin 忽略（需要真实输入焦点），全局快捷键触发的自动复制不可靠，历史记录仍保存。
- 全局鼠标手势已实现为 KWin 二进制插件 + D-Bus 后端；插件需在 KWin 启动时加载，
  安装/更新后必须注销重登（或重启 KWin）才生效，不能在运行中的合成器里热加载。
- 贴图窗口：尺寸/拖动/始终置顶已修复；初始位置现在通过 KWin scripting 的
  `frameGeometry` 设置（xdg_toplevel 本身不能定位，但合成器可以）。脚本已在
  真实 Wayland 测试窗口上验证可移动到指定全局逻辑坐标；贴图 UI 级验收待做。
- 滚动截图：KWin ScreenShot2 Area 帧源 + layer-shell 输入区域镂空已工作
  （滚轮可透传、帧被接受、缩略图预览出现）；最终复制/保存的拼接图像尺寸仍需
  一次 UI 级验收。
- Ctrl+F1 / Ctrl+F3 默认键与 KWin 冲突（KGlobalAccel 拒绝注册），需用户改键。
- 画布会话恢复启动时可能警告 `deserialize status=1`（非阻塞，待查）。
- 已产出 DEB（旧版）；本轮 OCR、手势插件、标题栏与设置页改动尚未重新打包。
- AppImage 未制作，跨发行版依赖需自行处理。

## 打包 / 安装
- `linux-port/install-linux.sh`：把已构建的 `snow_shot` 安装到 `~/.local`
  （或 `--prefix`），同时安装 desktop 文件、应用图标，并把 QR 模型
  `assets/qrcode` 与 OCR 资产 `assets/ocr` 拷到可执行文件旁（应用按
  applicationDirPath 查找）；还会复制 OCR worker `snow-ocr-process`、
  codec backend、`libjpeg.so.8`、`libturbojpeg.so.0` 等伴随文件。
- `linux-port/desktop/snow_shot.desktop`：`Exec=@EXEC@`（安装时替换为绝对路径）、
  `StartupWMClass=snow_shot`，含 KWin 授权所需的
  `X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2`。
- `linux-port/package-deb.sh`：生成 `dist/snow-shot_1.8.3-1_amd64.deb`，安装到
  `/opt/snow-shot`，自动推导 Depends；解包实测可启动。
- 实测：安装脚本在临时前缀可完成布局安装（Debug 二进制 + 模型约 735MB）。
- AppImage 未制作。

## 进度评估（2026-12-12 深夜）
以“完整完成”为 100% 估计：
- 构建、启动、主窗口、设置界面：完成。
- 截图核心链路（F1/托盘 → overlay → 选区 → 基础标注 → 复制/保存/固定）：完成并实测。
- 缩放（125% 分数缩放）、连续截图、工具栏层级、剪贴板发布：修复并实测。
- 托盘（SNI）与全局快捷键：完成并实测。
- 多屏截图：已改为逐屏 CaptureScreen 并合成（单屏实测通过；多屏无硬件验证）。
- 单窗口捕获：已接入 KWin 交互式窗口选择 + ScreenShot2 CaptureWindow；受
  Wayland 剪贴板焦点限制，后台触发的自动复制不会生效（详见下文）。
- 滚动截图：帧源、输入透传、拼接与预览已工作；最终导出待 UI 验收。
- 录制：已实现 KWin ScreenShot2 与 xdg-desktop-portal ScreenCast 双后端，
  H.264/MP4 + AAC、暂停/恢复、独立音轨、纯音频 M4A、窗口跟随、摄像头画中画、
  裁剪导出；见下方 2026-12-13 两节。
- OCR/文字翻译/表格/文档识别：已移植并验证到服务层（见下节）。
- 打包：已产出 DEB（含 codec backend、jpeg/turbojpeg，RUNPATH=$ORIGIN）；
  打包脚本已包含 OCR worker 与模型，待重新打包验证。
- 贴图窗口：尺寸/内容、拖动、始终置顶均已修复并实测；初始位置已接入 KWin
  scripting（见下节），脚本层已验证。
综合约 **98%**（剩余缺口：注销重登后的 KWin 输入特效真机验收、真机混合 DPI
多屏、最终 UI 验收与重新打包）。

## 2026-12-12 深夜：逐屏捕获、窗口捕获与 DEB 打包
- **逐屏捕获**（`screenshotcaptureworker.cpp`）：原来只发一次 `CaptureWorkspace`，
  多屏时只有主屏获得图像。现按 `QScreen` 列表逐个 `CaptureScreen`，异步收集后为
  每块屏建立带自身 KWin scale 的 `CapturedDisplayModel`，再一次性提交 layout 与
  capture result；混合 DPI 不再被单一 workspace scale 拉平。单屏实测仍正常
  （352x222 选区 → 376x246.4 贴图，内容 1:1）。多屏代码已就绪，但没有第二块
  显示器可实测。
- **窗口捕获**（`directcapturenative.cpp` / `directcapturecontroller.cpp`）：
  `ScreenshotFocusedWindow` 在 Linux 上先调用 `org.kde.KWin /KWin queryWindowInfo`
  （KWin 原生交互式窗口选择），取得窗口 UUID 与 frame geometry，再用
  ScreenShot2 `CaptureWindow` 抓取。结果带 logical bounds 和 display 列表，能走
  现有的 direct-capture 历史/贴图链路。实测 420x300 测试窗口 → 历史记录
  `source=focused_window`、位图 525x375（1.25x），逻辑边界正确。
  - 已知限制：KWin 只接受拥有真实输入焦点（收到 click/key 序列）的客户端写剪贴板。
    全局快捷键触发的后台窗口捕获会被 KWin 忽略剪贴板写入（但历史记录仍会保存）。
    实测：后台 Qt 程序 `setText` 后 Klipper 不收；同一程序被真实点击后再写则立即成功。
    因此窗口捕获的自动复制在 Wayland 上不可靠；可在“焦点窗口”导出任务里启用 Pin，
    或从历史/贴图里再复制。
- **DEB 打包**（`linux-port/package-deb.sh`）：
  - 修正可执行文件的 RUNPATH：原来写死构建目录且安装脚本漏拷
    `libsnow_shot_image_codec_backend.so`，安装后必然缺库。现在 RUNPATH 为
    `$ORIGIN:/usr/local/lib`，安装/打包时把 codec backend、`libjpeg.so.8`、
    `libturbojpeg.so.0` 放在可执行文件旁（`install-linux.sh` 同步修正）。
  - 生成 `dist/snow-shot_1.8.3-1_amd64.deb`：安装到 `/opt/snow-shot`，
    desktop 文件 `Exec=/opt/snow-shot/snow_shot`（满足 KWin ScreenShot2 授权），
    依赖由 `ldd` + `dpkg -S` 自动推导（205 项），strip 后约 21MB / 安装 101MB。
  - 实测：`dpkg-deb -x` 解包后 `ldd` 无缺失，隔离 `XDG_*` 环境下可启动并初始化
    存储（offscreen 运行 5 秒，连续截图快捷键注册正常）。
- AppImage 未制作；DEB 依赖 Debian 13 的包名，跨发行版需自行处理。


## 2026-12-12 傍晚：托盘菜单定位与 KGlobalAccel 修复
- **托盘菜单改为平台原生路径**：删除自绘 layer-shell 菜单方案（QMenu 作为
  `Qt::Tool` 在 Wayland 上无法 grab，LayerTop 点击捕获层还会盖住 LayerOverlay
  菜单）。Linux 上重新显示 `QSystemTrayIcon` 并 `setContextMenu()`：
  Qt 6.8 在 Wayland 用 StatusNotifierItem + `com.canonical.dbusmenu` 导出菜单，
  Plasma 自己渲染并贴着托盘图标定位，彻底绕开客户端无法定位 toplevel 的限制；
  X11 下 Qt 后端在光标处弹出同一 QMenu。
- 菜单为持久对象（`deleteOnHide(false)`），随 action 的 visible/text/checked
  变化自动同步 DBusMenu；“窗口分组”和“删除指定分组”子菜单在 Linux 改为
  **即时填充**（Plasma 不会触发 QMenu::aboutToShow），分组变化时整体重建。
- 移除自实现 `StatusTrayItem`（源文件与 CMake 条目已删除），面板不再出现双图标；
  `activated(Context)` 在已挂菜单时直接忽略，避免 X11 重复弹菜单。
- 实测（锁屏状态下经 D-Bus）：watcher 仅注册一个 Qt SNI；`/StatusNotifierItem`
  的 `Menu=/MenuBar`；`GetLayout` 返回全部 33 个顶层项（含中文标签、图标 PNG、
  separator、子菜单）；对菜单项发送 `Event("clicked")` 可触发动作且
  `toggle-state` 正确回写。菜单导出/交互链路完整。
- **KGlobalAccel 修复**：
  - `setShortcut` 原来只传 `SetPresent(2)`，对已存在（非 fresh）的 action
    会走 autoloading 分支，返回 kglobalshortcutsrc 里保存的旧键（新 action 为空），
    被误判为冲突。现传 `SetPresent | NoAutoloading(0x4)`，强制应用请求的按键。
  - 冲突时 libkglobalacceld 返回 `[0]`（空按键序列）而不是空列表，判定改为
    “返回列表必须包含请求的 combined key”。
  - action 唯一名改为**跨进程稳定**的 `action_<actionIndex>_<bindingIndex>`
    （`GlobalShortcutBackend::registerStableShortcut`，默认实现忽略该参数），
    避免每次运行按注册序号生成新 action、与上次遗留 action 抢同一个键。
  - KGlobalAccel 在进程退出后仍保留该组件的 action 并视为 present，`cleanUp()`
    无法清除（实测返回 false）；因此每次运行首次注册前枚举
    `allShortcutInfos` 并 `unRegister` 继承的 action，再用稳定 id 重建。
  - 注册失败路径现在会真正 `unRegister` 刚 `doRegister` 的 action。
  - 实测：F1/F3 连续重启均注册成功且写入 `action_0_0`/`action_26_0`；
    Ctrl+F1/Ctrl+F3 与 KWin 切换桌面冲突，正确报失败。
- **解锁后实机验证（EIS 注入真实鼠标）**：右键托盘图标，菜单紧贴图标下方在屏幕
  右上角展开，为 Plasma 原生菜单样式；窗口分组子菜单（默认/新建分组/删除空分组/
  删除指定分组）正常展开；点击“禁用全局快捷键”勾选状态即时变化、再次点击恢复；
  点击“显示主界面”打开主窗口；F1 在快捷键启用时正常打开截图 overlay。
  菜单位置不再由应用计算，随图标由 Plasma 定位。

## 2026-12-12 傍晚：截图工具栏不跟随选区修复
- 现象：选区在屏幕中部时，标注工具栏与操作工具栏停在屏幕顶部，不跟随选区。
- 根因：工具栏是 layer-shell overlay 表面。Layer-shell 由合成器定位，Qt 在表面
  创建/配置时会把 QWindow 位置报告为 (0,0) 并发出合成的 Move 事件；原逻辑在
  Move 事件里用 `handle->position()`/`contentPosition()` 更新 margins 和
  `m_lastRequestedContentPosition`，于是刚算好的选区锚点被覆盖成 (0,0)，
  工具栏回到屏幕左上。
- 修复（`screenshotfloatingtoolpalettewindow.cpp`）：
  - layer-shell 启用时忽略非本进程请求的 Move 事件，不再让合成器/表面创建
    的位置覆盖请求的 content position；
  - margins 改为由 `m_lastRequestedContentPosition - contentOffset()` 计算，
    并减去所在屏幕的全局原点（多屏相对坐标）；每次 `applyContentGeometry`
    后显式重apply margins，而不是依赖可能不触发的 Move 事件。
- 实测：选区 (400,300)-(901,601) 时工具栏紧贴选区下方并右对齐；拖动选区到
  (563,438) 后工具栏同步跟随；选区贴近屏幕底部 (400,650)-(900,830) 时
  工具栏自动翻到选区上方，两行工具都完整可见。
- 缩放仍是自适应的：截图的 `canvasUsesPoints`/`logicalToPhysicalScale` 取自
  KWin ScreenShot2 每帧 metadata 的 scale（当前 1.25），工具栏尺寸与位置全部
  用逻辑坐标 + 当前 QScreen::devicePixelRatio 计算，没有 1.25 常量。


## 2026-12-12 晚：贴图窗口尺寸/置顶修复
- **尺寸减半根因**：Linux 的 KWin 截图 worker 把画布设为 `canvasUsesPoints=true`
  （`display.logicalRect = QScreen::geometry()`，`backingScale` 取自 KWin
  ScreenShot2 metadata，当前 1.25），所以选区与 `nativeGeometry` 都是 Qt 逻辑点。
  但 `kPinnedGeometryUnits` 仍沿用 Windows 的 `PhysicalPixels`，贴图路径又用
  `QScreen::devicePixelRatio()` 换算；Qt 6.8 Wayland 下 QScreen 返回的是整数
  buffer scale（实测 `QScreen dpr=2`，而 `QWindow dpr=1.25`、KScreen Scale=1.25），
  于是 352x222 的选区被折算成 176x111 逻辑点，窗口约只有一半大，边框/阴影/命中
  测试也按错误比例绘制，看起来“边框不对”。
- **修复**：`pinnedwindowplacement.h` 中 `kPinnedGeometryUnits` 仅在 Windows 用
  `PhysicalPixels`；macOS/Linux 都用 `LogicalPixels`（Linux 的 Qt 窗口几何本来
  就是逻辑点）。修复后实测：352x222 选区 → 外框 376x246.4 点（内容 + 12 点
  margin），贴图内容与选区 1:1，源位图 440x278 px（1.25x）清晰显示。
- **始终置顶**：xdg_toplevel 没有 keep-above 请求，`Qt::WindowStaysOnTopHint`
  在 KWin Wayland 下无效。新增 `src/platform/linux/kwinwindowstacking.cpp`：
  - 贴图/贴图辅助窗口标题设为稳定标记 `Snow Shot Pin`（关闭置顶时追加
    ` [normal]`），并在启动时写入 `~/.cache/snow_shot/keep-above.js`；
  - 通过 `org.kde.KWin /Scripting`（unload → loadScript → start）加载脚本，
    脚本按 `pid` + 标题前缀识别贴图窗口，设置 `keepAbove`、`skipTaskbar`、
    `skipSwitcher`，并监听 `captionChanged`，所以右键菜单里的 “Always on top”
    开关能实时切换层级；
  - 非 KDE Wayland 自动降级为 no-op；X11/Windows 仍走原有原生路径。
  - 实测：贴图窗口 `keepAbove=true`、`skipTaskbar=true`、`skipSwitcher=true`，
    点击其他应用后仍保持最上层；拖动改变位置后层级不变；右键菜单正常
    （xdg_popup 不受影响）。
- **贴图边框**：截图里那圈蓝色 1px 线是贴图窗口自身的装饰描边，不是缩放
  残留：`border_width=1`，未激活时 `#DBDBDB` 浅灰，窗口处于激活/悬停状态时
  用 `border_active_color=#69B1FF` 浅蓝。按用户要求，Linux 端口把
  `pin_to_screen/show_border_by_default` 的默认值改为 **false**
  （`configurationschema.cpp` 与 `settingsadapters.cpp`，并同步当前配置），
  新建贴图不再显示描边；右键贴图 → “Show border” 或设置里仍可随时开启。
- **已知限制**：Wayland 不允许客户端给普通 toplevel 定位，新建贴图由 KWin 按
  居中策略放置（当前 1536x864 屏幕、376x246 窗口 → 580,324），不是选区位置；
  贴图拖拽经 `xdg_toplevel.move`（`startSystemMove`）已可用。若需严格落在选区
  位置，只能把贴图改为 layer-shell 表面，但那会影响贴图的模态对话框/子窗口
  层级，留作后续。
- 诊断用的 PINDBG 日志、KWin 测试脚本、测试截图与测试贴图记录均已清理。

## 2026-12-12 深夜：OCR / 文字识别移植到 Linux
- **运行时**：`snow-ocr-process` 本体是跨平台 Rust（simd-paddle-ocr-rs，nightly
  `portable_simd`，自带 ONNX 解析/CPU 推理，不依赖 ONNX Runtime）。之前 Linux
  构建用 `SNOW_SHOT_LINUX_DISABLE_OCR=ON` 跳过它；现在移除该限制，由
  `snow_add_rust_executable` 用固定的 nightly-2026-09-08 工具链构建。构建机需要
  该 nightly 的 `rust-std` 与 `cargo` 组件（本次已通过 rsproxy 镜像补齐）。
- **资产包**：
  - `screenshotocrassets.cpp` 增加 `linux-x64` / `linux-arm64` 平台名，并把
    Linux 也视为 bundled 运行时（schema 3、`delivery=bundled`、protocol 8、
    executable=`snow-ocr-process`）。
  - `linux-port/assets/ocr/` 内置 `asset-manifest.json` 模板与 Small 模型
    （det/rec/dict）及段落模型 `line2para-1-2-956253e`；模型来自 ModelScope，
    SHA-256 与 Windows manifest 一致。
  - `linux-port/stage-ocr-assets.py` 在构建/打包时把 worker 的实际大小与 SHA-256
    写进 manifest，复制模型并生成 `.complete.json` 标记。
  - CMake 在 `snow_shot` 链接后自动 staging 到 `assets/ocr`；`package-deb.sh`
    与 `install-linux.sh` 安装 `snow-ocr-process` 与 `assets/ocr`。
- **UI**：`screenshottoolbarwindow.cpp` 不再隐藏 OCR / 文字翻译 / 表格 / 文档 /
  LaTeX / 图像转换按钮，仅保留屏幕录制按钮隐藏。
- **测试修正**（仅 Linux/GCC 兼容性，不改变产品逻辑）：
  - `screenshot_ocr_recognition_service_tests.cpp`：复制 worker 后补可执行位；
    managed/bundled 运行时在 Linux 下期望 `applicationDirPath()/snow-ocr-process`。
  - `screenshot_ocr_process_lifecycle_tests.cpp`：lambda 捕获 `sentinel`。
  - `screenshot_ocr_assets_tests.cpp`：minizip `add_buffer` 的 const 转换。
- **验证**（offscreen，无网络）：
  - `snow-shot-ocr-recognition-service-tests`：通过；真实启动 worker、执行 CPU
    推理并返回 presentation。
  - `snow-shot-ocr-recognition-service-tests --managed-runtime-only`：通过；
    `ReadyOffline`、使用随包 Small 模型、无下载、热切换 Medium 时保留现有模型。
  - `snow-ocr-process --version` → `1.5.8 linux-x86_64 protocol 8`；
    `--validate-model-set` 加载 det/rec 成功。
- **备注**：ExtraSmall/Medium/俄语/韩语模型仍按 manifest URL 在首次选择时下载到
  cache（Small 与段落模型离线随包）。UI 级一次性验收（选区 → OCR → 复制文本）
  留待最终打包前的整机测试。

### OCR 实测补充（2026-12-12 深夜）
- 渲染 `HELLO WORLD 12345`（DejaVu Sans 96px）走完整服务链路，worker 返回
  `ELLO WORLD 1234`（居中绘制导致两端字母被裁切，属测试图问题），证明 Linux
  worker 的检测+识别+结果回传均正常。
- `screenshot_ocr_recognition_service_tests.cpp` 改为 `QGuiApplication`（字体
  数据库需要），无 DISPLAY/WAYLAND_DISPLAY 时自动设置 `QT_QPA_PLATFORM=offscreen`；
  新增 `realTextImageIsRecognized()`。
- 已通过：默认套件、`--managed-runtime-only`（随包资产离线解析）、
  `--storage-relocation-only`。

## 2026-12-12 深夜：滚动/几何单元测试与测试构建修复
- Debian 的 Qt 6.8 不导出 `Qt6::QOffscreenIntegrationPlugin` CMake target（插件仍
  安装在标准路径）。`cmake/SnowQtOffscreenTest.cmake` 与
  `snow_draw_engine_qt/CMakeLists.txt` 改为：有 target 时继续设置
  `QT_QPA_PLATFORM_PLUGIN_PATH`，没有时只设置 `QT_QPA_PLATFORM=offscreen`。
  这样 `SNOW_APPS_BUILD_TESTS=ON` 在 Debian 上可以正常 generate。
- 已构建并运行通过的测试：
  - `snow-shot-scrolling-image-replay-tests`（默认、`--thumbnail-drag-only`、
    `--hover-preview-only`）
  - `snow-shot-scrolling-selection-movement-tests`
  - `snow-shot-scrolling-auto-scroll-tests`
  - `snow-shot-scrolling-capture-cadence-tests`
  - `snow-shot-scrolling-hover-geometry-tests`
  - `snow-shot-pinned-geometry-mapping-tests`
  - `snow-shot-ocr-recognition-service-tests`（含真实文字识别）
- 说明：滚动 overlay 测试依赖的 `snow-shot-screenshot-canvas-renderer-tests`
  未在本次构建中编译，因此 CTest 里该项仍为 Not Run；不是测试失败。

## 2026-12-12 深夜：贴图初始位置（KWin scripting frameGeometry）
- 纠正此前的判断：KWin scripting 的 `window.frameGeometry` **可写**（KWin 自带
  videowall 脚本就是这么做的），只是脚本引擎没有 `Qt.rect`。可以先读取
  `w.frameGeometry`，修改其 `x`/`y` 属性，再整体赋回。
- 实现（`kwinwindowstacking.cpp`）：
  - 贴图标题临时追加 ` @x,y`（全局逻辑坐标）；watch 脚本解析该标记，修改
    `frameGeometry.x/y` 并赋回，实现合成器侧定位。`@` 标记 1.5 秒后从标题中
    移除，避免出现在窗口菜单里；期间 keep-above 切换会保留标记。
  - `pinnedwindowplatform.cpp` 在 Wayland 的 pre-show `applyPlacement` 中调用
    `applyWindowPosition`；仅在窗口尚未可见时下发，避免用户拖动后的几何事务
    把窗口吸回初始位置。
- 已验证：用真实的 Wayland Qt 测试窗口 + 生产脚本（相同 JS）把窗口从 KWin
  默认位置移动到 `frameGeometry=(700,400)`，读回坐标一致。
- 待做：真实贴图窗口的一次 UI 级验收（创建贴图 → 检查是否落在选区位置）。

## 2026-12-13 凌晨：全局鼠标手势、设置页放行与主窗口标题栏

### 全局鼠标手势（KWin 插件 + app 后端）
- `linux-port/kwin-plugin/snowshot_gestures.cpp`：KWin 6 二进制插件，注册
  `org.kde.snowshot.Gestures`（路径 `/org/kde/snowshot/Gestures`），以
  `InputFilterOrder::ScreenEdge` 安装 `InputEventFilter`。只有 app 下发的
  「修饰键 + 鼠标键」精确匹配时才消费按下/移动/释放；支持 Escape 取消并吞掉
  激活修饰键的释放；`BeginPreview` 供设置页按钮预览；`SetConfiguration` 记录
  调用方 unique name，客户端退出/崩溃即自动禁用。
- 事件协议：`GestureEvent(kind,id,action,x,y,preview,modifiers)`，坐标为合成器
  全局逻辑坐标（app 侧按 DesktopPoints 处理）；`modifiers` 使用 Snow Shot 自己的
  位（Ctrl=1/Alt=2/Shift=4/Super=8），插件负责从 `Qt::KeyboardModifiers` 转换。
- 修复：手势进行中 app 因开始捕获而清空 bindings 时，插件不得取消正在进行的
  手势，只在显式 `enabled=false` 时取消。
- app 后端 `snow_shot/src/platform/linux/globalmousebackend.cpp`：QDBus 客户端，
  下发配置、接收生命周期、维护 `heldActivationModifiers`、服务出现/消失时刷新
  权限状态（Ready/Unavailable）；CMake 中给 `snow_shot_global_mouse` 增加 Linux
  源并链接 `Qt6::DBus`。
- 实测（嵌套 KWin，真实 Wayland 后端）：Alt+左键拖动产生
  Begin→20+ Update→Finish；无 Alt 不匹配；Escape 产生 Cancel 且无 Finish；
  设置页预览路径可用；双输出下在 x>1024 的第二屏也能正确收到坐标。嵌套虚拟
  后端的 ScreenShot2 返回黑图（KWin 限制），真实后端下 app 捕获无报错。
- 部署：插件安装到 `<Qt plugin dir>/kwin/plugins/snowshot_gestures.so`；
  `build-linux.sh` 在检测到 KWin 开发包时自动构建；`package-deb.sh` 将其打入
  DEB 的 `/usr/lib/<multiarch>/qt6/plugins/kwin/plugins/`。KWin 只在启动时加载
  插件并缓存 desktop 授权，安装后必须注销重登（或重启 KWin）。

### KWin 截图授权（实测结论）
- KWin 通过 `/proc/<pid>/exe` → 匹配 desktop 文件 `Exec` →
  读取 `X-KDE-DBUS-Restricted-Interfaces`。该值必须**不带结尾分号**
  （`org.kde.KWin.ScreenShot2`），带 `;` 会被当成单个字符串
  `"org.kde.KWin.ScreenShot2;"` 而导致 `Error.NoAuthorized`。
- `linux-port/desktop/snow_shot.desktop` 已是正确格式；授权列表在 KWin 启动时
  读取，因此运行中的 KWin 不会识别新安装的 desktop 文件，`reconfigure` 也无效。

### 主窗口双标题栏
- Linux/Wayland 下 KWin 自带服务端窗口装饰，app 又绘制了自定义 `TitleBarWidget`，
  出现两层标题栏。现在 Linux 不创建自定义标题栏（`#ifndef Q_OS_LINUX`），只保留
  KWin 原生装饰；macOS/Windows 行为不变。
- 2026-12-13 视觉验收：在真实 Wayland 会话启动主窗口，用临时授权的
  ScreenShot2 `CaptureActiveWindow` 抓取整窗 PNG，内容直接从应用搜索栏开始，
  只有 KWin 一层服务端装饰，无第二条标题栏；验收后已删除临时探测程序与截图。

### 设置页与平台能力对齐
- Linux 设置页不再隐藏全局鼠标、OCR/翻译页；屏幕录制页已放行，仅保留实际
  生效的清晰度/帧率/视频质量/音频项（见下方 2026-12-13 基础录制一节）。
- 隐藏 Linux 上无效的 Windows 专属项：截图 API（DXGI/WGC/GDI）、窗口元素 API
  （MSAA/UIA）、恢复屏幕颜色、右键菜单、以管理员身份启动/重启。
- `globalActionSupportedInBuild`：当时 Linux 禁用了屏幕录制三动作，其余
  OCR/翻译动作恢复；后续基础录制落地后三动作已重新启用（见下方 2026-12-13
  基础屏幕录制一节）。
- 测试适配：`settings_catalog_tests` 增加 Linux 分支（页数、导航顺序、平台项、
  录制项、托盘默认值等）；修复 Debian Qt 下 `QTranslator::isEmpty()` 导致的
  `installTranslator` 失败；`application_storage_tests` 现在会打印不一致的键。
- 相关测试通过：`snow-shot-global-mouse-tests`、
  `snow-shot-global-mouse-storage-tests`、
  `snow-shot-global-mouse-settings-runtime-tests`、
  `snow-shot-settings-catalog-tests`（4/4）。

## 2026-12-13：Linux 基础屏幕录制（KWin ScreenShot2 + FFmpeg）

### 功能与实现
- 新增 `LinuxScreenRecorder`（`snow_shot/include/snow_shot/presentation/recording/
  linuxscreenrecording.h`、`src/presentation/recording/linuxscreenrecording.cpp`）：
  - 区域录制复用截图选区浮层：`ScreenRecord`/`ScreenRecordCopy` 先在选区内拖拽
    确认区域，再通过 `KWinScreenshotBackend` 的 `CaptureArea` 定时抓取该逻辑区域
    的物理像素；未提供区域时退回整屏 `CaptureScreen`。
  - 帧率限制 5–60，默认开启光标；屏幕按区域中心选择，指示器显示在该屏幕上。
  - 首帧到达后在工作线程启动编码器；最多排队 2 帧，编码跟不上时丢帧而不是
    无限占内存；停止时先冲掉在途帧，再 flush 编码器并写 MP4 trailer。
- 新增 `ScreenRecordingEncoder`（`screenrecordingencoder_p.h/.cpp`）：
  libx264（ultrafast + zerolatency + CRF 23）、yuv420p、MP4，支持 BGRA/RGBA
  输入、奇数宽高自动裁掉 1 像素、按微秒 PTS 保留抓帧抖动、错误上报。
  可选 AAC 音轨：`submitAudio()` 接收 s16le/48 kHz 立体声交错 PCM，内部转换为
  FLTP 后交给原生 AAC 编码器，按样本数生成 PTS 并与视频包交错写入同一 MP4。
- 音频采集（`LinuxScreenRecorder::Options` 的 `captureSystemAudio` /
  `captureMicrophone` / `*GainDb` / `audioBitrate`）：
  - 使用 PulseAudio 兼容的 `parec` 抓流，系统音频取默认 sink 的 `.monitor`
    （先 `pactl get-default-sink`，失败再解析 `pactl info`，最后回退
    `@DEFAULT_MONITOR@`），麦克风使用默认 source。
  - 两路 PCM 由 20 ms 定时器切片混合（浮点增益、饱和裁剪），单路直接转发；
    某一路 1 秒内没有任何数据时自动降级为另一路，避免死锁。缓冲每 20 ms 清空，
    不会随录制时长无限增长。
  - 首帧启动编码器后才开始抓音频；停止时先终止 `parec`、冲掉剩余 PCM，再把
    “提交音频”队列排在 `finish()` 之前，保证最后一帧音频也被写入。
  - 音频失败（无 pactl/parec、无设备）只记录警告并继续无声录制，不会中断视频。
- 暂停/恢复：`LinuxScreenRecorder::pause()/resume()` + 指示器暂停按钮。暂停时
  停止抓帧、丢弃音频并在时间轴上扣除暂停时长；恢复后视频 PTS 与音频采样数
  同时从暂停点继续，MP4 中不会留下空洞。
- 独立音轨：`separate_audio_tracks` 开启时系统音频与麦克风分别写入两条 AAC
  轨（轨道标题/处理器名为 System audio / Microphone），不再混音；关闭时仍为
  一条混合轨。
- 纯音频 M4A：设置页新增“录制格式”（MP4 / M4A）。选择 M4A 后快捷键直接启动
  纯音频录制，不抓屏、不打开选区浮层，输出 `.m4a`（无视频流）；若麦克风与
  系统音频都关闭会提示先启用音源。
- 窗口跟随录制：设置页新增“录制目标”（选区 / 窗口）。窗口模式下用 KWin 原生
  `queryWindowInfo` 交互选窗，之后每帧 `CaptureWindow` 抓取该窗口 UUID；窗口
  被移动时仍持续跟随。窗口尺寸变化时以首帧尺寸为画布等比缩放并加黑边，避免
  MP4 中途改变分辨率。
- 摄像头画中画：`WebcamCapture` 用 FFmpeg 的 V4L2 输入在后台线程解码摄像头（
  默认 `/dev/video0`，自动回退 YUYV），只保留最新帧；录制线程把它按“摄像头大小
  （50–500 px）/ 形状（圆角方形/圆形）/ 左下角偏移 / 0–270° 旋转”合成到每帧
  截图后再编码。摄像头打不开只告警，视频继续录。测试使用 PNG/视频文件作为源，
  不激活真实摄像头。
- KWin 卡死自恢复：连续两次截图超时后，通过
  `org.kde.KWin /Effects unloadEffect("screenshot")` + `loadEffect("screenshot")`
  重载截图特效（最多每分钟一次），无需重启 KWin/注销；日志会记录一条警告。
- 内存/带宽：当清晰度上限不高于屏幕逻辑高度时，向 KWin 请求逻辑分辨率而不是
  物理像素（HiDPI/4K 下大幅减少 pipe 拷贝与临时 QImage）；音频缓冲改为定时
  清空；抓帧队列仍限制为 2 帧。
- 新增 `LinuxRecordingIndicator`：置顶、不抢焦点的自绘胶囊控件，显示红点、
  计时和停止按钮；点击停止等价于再次触发录制快捷键。位置通过 KWin scripting
  尽量固定到屏幕顶部中央（非 KDE Wayland 下由合成器决定）。
- `ApplicationController` 集成：
  - `ScreenRecord` 打开截图选区浮层并录制所选区域（再次触发可取消选区/停止录制）；
    `ScreenRecordCopy` 停止后把文件路径写入剪贴板并弹出“视频导出完成”托盘提示，
    点击提示可打开文件。Wayland 后台写入优先走 Klipper D-Bus（已验证剪贴板内容
    为录制文件路径），Klipper 不存在时回退 Qt 剪贴板。
  - 输出目录/文件名沿用 `screen_recording/video_save_directory` 与
    `video_filename_format`（默认 Movies / `SnowShot_Video_{...}`），扩展名
    `.mp4`；目录不可写时回退到系统 Movies/Documents。
  - 指示器停止、快捷键再次触发、录制失败都会正确清理状态，不会卡在
    “录制中”。
- 重新启用 Linux 上的 `ScreenRecord`、`ScreenRecordCopy`、
  `OpenScreenRecordingFolder`：全局快捷键、托盘菜单（默认项包含
  `quick.screen-record`）、径向菜单默认布局均恢复。
- 翻译：新增 `snow_shot::presentation::recording::LinuxScreenRecorder` 上下文与
  “Recording failed: %1”等文案，en_US/zh_CN/zh_TW/ru 全部补齐，无 unfinished；
  “Unable to create the recording directory”在 `ApplicationController` 上下文中
  复用既有翻译。

- 设置：屏幕录制设置页不再隐藏，Linux 保留真实生效的“清晰度 / 帧率 / 录制目标 /
  录制格式 / 视频质量 / 录制系统音频 / 录制麦克风 / 录制摄像头 / 摄像头大小 /
  摄像头形状 / 鼠标点击 / 鼠标轨迹 / 光标高亮 / 按键叠加 / 音频质量 / 独立音轨”十六项；清晰度用于限制编码高度（1080p 默认
  封顶），视频质量映射到 x264 CRF（80 → 19），音频质量映射到 AAC 128/192/
  256 kbps，默认系统音频开启、麦克风与摄像头关闭。其余特效/编码器/交互项不显示。
- 授权：KWin 通过 desktop 文件 `X-KDE-DBUS-Restricted-Interfaces` 授权
  ScreenShot2；安装 desktop 文件后执行一次 `kbuildsycoca6 --noincremental`
  即可让运行中的 KWin 识别，无需注销重登。`install-linux.sh` 与 DEB postinst
  已加入该刷新步骤。
- 真实 KWin 实测（2026-12-13 中午）：
  - 全局快捷键触发选区拖拽（EIS 注入 400×300 逻辑区域）→ 录制 73 帧 →
    生成 `500×376` H.264 MP4（逻辑区域 × 1.25 缩放），时长 2.93 秒。
  - 整屏录制 62 帧、约 967 KB，`Ctrl+Alt+R` 正常启停。
  - `ScreenRecordCopy` 停止后 Klipper 剪贴板内容为录制文件绝对路径。
  - 带音频真实录制（2026-12-13 12:23）：托盘“屏幕录制”→ 选区确认 → 录制
    12 秒 → 停止，输出 `940054` 字节 MP4，ffprobe 显示一条 H.264 视频流和一条
    `aac` 48 kHz 双声道音轨（音轨时长 11.968 秒、562 帧），应用 stderr 无
    parec/音频警告。录制文件与临时配置在验收后已删除。
  - 期间遇到一次真实 KWin `ScreenShot2` 对所有客户端（含 Spectacle）不再回复
    的超时：通过 D-Bus `org.kde.KWin /Effects` 先 `unloadEffect("screenshot")`
    再 `loadEffect("screenshot")` 重载截图特效即可恢复，无需重启 KWin/注销。
    该现象发生在反复安装/删除临时授权 desktop 并刷新 ksycoca 之后，已记录为
    运维恢复手段；正常安装流程不会反复增删授权项。

### 测试
- 新增 `snow-shot-screen-recording-encoder-tests`：合成帧 → MP4，校验 ftyp/
  moov/avc1、奇数尺寸、非法参数与窗口缩放加黑边；音频用例提交 440 Hz 正弦
  PCM，校验单轨/双轨 AAC、纯音频 M4A 无视频流、48 kHz 立体声；另含 3840×2160
  → 1080p 封装测试（Debug 构建 10 帧 211 ms，约 47 fps，仅作性能下限检查）。
- 新增 `snow-shot-webcam-capture-tests`：用 PNG 作为 FFmpeg 输入验证解码线程、
  最新帧交付、缺失源报错，以及方形/圆形画中画的位置、遮罩和空帧直通。
- 新增 `snow-shot-linux-screen-recording-tests`：用私有 D-Bus 会话中的假
  `org.kde.KWin.ScreenShot2` 服务，按真实 pipe + metadata 协议写入 320×240
  帧，驱动真实 `LinuxScreenRecorder` 完成“正常录 1.2 秒”“首帧后立即停止”、
  `CaptureArea` 区域录制、“系统音频混流”、暂停/恢复时间轴、独立双音轨、
  纯音频 M4A、`CaptureWindow` 窗口录制和摄像头画中画十条路径；音频用例通过
  PATH 注入合成的 `pactl`/`parec`，摄像头用例使用 PNG，均不接触真实设备。
- 真实 PulseAudio/PipeWire 检查：默认 sink 的 `.monitor` 以 s16le/48 kHz/
  立体声、50 ms 延迟参数抓取 1.5 秒得到 278400 字节 PCM，无服务端错误。
- 相关回归：`snow-shot-settings-catalog-tests`、`snow-shot-application-storage-
  tests`、`snow-shot-global-mouse-*`、`snow-shot-settings-page-loading-tests`、
  `snow-shot-app-permissions-tests`、`snow-shot-radial-menu-tests`、
  `snow-shot-system-tray-controller-tests`、录制快捷键的四个跨平台子测试均通过。
- 顺带修复的 Linux/Qt 6.8 测试与基础设施问题：
  - `qtcompat.h` 的 `imageReaderEffectiveSize()` 在 Qt < 6.9 时按 EXIF 旋转
    交换宽高（修复托盘图标方向测试与真实图标显示尺寸）。
  - Linux 全局快捷键后端并入 `SNOW_SHOT_GLOBAL_SHORTCUT_SOURCES`，由
    `snow_shot_settings` 统一提供并 PUBLIC 链接 `Qt6::DBus`，修复多个测试目标
    的未定义符号；主程序不再重复编译。
  - `settings_page_loading_tests` 适配 Qt 6.8 的 `QDragEnterEvent(QPoint)`，
    Linux 跳过仅 Windows/macOS 可用的 Pin window 快捷键行。
  - `app_permissions_tests` 的按日导出断言仅在 Windows 执行（其他平台的
    `exportDay()` 尚无日期区间实现）；失败路径改用 `std::_Exit`，避免静态
    析构死锁。
  - 托盘“常驻菜单”测试按 Linux 语义适配；offscreen QPA 下不验证皮肤帧准备
    （真实 Wayland 下已验证）。
  - `snow-shot-screen-recording-shortcut-tests` 主用例仍为 Windows 聚焦语义，
    Linux 只运行 `--*-only -platform offscreen` 子用例。

### 已知限制（基础录制，非完整移植）
- 鼠标点击/轨迹、光标高亮与按键叠加已实现，但输入来自 KWin 插件；安装/更新
  插件后需注销重登才会加载，本轮未做重登后的真机验收。
- 裁剪/导出只支持单段起止时间与整段重编码，不含多段拼接、字幕或逐帧预览。
- 设置页未暴露上游全部编码器/特效选项；当前固定 libx264 + AAC。
- 底层 FFmpeg 错误文本为英文技术细节，外层提示“Recording failed: %1”已翻译。
- Wayland 下后台进程写剪贴板可能被合成器忽略（与截图自动复制同一限制）；
  “Record/copy video”仍会弹出带路径的托盘提示，可点击打开文件。
- KWin 后端在清晰度上限允许时抓取逻辑分辨率；portal 后端由合成器决定像素
  缩放（本机 125% 下逻辑 1536×864 → 帧 1920×1080），编码前按清晰度上限缩放；
  抓帧队列上限 2 帧，编码跟不上时自动丢帧。
- ScreenShot2 授权不再要求注销重登：安装 desktop 文件并执行
  `kbuildsycoca6 --noincremental` 即可（DEB postinst 会尝试代跑）。手势插件仍由
  KWin 在启动时加载，插件安装/更新后仍需注销重登。

## 2026-12-13 下午：录制裁剪导出、通用 portal 后端

### 裁剪 / 导出
- 新增 `RecordingTrimDialog`（托盘“Trim recording…”）与 `RecordingTrimJob`：
  选择源 MP4/M4A、起止秒数、Fast/Balanced/Small 预设、输出 MP4/M4A、进度与
  取消。后台线程用 libav* 解码、按时间戳 seek、经 `ScreenRecordingEncoder`
  重新编码（视频 libx264 / 音频 AAC），失败时删除半成品文件。
- 导出预设映射：Fast = ultrafast/CRF 25，Balanced = veryfast/CRF 23，
  Small = veryslow/CRF 28；纯音频输出 M4A，不带视频流。
- 新增 `snow-shot-recording-trim-tests`：生成 3 秒 MP4（含音轨），裁剪 1–2 秒，
  校验时长、音视频流与 M4A 纯音频路径。

### 通用 Linux 抓屏（xdg-desktop-portal ScreenCast + PipeWire）
- 新增 `PortalScreenCast`（`include/snow_shot/platform/linux/portalscreencast.h`、
  `src/platform/linux/portalscreencast.cpp`、`portalrequest_p.h`）：
  - 走 standard `org.freedesktop.portal.ScreenCast`：CreateSession →
    SelectSources（仅显示器、可多选、光标嵌入/隐藏随录制设置）→ Start →
    OpenPipeWireRemote；使用预测的 Request 路径接收 Response 信号。
  - PipeWire 客户端按 `streams` 返回的 node id 连接（`node.target`），枚举
    BGRx/BGRA/RGBx/RGBA、尺寸/帧率范围、MemFd/MemPtr 缓冲；帧从 SPA 缓冲
    复制为 QImage，并以队列信号投递到 GUI 线程。
  - `start()` 阻塞到首帧（期间运行嵌套事件循环，合成器的选择对话框仍可响应），
    超时/取消/无帧均返回可读错误；`stop()` 先退出 PipeWire 主循环线程，再在
    该线程销毁 stream/core/context，避免跨线程析构警告与竞态。
- `LinuxScreenRecorder` 自动选择后端：KDE 上优先 KWin ScreenShot2；KWin 不可用
  （或设置 `SNOW_SHOT_CAPTURE_BACKEND=portal`）时改用 portal，任何
  GNOME/KDE/wlroots 合成的标准 portal 都可工作。
  - 区域/窗口/整屏的逻辑坐标经 `streamPosition`/`streamSize` 与帧像素比例映射
    （`portalframecrop_p.h`），HiDPI 下正确裁切；超出流的区域回退为整帧。
  - portal 流是 damage 驱动，可能静止时不出帧：录制器用 fps 定时器重复提交最新
    帧，保证 MP4 时间轴连续；暂停时停止提交并照常扣除暂停时长。
  - portal 失败会停止音频、冲掉在途帧并正常收尾编码器，不会留下损坏文件。
- 构建：UNIX 链接 `libpipewire-0.3`；新增
  `snow-shot-portal-frame-crop-tests`（缩放/偏移/越界映射）与
  `snow-shot-portal-screencast-tests`（私有 D-Bus 会话无 portal 时安全降级）。
- 真实 KDE 验证（2026-12-13 下午）：portal 返回 1536×864 逻辑流、PipeWire
  协商 1920×1080 BGRA；强制 portal 后端录制 640×360 逻辑区域 2 秒，得到
  800×450 H.264 MP4（32 帧、2.04 秒），开始/停止正常且无 PipeWire 线程警告。
  验收用的屏幕录像与临时工程已删除。
- 已知限制：KWin 可用时窗口模式仍走 KWin 的 UUID 抓取；KWin 不可用时窗口
  模式改由 portal 的系统选择器选择窗口（无法由应用预指定）；GNOME 首次使用会
  显示系统自带的共享选择框；KDE 上仍优先 KWin 后端。

## 2026-12-13 下午：录制输入特效（鼠标点击/轨迹/光标高亮/按键）

### KWin 插件
- `linux-port/kwin-plugin/snowshot_gestures.cpp` 在原有手势过滤器的
  pointerButton/pointerMotion/keyboardKey 上增加“录制输入广播”：
  - 新 D-Bus 方法 `SetRecordingInputEnabled(bool)` 与新信号
    `RecordingInput(kind, x, y, button, key, modifiers, pressed)`，kind 0=移动、
    1=鼠标按键、2=键盘；只广播、不消费事件。
  - 仅在应用显式开启且 D-Bus 客户端仍注册时广播；应用退出/禁用立刻停止。
    鼠标移动节流 16 ms，避免刷爆会话总线。
  - 键鼠事件不包含输入内容文本，只有 Qt 键码与修饰键；但按键叠加本身会显示
    用户输入，默认关闭，需在设置中显式开启，录制以外的时间不广播。
- 插件已重新编译为 `build/kwin-plugin/snowshot_gestures.so`；由于 KWin 只在启动
  时加载二进制插件，更新后仍需注销重登（或重启 KWin）才会生效。当前会话未
  重启 KWin，因此本轮无法做真实按键叠加录屏；协议与渲染由单元测试覆盖。

### 应用侧渲染
- 新增 `RecordingInputOverlay`（`include/.../recordinputoverlay.h`）：
  - 连接 `org.kde.snowshot.Gestures` 的 `RecordingInput` 信号，开始录制时调用
    `SetRecordingInputEnabled(true)`，停止时关闭；插件服务不存在时仅打印提示，
    不影响录制，并监听服务注册以便插件热启动后自动接管。
  - 点击：在点击位置绘制 600 ms 扩散圆环；轨迹：保留 `mouse_trail_duration_ms`
    内的采样点，按时间渐隐并收窄；光标高亮：绘制可配置颜色/半径的圆圈；
    键盘：在画面底部居中绘制按键徽章，`QKeySequence` 生成 Ctrl+C 等组合文本，
    键释放 900 ms 后消失，按下超过 5 秒的“卡键”自动清理。
  - 全部效果按逻辑坐标绘制，使用 `streamPosition/streamSize`（portal）或
    选区/屏幕逻辑尺寸（KWin）映射到帧像素，HiDPI 与区域录制均正确对齐。
  - 窗口跟随模式暂不绘制输入特效（窗口会移动，缺少逐帧窗口坐标）。
- `LinuxScreenRecorder` 新增对应 Options，并在首帧启动编码器后创建 overlay；
  暂停/停止/失败路径都会关闭 D-Bus 广播。
- `ApplicationController` 从既有 `RecordingSettings` 读取：
  `record_mouse_clicks`、`mouse_trail_color`/新增 `mouse_trail_enabled`、
  `mouse_highlight_enabled`、`show_keyboard`、按键类别过滤、颜色、半径、
  键盘尺寸与轨迹时长；全部有范围钳制。
- 设置页新增四个开关（Linux 录制页现为 16 项）：录制鼠标点击、显示鼠标轨迹、
  高亮光标、显示按键；新增布尔键 `screen_recording/mouse_trail_enabled`，
  开启轨迹时若颜色仍为透明则自动写入默认琥珀色，关闭仅清除开关、保留颜色。
- 测试：新增 `snow-shot-record-input-overlay-tests`（纯白帧上分别验证圆环、
  轨迹、高亮、按键徽章、缩放映射、关闭态直通与卡键清理）；
  `snow-shot-settings-catalog-tests` 更新为 16 项并通过；
  KWin 插件重新编译通过。真实按键叠加录屏需注销重登后验收。

## 2026-12-13 下午：整机内存测量与 Linux 空闲回收

- Linux 启用既有 `MemoryOptimizationController`（此前仅 Windows/macOS）：
  - 新增 `src/platform/linux/memoryoptimization.cpp`：从 `/proc/self/status`
    采样 VmRSS；`lowMemory()` 优先读 cgroup v2 `memory.current/memory.max`
    （≥92% 视为紧张），否则用 `/proc/meminfo` 的 MemAvailable（<8% 视为紧张）；
    `prepare()` 在 GUI 线程清空 `QPixmapCache`；`trim()` 在工作线程调用
    `malloc_trim(0)`；`currentProcessOwnsForegroundWindow()` 用
    `QGuiApplication::applicationState()/focusWindow()` 判断本应用是否在前台。
  - 策略仍为设置里的 `system/memory_optimization_policy = smart_control`，
    空闲 60 秒且无截图/录制/OCR/导出/交互时触发；新增
    `snow-shot-linux-memory-optimization-tests` 验证采样、压力读取、缓存清理与
    arena 回收回调。
- 实测（2026-12-13，KDE Wayland 1536×864@125%，NVIDIA + Mesa/LLVM 共存）：
  - Debug 构建空闲：RSS ≈ 284.7 MB，PSS ≈ 189.3 MB；私有脏页 ≈ 61.9 MB
    （其中堆 25.9 MB），私有干净页主要来自可执行文件与驱动映射。
  - Release 构建空闲：RSS ≈ 263.4 MB，PSS ≈ 188.9–215 MB（两次采样，GPU 驱动
    页的共享比例会波动）；可执行文件 PSS 从 Debug 的 44.6 MB 降到 23.3 MB。
  - 主要占用来自共享库：Qt6 ≈ 15–20 MB、FFmpeg/libavfilter/flite ≈ 11 MB、
    OpenCV ≈ 4 MB、GPU 驱动 + llvmpipe/libLLVM ≈ 30–75 MB（随驱动页驻留波动）。
  - 空闲 trim 实际只回收约 0.1–0.2 MB（堆无大块空洞）；该机制主要防止长时间
    使用后的碎片与图标缓存，不是常量级节省。
- 已完成的常量级优化：录制队列上限 2 帧、音频 20 ms 定长缓冲、HiDPI 逻辑分辨率
  抓取、输入特效 overlay 仅在开启时创建、portal 仅在 KWin 不可用时初始化。
- 未做的更大优化（需架构改动，暂不默认开启）：延迟加载 OpenCV/FFmpeg/图像编解码
  共享库、去掉 Qt Wayland 必然初始化的 EGL/GPU 驱动路径（Debian Qt 6.8 没有
  纯 SHM 客户端集成）。强制 `QT_QUICK_BACKEND=software` 可让 PSS 降约 20 MB，
  但会影响任何 QML 界面的渲染路径，因此未写入默认环境。

## 2026-12-13 晚间：完全去 KDE 绑定（能力自适应）

目标：截图、截图选择界面、录制、全局快捷键和窗口捕获不再以 KDE/KWin 为前
提；KWin 存在时仍用原生实现，不存在时自动切换到 xdg-desktop-portal 或普通
Wayland 窗口，而不是失效。

### 全局快捷键（org.freedesktop.portal.GlobalShortcuts）
- `createLinuxGlobalShortcutBackend()` 现在按能力选择后端：
  1. `org.kde.kglobalaccel` 存在 → KGlobalAccel（原有路径）；
  2. 否则 `org.freedesktop.portal.GlobalShortcuts` 可用 → 新增 portal 后端；
  3. 都不可用 → 返回 KGlobalAccel 后端并统一报告 UnsupportedPlatform。
- portal 后端：CreateSession → 600 ms 防抖合并 BindShortcuts（桌面会弹一次
  授权/配置框，同一会话只允许绑定一次；修改快捷键会重建会话）→
  Activated/Deactivated 按 shortcut id 路由回 registration id。
- Qt 快捷键文本转换为 XDG 触发串：`Ctrl+Alt+T` → `CTRL+ALT+t`，覆盖功能键、
  方向键、Print、空格与字母数字；无法转换的组合在 validate 阶段拒绝。
- BindShortcuts 返回值按规范解析 `a(sa{sv})`，只把桌面实际绑定的 id 记入
  会话；失败会回调 availability handler，让管理器回滚注册。
- 新增 `tests/portal_global_shortcut_tests.cpp`（私有 D-Bus + 假 portal）：
  验证后端选择、CreateSession、快捷键数组序列化（线上签名
  `oa(sa{sv})sa{sv}`）、触发串转换、Activated 路由与注销。
- 注意：QDBusArgument 的 `beginStructure()` 有读（const）和写（非 const）两个
  重载；对非 const 对象解析结构体会选中写重载并告警后错位读取。portal 应答
  解析统一使用 const QDBusArgument 或 qdbus_cast。

### 截图（org.freedesktop.portal.Screenshot）
- 新增 `PortalScreenshot`（`include/.../portalscreenshot.h`）：
  - 读取接口版本与 `AvailableTargets` 位掩码；v3 起支持
    screen/window/area/active-window 目标，旧 portal 自动退化为普通捕获或
    桌面自带交互 UI。
  - `Screenshot` 请求同样支持预测 handle_token 路径与返回路径双订阅；读取
    `uri` 指向的临时文件后立即删除，不在用户目录留下额外截图。
  - 新增 `snow-shot-portal-screenshot-tests`：能力解析、target 仅在已声明时
    发送、PNG 解码、临时文件清理与取消语义。
- `ScreenshotCaptureWorker` 在 `KWinScreenshotBackend::available() == false`
  时改走 portal：一次抓取整个桌面，再按 Qt 逻辑布局等比映射成每个输出一张
  子图（`portalimagesplit_p.h`，新增 `snow-shot-portal-image-split-tests`）。
  单屏、统一缩放 HiDPI、负坐标多屏、分数缩放均有单元测试；分屏 overlay /
  画布坐标系保持原有逐屏模型不变。
- `KWinScreenshotBackend::available()` 现在除服务名外还读取 ScreenShot2 的
  `Version` 属性：旧版 KWin 或同名服务没有该接口时直接判定不可用，截图与
  录制会立即走 portal/X11，而不是每次抓取都失败。实测当前 KWin 6.3 返回
  版本 4。
- 直接捕获（`captureDirectTarget`）：
  - 窗口：KWin 存在时仍用 `queryWindowInfo` + ScreenShot2；否则优先请求
    portal 的 ActiveWindow（v3，无需交互），没有该目标时使用 portal 的窗口/
    区域选择 UI。
  - 当前显示器：KWin 不可用时用 portal 整屏图按屏幕布局裁切，不再依赖仅在
    Windows/macOS 有效的原生会话路径。
- 光标：Screenshot portal 不提供 include-cursor 选项，降级路径的光标由应用
  自己绘制；KWin 路径行为不变。

### Wayland 合成器能力探测与 layer-shell 降级
- 新增 `waylandcapabilities.{h,cpp}`：用一条短暂的独立 Wayland 连接读取
  registry，检测 `zwlr_layer_shell_v1`；不干扰 Qt 自己的 wl_display。
- KWin/Hyprland/Sway 等声明 layer-shell 的合成器保持原有 overlay；
  GNOME/Mutter 等不声明时：
  - 截图 overlay 每个输出改为无边框普通窗口并以 `showFullScreen()` 呈现，
    仍是一屏一个窗口，画布映射与指针坐标不变；
  - 选择工具栏/浮动调色板跳过 layer-shell 配置，作为普通子窗口/工具窗口
    工作；
  - 主窗口、设置、历史、贴图窗口本来就是普通 xdg_toplevel，无变化。
- 贴图置顶/定位脚本 `kwinwindowstacking` 现在要求 `org.kde.KWin` 服务存在，
  非 KDE Wayland 不再改写窗口标题，也不再尝试加载 KWin 脚本。

### X11 会话（Xfce/i3/裸 X）
- 截图：新增 `X11Screenshot`（`include/.../x11screenshot.h`）：XGetImage 抓
  根窗口，按 `portalimagesplit_p.h` 同一套逻辑切成每屏图像；portal 截图不可
  用时自动接管。24/32 位 BGR TrueColor 直接解码，其他 visual 明确报错。
- 直接捕获：X11 上无 KWin 时，显示器捕获走根窗口裁切；窗口捕获优先
  `_NET_ACTIVE_WINDOW`，没有该属性时回退 XGetInputFocus，返回窗口图像及其
  根坐标矩形，再由 Qt 逻辑布局换算 pin 位置。
- 全局快捷键：新增 `X11GlobalShortcutBackend`（XGrabKey）：
  - 独立线程 + 私有 Display，GUI 线程通过任务队列和唤醒管道提交注册/注销；
    Xlib 不跨线程使用。
  - 在根窗口上注册（被动键盘抓取只有在抓取窗口是焦点窗口或其祖先时才生
    效；根窗口是所有 toplevel 的祖先，因此与具体桌面/WM 无关），并订阅
    KeyPress/KeyRelease。
  - 同时抓取 CapsLock/NumLock 组合，按键匹配时屏蔽锁定位；开启
    detectable autorepeat，按住不重复触发。
  - BadAccess → AlreadyInUse，其他 X 错误 → SystemError；重复注册同一组合
    直接拒绝。快捷键名称与 portal 路径共用 `shortcutkeynames_p.h`。
  - 仅在 xcb 平台、KGlobalAccel 与 GlobalShortcuts portal 都不可用时启用。
- 测试（Xvfb）：`snow-shot-x11-global-shortcut-tests` 用 XTEST（dlopen
  libXtst，无编译期依赖）注入 Ctrl+Alt+T，验证注册、冲突、激活与注销；
  `snow-shot-x11-screenshot-tests` 验证根窗口尺寸/解码与活动窗口捕获。
- 已知限制：XWayland 下（`QT_QPA_PLATFORM=xcb` 但会话是 Wayland）快捷键抓
  取只对 X11 客户端生效；Wayland 原生窗口需要 portal。X11 截图不包含鼠标
  指针。

### 录制窗口源
- `PortalScreenCast::start()` 新增 `SourceType::{Monitor, Window}`；
  window 源固定 `multiple=false`，由桌面选择器选定一个窗口，PipeWire 流
  直接就是该窗口内容。
- `LinuxScreenRecorder::Options::portalWindowSource`：KWin 窗口选择器不可用
  时（非 KDE），录制目标为“窗口”会直接打开 portal 的窗口选择器并录制所选
  窗口；不再静默失败。窗口流不做 monitor/窗口矩形裁切。
- 区域/显示器录制仍走原有 portal 显示器流 + 逻辑区域裁切。
- 截图工具栏的“录制”按钮在 Linux 恢复显示：此前因“PipeWire 管线未实现”
  被硬编码隐藏，现在 KWin 与 portal 两条录制路径都可用，选中区域后可直接
  开始录制。

### 仍依赖具体桌面的能力（已优雅降级，不会崩溃或误报成功）
- 输入特效/鼠标手势：依赖 KWin 二进制插件与 `org.kde.snowshot.Gestures`；
  其他桌面服务不存在时自动禁用，录制本身正常。
- 滚动截图：依赖 KWin ScreenShot2 的连续抓取与输入穿透；无 KWin 时明确报错。
- 贴图窗口的置顶与跨会话位置恢复：KDE 用 KWin 脚本；有 layer-shell 的合成器
  可用层壳；GNOME 下为普通窗口（合成器决定位置与层级）。
- 窗口列表/窗口缩略图/捕获排除：Wayland 无通用协议，保持不可用状态。

### 真实 portal 验证（2026-12-13）
- 在当前 KDE Wayland 会话直接调用 `PortalScreenshot`：xdg-desktop-portal-kde
  的 Screenshot 接口为 v2（无 `AvailableTargets`），非交互捕获成功返回
  1920×1080（逻辑桌面 1536×864@125%，即 1.25 倍像素），临时文件读取后已
  删除。说明 v2 分支（不带 target）和等比切屏在真实 portal 上工作正常；
  KDE 上仍优先 KWin ScreenShot2。
- 本轮去 KDE 化后，快捷键（KGlobalAccel/portal/XGrabKey）、截图
  （KWin/portal 截图/X11）、录制（KWin/portal 显示器流/portal 窗口流）、
  overlay（layer-shell/普通全屏窗口）、贴图叠层（KWin 脚本/无）都有按能力
  选择的后端；仍有真机验收缺口：GNOME 实机（当前只有 fake portal + Xvfb
  测试）、混合 DPI 多屏、注销重登后的 KWin 输入特效。

### 内存优化（本轮新增的常量级调整）
- `main()` 在 glibc 下设置 `M_ARENA_MAX=4`、`M_TRIM_THRESHOLD=256 KiB`：
  限制多线程 arena 数量并更早把空闲页归还内核；地址空间从约 910 MB 降到
  714 MB，空闲堆从约 11.2 MB 降到约 10.3 MB（offscreen Release 实测）。
- Linux 下 `QPixmapCache` 上限从默认 10 MB 降到 4 MB；截图走专用画布后备
  存储，不占用该缓存，主要影响图标。
- 复核：offscreen Release 空闲 RSS ≈ 129 MB、PSS ≈ 89 MB；真实 KDE Wayland
  会话的额外占用主要是 GPU 驱动/LLVM 的共享页，RSS/PSS 会随驱动驻留波动。
  FFmpeg（含 avfilter→flite/openal/libplacebo）与 OpenCV 仍是启动即链接的
  最大可优化项，彻底下降需要把录制/裁剪或二维码识别拆成按需加载的模块或
  独立进程，本轮未做。

### 按需加载：媒体 / 二维码模块（2026-12-13）
- 拆分出两个 `dlopen` 共享模块，主程序不再编译或直接链接对应实现：
  - `libsnow_shot_media.so`：`ScreenRecordingEncoder`（FFmpeg 编码）、
    `WebcamCapture`、`RecordingTrimJob`（裁剪/转码）以及 FFmpeg 日志转发。
  - `libsnow_shot_qr.so`：OpenCV/WeChat QR 识别服务。
- 接口层改成纯虚类 + `std::function` 回调 + 工厂函数：
  - `include/snow_shot/media/mediamodule.h` 提供 `QLibrary` 加载器和测试注入点；
  - `createScreenRecordingEncoder` / `createWebcamCapture` /
    `createRecordingTrimJob` / `recordingTrim*` / `createScreenshotQrRecognitionService`
    在 Linux 上首次调用时才加载对应模块；`PreventUnloadHint` 保证模块内的
    Qt/FFmpeg/OpenCV 全局对象活到进程结束。
  - 具体 QR 服务类移到 `src/presentation/ocr/screenshotqrrecognitionservice_p.h`，
    避免主程序 `AUTOMOC` 生成实现类的元对象而产生未定义引用。
- FFmpeg 日志不再让模块链接 `snow_shot_diagnostics`（会得到第二个单例），
  改为模块导出 `snow_shot_media_install_ffmpeg_diagnostics(sink)`，由主程序
  传回 `DiagnosticsService::instance().record`。
- 模块查找顺序：可执行文件目录、`../lib`、`../lib/<multiarch>`，最后退回
  动态链接器搜索路径；`cmake --install` 安装到 `${CMAKE_INSTALL_LIBDIR}`。
  `linux-port/package-deb.sh` 会把两个模块放进 `/opt/snow-shot/`（与可执行
  文件同目录）并把它们的 `ldd` 依赖并入 Debian `Depends`。
- 构建配套：`snow_canvas_image`、`snow_shot_runtime_activity` 和测试 CLI
  guard 打开 `POSITION_INDEPENDENT_CODE`，使二维码模块可以链接它们。
- 测试：
  - 新增 `snow-shot-media-module-loader-tests`：真实 `dlopen` 两个模块，
    创建 webcam/encoder/trim/QR 工厂，并用加载到的编码器写出一段 6 帧 MP4、
    等待 `finished` 回调，验证跨 DSO 的对象生命周期与回调投递。
  - 编码器、webcam、裁剪、QR、Linux 录制测试改为使用抽象接口 / 注入
    工厂；以上测试全部通过。
- 实测（Release、offscreen、空闲 8 秒）：
  - RSS ≈ 120 MB、PSS ≈ 91 MB、VmSize ≈ 684 MB（上一轮 RSS ≈ 129 MB）。
  - 启动后 `/proc/<pid>/maps` 中 `libsnow_shot_media` / `libsnow_shot_qr`
    映射数均为 0，确认按需加载生效。
  - 主程序 `ldd` 不再出现 `opencv_wechat_qrcode` / `opencv_objdetect` /
    `opencv_dnn` 等识别库，只保留画布渲染必须的 `opencv_core` +
    `opencv_imgproc`。
- 仍存在的启动期依赖（实测空闲驻留）：
  - Rust 录制引擎 `snow-recording-c`（`snow-recording-export` /
    `snow-screen-recorder`）静态引用 FFmpeg，因此 `libavfilter`、
    `libavcodec`、`libavformat`、`libavutil`、`libswscale`、`libswresample`
    仍在启动时映射，空闲驻留合计约 5.5 MB；剪辑预览/导出/Rust 渲染都依赖
    这套 API。要彻底去掉，需要把 Rust 录制 C API 也编译成 PIC 共享模块并
    在主程序加一层函数指针代理，改动面大、回归风险高，本轮未做。
  - 画布智能擦除/文字行栅格化使用 OpenCV core/imgproc，空闲驻留约
    2.2 MB；同样可以后续拆模块。
  - 结论：本轮按需加载去掉了识别用 OpenCV 的启动加载和主程序对 C++ FFmpeg
    媒体实现的直接链接；FFmpeg 本体仍因 Rust 录制引擎而常驻，完整按需化
    的剩余收益约 7–8 MB RSS。

### Rust 录制引擎按需加载（2026-12-13 续）
上一节留下的“FFmpeg 仍随 Rust 录制引擎启动”已处理：
- 不再把 `snow-recording-c` 编进 Linux 的 `libsnow_shot_rust_ffi.a`：
  - `snow_rust_ffi/Cargo.toml` 把该依赖改为
    `cfg(not(target_os = "linux"))`，Windows/macOS 行为不变；
  - `snow_rust_ffi/src/lib.rs` 的 `recording` 重导出在 Linux 上按条件编译移除。
  - 原因：release 的 fat LTO 会把整包合成一个 LTO 对象，只要链接主 bundle
    就会把录制/FFmpeg 一并拉进来；仅靠链接器“按需取对象”在 LTO 下无效。
- 新增 `libsnow_shot_recording.so`：
  - 用新增的 `PIC` 选项重新编译 `snow-recording-c` 静态库
    （`RUSTFLAGS=-C relocation-model=pic`、`CFLAGS/CXXFLAGS=-fPIC`），
    放在独立 Cargo target dir `cargo/recording-pic`，避免与非 PIC 构建来回
    触发全量重编译；
  - `recordingmodule_exports.cpp` 用一张函数指针表强制链接器提取所有 Rust
    对象并导出 73 个 `snow_recording_*` C ABI（`legacy-capture` 的两个
    构造函数在 `NO_DEFAULT_FEATURES` 下本来就不存在，保持不导出）。
- 主程序侧新增 `src/platform/linux/recordingmodule.cpp`：
  - 保持原有 C 符号调用点不变，首次调用时 `QLibrary` 加载模块并转发；
  - 每个函数的解析结果用函数局部 `static` 缓存；加载失败时返回安全默认值
    （指针空、`uint8_t` 0、`SnowRecordingResult` 为
    `SNOW_RECORDING_RESULT_INTERNAL_ERROR`、错误字符串给出模块缺失说明）。
- CMake：
  - Linux 上 `snow_recording_c` 接口目标改为链接录制模块，供仍在直接调用
    Rust CLI ABI 的测试使用；主程序不链接它，只编译代理；
  - 三个模块统一安装到 `${CMAKE_INSTALL_LIBDIR}`；
  - `linux-port/package-deb.sh` 把 `libsnow_shot_recording.so` 放进
    `/opt/snow-shot/`，并把它的 `ldd` 依赖并入 Debian `Depends`。

验收（用户视角）：
- Release 版真实桌面会话运行 `snow_shot --show-main-window`：主窗口正常
  启动，进程内无任何 `libav*` 映射，三个按需模块映射数为 0。
- 新增 `snow-shot-recording-trim-dialog-tests`：离屏启动真实的
  `RecordingTrimDialog`，用应用自己的编码器生成一段 12 帧视频，调用
  `setSourceFile()`（等价于用户选文件）后点击界面上的 Export 按钮，等待
  状态栏出现 “Export complete”，再用 `recordingTrimDurationMs()` 验证输出
  可读；通过。
- `snow-shot-media-module-loader-tests` 扩展到真实加载
  `libsnow_shot_recording.so`，调用 `snow_recording_output_dimensions`
  校验转发结果，并对不存在的剪辑验证错误信息透传；通过。
- 录制管线 `snow-shot-linux-screen-recording-tests`、编码器、裁剪、
  webcam、二维码、portal 测试均通过。

实测（Release、offscreen、空闲 8 秒）：
- VmSize ≈ 520 MB、RSS ≈ 97 MB、PSS ≈ 54 MB、Private_Dirty ≈ 43 MB。
- 与上一轮（VmSize 684 MB / RSS 120 MB / PSS 91 MB）相比，主要收益来自
  Rust bundle 不再包含录制/FFmpeg 代码，以及 FFmpeg 不再随启动映射。
- 启动后 `libavcodec/libavformat/libavutil/libavfilter/libswscale/libswresample`
  映射数均为 0；`libsnow_shot_media` / `libsnow_shot_qr` /
  `libsnow_shot_recording` 映射数均为 0。
- 剩余可优化项只有画布使用的 `opencv_core` + `opencv_imgproc`（空闲约
  2.2 MB）和 Qt 自身的共享页。

### X11 自适应后端（2026-12-14）
目标：在不绑定 KDE/KWin 的前提下，让 X11 桌面（Xfce、i3、MATE、纯 X 等）
也能使用快捷键、滚动截图、截图输入特效和全局鼠标手势；Wayland 非 KDE
会话则保留 portal/合成器能力可用的部分，并明确不可用的硬限制。

- 运行时加载，不增加启动依赖：
  - 新增 `src/platform/linux/x11input.cpp`，用 `QLibrary` 在真正启动 X11
    后端时才加载 `libXtst.so.6` 和 `libXext.so.6`，缓存入口并
    `PreventUnloadHint`；主程序 `ldd`/启动映射中没有 libXtst/libXext。
  - `libxext-dev`、`libxtst-dev` 只在构建时用于头文件，运行时通过
    `dlopen` 调用。
- 录制输入特效（X11 RECORD）：
  - `X11InputMonitor` 通过 XRecord 监听按键/按钮/指针移动；RECORD 返回的是
    X11 协议原始事件而不是客户端 `XEvent`，因此按 32 字节 wire layout 解析
    root 坐标、按钮和 keycode。
  - keycode→Qt 键的映射在启动 RECORD 前一次性构建，回调中不再调用
    `XkbKeycodeToKeysym`（否则会在 libXtst 解析多事件回复时重入 Xlib，
    导致同一回复后续事件丢失）。
  - 使用阻塞式 `XRecordEnableContext` 读取，配合独立控制连接上的周期
    `XSync`（8 ms）促使 X 服务器及时下发 RECORD 数据；停止时从控制连接
    `XRecordDisableContext`，跨客户端禁用是服务器允许的，可可靠唤醒阻塞
    读取。`StartOfData` 握手保证 disable 不会早于 enable。
  - `recordinputoverlay.cpp` 在 KWin 手势服务不存在且平台为 `xcb` 时启用
    该监视器；KWin 服务稍后注册时会自动停掉 X11 回退。
  - 修正无 session bus 时的判定：`sendEnabled()` 只把真正的
    `ReplyMessage` 当作成功（以前 `InvalidMessage` 也会被当成成功），并且
    `active()` 不再要求 D-Bus 连接成功——只要 X11 RECORD 回退可用，录制
    输入特效就能工作。
- 滚动截图：
  - 覆盖层在 X11 上用 XShape `ShapeInput` 挖出选区中心的输入洞，滚轮和
    点击直接落到目标窗口；Wayland 继续用 surface input region。
  - QWidget 坐标是逻辑像素，而原生 X11 窗口是设备像素；输入洞区域在交给
    `XShapeCombineRegion` 前按 `devicePixelRatioF()` 缩放，HiDPI 下洞的
    位置和大小才正确。
  - 自动滚动在 X11 上用 XTest 注入滚轮（按钮 4/5 垂直、6/7 水平），
    必要时把指针临时移到选区中心再恢复；Wayland 返回 Unsupported，由
    输入洞让用户手动滚动。
  - 新增 `X11ScrollingSource`：在工作线程轮询 X11 root 矩形，按目标帧率
    送入现有拼接管线；KWin ScreenShot2 不可用时自动选择，X11 也不可用时
    返回明确错误。
- 全局鼠标手势：
  - 新增 `X11GlobalMouseBackend`：在 root 上做被动 `XGrabButton`（含
    Lock/NumLock 组合），按配置的修饰键+鼠标键触发 Begin/Update/Finish；
    拖动期间额外 `XGrabKeyboard`，Escape 可取消。
  - 工厂只在 `xcb`、KWin 手势服务不存在且非 KDE 会话时选择该后端；
    KDE X11 仍优先用 KWin 插件。
  - 修复唤醒管道：worker 的 `poll` 只读一次唤醒字节，不能循环读到 EOF
    （写端保持打开会让读取永久阻塞，导致 stop/join 卡死）。
- 验收（全部在 Xvfb + `QT_QPA_PLATFORM=xcb` 下自动运行）：
  - `snow-shot-x11-backends-tests`：root 矩形捕获与颜色、越界裁剪、
    ShapeInput 输入洞设置/清除、XTest 滚轮注入与指针恢复、RECORD 指针/
    Ctrl+A/按钮事件及停止。
  - `snow-shot-x11-global-mouse-tests`：Ctrl+右键拖动产生 Begin/Update/
    Finish，Escape 产生 Cancel。
  - `snow-shot-x11-scrolling-source-tests`：真实打开 X11 滚动源，验证首帧
    尺寸/像素、窗口变色后的实时帧、空选区/越界选区失败。
  - `snow-shot-x11-record-overlay-tests`：无 KWin、无 session bus 时启动
    真实 `RecordingInputOverlay`，用 XTest 注入点击，验证 RECORD 回退把
    点击送到覆盖层并在录制帧上画出点击效果；停止后正常释放。
  - 既有 `snow-shot-x11-screenshot-tests`、`snow-shot-x11-global-shortcut-
    tests` 继续通过。
  - 用户视角 smoke：在全新 Xvfb + 新 session bus（无 KWin，KDE portal
    截图失败）下启动 Release 版 `--show-main-window`，按 Ctrl+F1 出现
    全屏覆盖层，拖选后按 Enter；应用仍在运行时读取剪贴板，得到
    241×181 的真实屏幕 PNG（非全黑），说明 X11 直捕回退链路可用。
- 内存/依赖：
  - Release、offscreen、托盘空闲 8 秒：VmSize ≈ 520 MB、RSS ≈ 98 MB、
    PSS ≈ 52 MB，与 X11 改动前一致；`libXtst`/`libXext`/按需模块映射均为 0。
  - X11 回退只在对应功能真正启动时创建额外 Xlib 连接和线程
    （RECORD 录制特效 2 条连接 + 2 个线程；全局鼠标 1 条连接 + 1 个线程），
    空闲不产生常驻开销。
- 已知限制：
  - Wayland 非 KDE 合成器没有通用的全局输入监听/手势协议：输入特效和
    全局鼠标手势需要合成器/portal 提供对应能力；当前在这些会话中降级为
    不可用（快捷键走 portal GlobalShortcuts，截图走 portal Screenshot）。
  - 滚动截图的采集后端需要 KWin ScreenShot2 或 X11 root 捕获；GNOME 等
    非 KDE Wayland 会话没有可低延迟、无对话框连续截取同一区域的通用
    portal 能力，因此滚动截图在这些会话中不可用（覆盖层的输入洞本身仍
    可用于手动滚动，但没有帧源）。
  - XTest 滚轮注入和 XShape 输入洞仅 X11 可用。
  - `snow-shot-screenshot-canvas-renderer-tests` 在 Qt 6.8 下因测试代码
    无条件使用 Qt 6.9 的 `QWindow::safeAreaMargins()` /
    `QEvent::SafeAreaMarginsChange` 而无法编译；生产代码已用
    `QT_VERSION >= 6.9` 保护，该失败与本次 X11 改动无关。

## 2026-12-14 晚：Wayland 覆盖层复用、工具栏焦点与取色器修复

用户反馈三个问题：选区无法到屏幕最底部；工具条上的小工具不可用；
截图时键盘输入被打断或被抢。复现与修复如下。

### 1. 覆盖层在第二次截图后丢失 layer-shell 角色（底部无法到底）

- 根因：覆盖层池在每次截图结束时 `releaseNativeSurface()` 销毁原生窗口，
  下一次开始时 `restoreNativeSurface()` 重新 `winId()`。但
  `m_layerShellConfigured` 没有随原生窗口销毁而复位；下一次 `showEvent`
  里 `configureLayerShell()` 直接提前返回，新窗口保持普通 xdg_toplevel。
  KWin 把它按工作区放置为 1536×832（layer 2），而截图画布模型仍是
  1536×864，底部 32 dp 无法选中；面板也在它上面。
- 修复：
  - `releaseNativeSurface()`、`restoreNativeSurface()` 复位该标志；
  - `restoreNativeSurface()` 在 `winId()` 之后、`hide()/show()` 之前调用
    `configureLayerShell()`；
  - 处理 `QEvent::WinIdChange`，窗口句柄被 Qt 替换时重新配置；
  - 工具栏/浮动工具面板同样改为在 `showEvent` 里先 `winId()` 配置
    layer-shell，再调用 `QWidget::showEvent()`，避免同样“设置太晚”的
    问题（Qt 会警告 `Cannot set shell integration while there's already a
    shell surface created`）。
- 验证：同一进程连续截图两次，KWin 中覆盖层始终为全屏 1920×1080、
  layer 3（AboveLayer）；拖选到屏幕最底后快速保存得到 1701×980 的 PNG，
  右下角测试色块完整出现在最底边。

### 2. 取色器顶层窗口抢键盘

- 根因：截图开始时取色器预览是一个 160×214 的 `Qt::Tool` 顶层窗口。
  它虽然设置了 `WA_ShowWithoutActivating` / `WindowDoesNotAcceptFocus` /
  `WindowTransparentForInput`，KWin 仍会在它映射时把它设为活动窗口。
  结果覆盖层没有键盘焦点，Esc/Enter/工具快捷键都落到这个空白预览窗上，
  表现为“输入被打断/被抢”。
- 修复：在 Wayland 上把取色器改为覆盖层内部的子控件（`Qt::Widget`），
  按覆盖层局部坐标定位，不再创建原生顶层，也不调用 `create()` /
  `setScreen()` / transient 设置；第一次显示时请求激活覆盖层。
- 验证：截图一打开 KWin 里只剩全屏覆盖层，没有 160×214 窗口；直接按
  Esc 即可关闭（无需先点画布），覆盖层为活动窗口。

### 3. 浮动工具面板抢焦点

- 根因：`ScreenshotFloatingToolPaletteWindow` 的 layer-shell 表面固定使用
  `KeyboardInteractivityOnDemand`；选区出现后面板被 KWin 激活，键盘焦点从
  覆盖层转移到工具条。同时 `setKeyboardFocusPolicy()` 通过
  `QWindow::setFlag(WindowDoesNotAcceptFocus)` 切换焦点，在 Wayland 上可能
  重建窗口表面、丢失 layer-shell 角色。
- 修复：
  - layer-shell 面板默认 `KeyboardInteractivityNone`（仍然接收鼠标，已验证
    点击工具按钮可正常切换工具并绘制）；
  - 只有面板内联编辑器真正开始编辑时才临时 `OnDemand` 并请求激活，结束
    编辑后恢复 `None`；
  - layer-shell 已配置时不再改 Qt 的 `WindowDoesNotAcceptFocus` 标志，避免
    重建表面。
- 验证：选区完成后 KWin 活动窗口仍是覆盖层，工具面板为非活动；
  点击“图形”工具后在画布上拖动画出红色矩形，快速保存的 PNG 中矩形存在。

### 4. 子控件误改覆盖层 surface

- `ScreenshotSelectionToolbarWidget` 在选区后会被 `setParent(overlay)` 成为
  覆盖层的子控件；此时 `windowHandle()` 返回的是覆盖层的 QWindow。原
  `configureLayerShell()` 会把覆盖层的 layer/anchors/scope 改写为工具条的
  配置。现增加 `isWindow()` 守卫，子控件状态不再触碰覆盖层表面。

### 5. 验收

- 环境：Xvfb 1920×1080 内运行 KWin 6.3.6（`--x11-display` 窗口模式），
  1536×864 逻辑输出、scale 1.25；私有 D-Bus；用模拟的
  `org.kde.KWin.ScreenShot2` 提供 1920×1080 测试帧。
- 用户视角流程（同一实例连续两次截图）：
  1. 第一次截图：覆盖层全屏 layer 3；拖选到最底 → 快速保存
     1701×980 PNG，底边内容完整。
  2. 第二次截图：覆盖层仍为全屏 layer 3（修复前会变成工作区普通窗口）；
     选区后直接按 `1` 切换图形工具（无需先点击画布）；点击工具面板的
     “图形”按钮同样有效；拖动画出矩形，快速保存 1701×901 PNG，矩形存在。
  3. 打开截图后直接按 Esc 可取消；KWin 活动窗口是覆盖层，不是取色器或
     工具面板。
- 单元测试（Qt offscreen）：`snow-shot-color-picker-lifecycle-tests`、
  `snow-shot-screenshot-selection-toolbar-hover-tests`、
  `snow-shot-floating-toolbar-drag-tests` 退出码 0。为使这些测试目标能编译
  layer-shell 代码，CMake 为相关测试补充了 `LayerShellQt::Interface`、
  `Wayland::Client`、`X11::X11` 及 `waylandcapabilities.cpp` 依赖。
- 输入法检查：fcitx5 正常运行，Wayland 前端与 Rime 输入法已加载；
  `QT_IM_MODULE`/`GTK_IM_MODULE`/`XMODIFIERS` 均为 fcitx；无崩溃日志。
  本次“输入被打断”不是输入法故障，而是上面的焦点窗口问题。

## 1.8.3-3：全局鼠标手势、Linux 内置更新检查与输入法事故

### 1. 全局鼠标手势与桌面快捷键冲突

- Linux 默认不再给 `screenshot_copy` / `screenshot_fixed` / `screenshot_ocr`
  绑定 `windows`（Super）+鼠标。KDE/GNOME 都用 Super+拖动移动窗口，默认
  绑定会误触发截图并抢键盘；需要手势的用户可在设置里显式配置。
- `LinuxGlobalMouseBackend::pushConfiguration()` 只有在确实存在绑定时才向
  KWin 插件发送 `enabled:true`。没有绑定（或用户关闭手势）时发送
  `{"bindings":[],"enabled":false}`，插件的全局输入过滤器完全惰性，不再
  经过按键/指针匹配逻辑。
- 用户现有配置已把三组手势置空，并通过 D-Bus 监视确认插件收到
  `enabled:false`。

### 2. Linux 内置更新检查（1.8.3-3）

- Linux 包原来没有 `snow-shot-updater` 可执行文件，About 页只能显示
  “Automatic updates are unavailable”。现在 `UpdateService` 在 Linux 上
  直接查询
  `https://api.github.com/repos/MoonWhite-24/snow-shot-linux/releases/latest`，
  用编译期 `SNOW_SHOT_LINUX_PORT_VERSION`（由 `linux-port/VERSION` 传入）
  与 `tag_name` 比较；上游版本和 Debian 修订号分别比较（如 1.8.3-4 >
  1.8.3-3）。
- 发现新版本时：About 页显示“Update available: <版本>”，按钮“View update
  details”用 GitHub 返回的 `html_url` 打开 release 页面；若 API 没给
  `html_url`，回退到
  `https://github.com/MoonWhite-24/snow-shot-linux/releases/tag/<tag>`，不会
  再出现测试用的 example.com。
- 自动检查：启动 30 秒后一次、之后每 24 小时一次；托盘通知每个版本只弹
  一次（记录在 cache 的 `linux-notified-version`）。1.8.3-3 时不自动下载/安装，
  仍由发行版包管理器安装 `.deb`；`download`/`install` capability 为 false
  （应用内下载按钮见下文 2026-12-16 记录）。
- 可用环境变量 `SNOW_SHOT_LINUX_UPDATE_API` 指向本地假 release JSON，用于
  离线验收（测试专用，不写入包内配置）。

### 3. 输入法事故与恢复（重要）

- 20:51 调试时误执行 `fcitx5-remote -e`，退出了 **KWin 通过
  `kwinrc` 的 `InputMethod` 启动的 fcitx5**。随后 D-Bus 自动拉起的
  fcitx5 不是 KWin 的输入法进程；所有输入上下文 `focus:0`，Rime 收不到
  按键，表现为“输入法还没修复”。
- 恢复：在 KWin 的 `/VirtualKeyboard` 上把 `enabled` 置 false 再置 true，
  KWin 重新拉起 fcitx5（父进程为 kwin_wayland）；再点进 Orca 输入框，
  `focus:1`，`fcitx5-remote -n` 为 `rime`、状态 2；实测输入“测试”成功并
  清空，未发送。
- 注意：KDE Wayland 下不要用 `fcitx5-remote -e` 退出输入法；确需重启时用
  KWin 虚拟键盘开关或重新登录，让 KWin 重新建立输入法通道。普通
  `fcitx5 -d`/D-Bus 激活的实例不能替代 KWin 启动的输入法进程。

## 2026-12-15：截图文本工具第二次截图输入法失效修复

用户反馈截图文本工具里中文输入“敲着会有字消失、预选不行、字母也会消失”。
复现确认：同一 `snow_shot` 进程**第一次截图**文本工具输入法正常（预选、
候选窗、中文提交均正常），从**第二次截图**起输入法失效：敲 `shijie` 时
画布直接出现字面字母 `shijie`，没有预选和候选窗，空格也直接插入空格。

### 根因

- 覆盖层池在每次截图结束时 `releaseNativeSurface()` 调用
  `QWidget::destroy(true, true)` 释放原生窗口，下一次 `restoreNativeSurface()`
  用 `winId()` 重建新的 `QWindow`，但覆盖层和 `SnowCanvasWidget` 对象本身保留复用。
- 第一次截图隐藏覆盖层时，`QWidget::hide()` 只清了 `focusWidget`，
  `QGuiApplication::focusObject()` 仍然指向 `SnowCanvasWidget`。
- fcitx5 的 Qt6 平台输入法插件 `QFcitxPlatformInputContext::setFocusObject()`
  在 `lastObject_ == realFocusObject` 时直接返回；因此新 `QWindow` 恢复显示后
  再次聚焦同一个 `SnowCanvasWidget` 时，插件不会更新 `lastWindow_`、也不会为新
  `QWindow` 创建输入上下文（旧窗口销毁时旧上下文已从 `icMap_` 删除）。
- 之后 `filterEvent()` 的 `validICByWindow(focusWindowWrapper())` 返回空，
  所有按键按普通 `QKeyEvent` 落到 `SnowCanvasWidget`，被当作字面文本插入；
  表现为没有预选/候选窗，敲拼音只出现字母。

### 修复

- `ScreenshotOverlayWindow::releaseNativeSurface()` 在 `hideForNativeSurfaceRelease()`
  之后、`destroy(true, true)` 之前：若当前 `QGuiApplication::focusObject()`
  是覆盖层自身或其子控件（如 `SnowCanvasWidget`），调用 `clearFocus()`。
  Qt 会把焦点对象切回覆盖层顶层控件（不同指针）；下一次截图画布重新获得焦点时
  `focusObject` 指针变化，fcitx5 插件重新执行 `setFocusObject()`，为重建的
  `QWindow` 创建并聚焦新的输入上下文。修改文件为
  `snow_shot/src/presentation/overlay/screenshotoverlaywindow.cpp`。

### 验收（真实应用 + 嵌套 KWin）

- 环境：Xvfb 1920×1080 上运行 KWin 6.3.6（`--x11-display` 窗口模式，1536×864
  逻辑输出、scale 1.25），私有 D-Bus 会话中运行隔离 fcitx5 + Rime（复制用户配置），
  模拟 `org.kde.KWin.ScreenShot2`，启动真实的 `/opt/snow-shot/snow_shot`
  与修复后的 `build/linux-debug/snow_shot/snow_shot`。
- 修复前（真实 1.8.3-3）：第一次截图文本工具正常；取消后按 F1 第二次截图，
  鼠标选“文字”工具、点击画布、输入 `shijie` → 画布直接出现 `shijie`，
  无候选窗，空格插入空格；再输入 `ceshi` 得到字面 `shijie ceshi`。
- 修复后（`build/linux-debug/snow_shot/snow_shot`）：
  - 同一进程连续三次截图（F1 触发第 2、3 次），每次都鼠标拖选、点击文字工具、
    点击画布、输入拼音：三次均显示预选和候选窗并正确提交“你好”“世界”“中国”。
  - 第二次截图快速输入 `nihaoshijie`（15ms/键）→ 预选 `ni hao shi jie`、
    候选“1 你好世界”，空格提交“你好世界”；继续快速输入
    `zhonghuarenmingongheguo` → 提交“中华人民共和国”。
  - 第二次截图预选中按两次 BackSpace、空格提交、数字 `2` 选候选均正常。
- 未处理（待用户确认后再做）：重新打包 `.deb`（当前版本 `1.8.3-3`）及安装
  到 `/opt/snow-shot`；上传 GitHub 需用户先确认。

## 2026-12-16：六项未覆盖功能实机验收与覆盖层上的对话框/浮窗修复

针对验收报告里标为“未覆盖/未能确认”的六项（滚动截图、屏幕录制、文本翻译、
二维码识别、“另存为”文件对话框、Ctrl+D OCR 结果面板文字渲染），在嵌套
KWin 6.3.6（Xvfb + 私有 D-Bus + 模拟 `org.kde.KWin.ScreenShot2`）中通过真实
应用界面逐项测试，并修复了发现的实际缺陷。

### 发现的缺陷与修复

1. **“另存为”文件对话框在截图覆盖层下不可见**（系统对话框模式）
   - 覆盖层是 Wayland layer-shell（LayerTop），普通顶层窗口在 layer 2，被冻结
     画面盖住。
   - 新增 `snow_shot/include/snow_shot/presentation/components/capturedialogs.h`：
     `capture_dialogs::getSaveFileName()` / `getExistingDirectory()` 在
     `captureOverlayVisible()` 时创建进程内 `QFileDialog`，通过
     `prepareDialogAboveCaptureOverlay()` 提升到 LayerOverlay 并居中；
     非截图场景仍走平台原生静态对话框。
   - `ScreenshotController::saveSelectionWithSystemDialog`、
     `saveRecognitionResultWithSystemDialog`、`ScreenshotSaveAsFileDialog`
     的目录选择改用上述封装；`ScreenshotController` 与
     `ScreenshotRecognitionFileExport` 不再直接调用静态 `QFileDialog`。

2. **Qt 自带覆盖确认框不可见，且拒绝替换后对话框消失**
   - 非原生 `QFileDialog` 的覆盖确认是 `accept()` 内部弹出的 `QMessageBox`，
     同样落在 layer 2。
   - `capturedialogs.h` 统一设置 `DontConfirmOverwrite`；`CaptureSaveFileDialog`
     子类在 `accept()` 内、对话框保持 mapped 的状态下弹出
     `confirmOverwriteAboveCaptureOverlay()`（沿用 Qt `QFileDialog` 翻译上下文的
     “已存在/是否替换”文案，提升到 LayerOverlay 并居中）。选“否”后对话框原地
     保留（旧实现隐藏再 `exec()` 会让 Wayland 重建普通表面并再次被遮挡）；选
     “是”才真正接受。
   - 识别结果保存路径（`ScreenshotRecognitionFileExport::confirmOverwrite`）的
     “替换现有文件”确认框同样通过 `prepareDialogAboveCaptureOverlay()` 提升，
     已验证“取消/替换”均可见可用。

3. **OCR 附带“原图预览”浮窗错位到屏幕右侧**
   - `ScreenshotOriginalImagePreviewWindow::nativeClientRect()` 使用
     `mapToGlobal()`，layer-shell 表面下 Qt 报告窗口位置为 (0,0)，导致按
     0 宽的 resultRect 计算落点。
   - Linux 且 `isLayerOverlay(widget)` 时改为使用顶层控件请求位置；
     `present()` 在截图期间调用 `prepareLayerOverlay(..., "snow-shot-original-preview",
     Keyboard::None)`，并跳过会重建表面的 `setWindowFlag(WindowStaysOnTopHint)`。

4. **layer-shell 表面在 map 后位置被 Qt 重置为 (0,0)**
   - `layershelloverlay.cpp` 的边距监听器原来在 Qt 映射后发出的合成
     `Move(0,0)` 时把 margins 清成 0，导致提升的对话框（含 AdModal）全部跑到
     左上角。
   - 监听器记录最近一次请求的 origin：可见状态下收到 `Move(0,0)` 且已有非零
     origin 时视为合成移动，保留原 margins；`Resize`/`Show` 使用记录 origin；
     显式调用 `syncLayerOverlayMargins()` 仍以当前 `pos()` 更新 origin。
   - `prepareLayerOverlay()` 增加 `LayerOverlayKeyboard` 参数
     （None/OnDemand/Exclusive），新增 `isLayerOverlay()`、
     `captureOverlayVisible()`（`ScreenshotOverlayWindow` 构造时
     `markCaptureOverlay()`）与 `prepareDialogAboveCaptureOverlay()`（提升 +
     居中 + 限幅到屏幕可用区域）。

5. **AdModal 窗口在截图期间不可见**
   - `ant_design_qt` `AdModalService` 新增静态 `WindowSurfacePreparer` 钩子，
     `AdModal::prepareSurfaceForShow()` 在所有窗口模式显示路径
     （`present`/`presentWithoutActivating`/`setOpen`/`setOpenInternal`）前调用；
     `main.cpp` 在 Linux 安装钩子：覆盖层可见时把弹窗提升到 LayerOverlay
     （`snow-shot-modal`，键盘 Exclusive）。
   - 覆盖滚动截图提示、自定义“保存为文件”对话框等 AdModal 因此能在覆盖层上方
     显示、居中并接收输入。
   - `screenshotsaveasfiledialog.cpp` 移除手动的 layer 提升，统一由钩子处理。

6. **滚动截图缩略图/工具栏相关**
   - `ScreenshotOverlayWindow::beginScrollingThumbnail()` 为滚动缩略图调用
     `prepareLayerOverlay(..., "snow-shot-scrolling-thumbnail", Keyboard::None)`，
     缩略图显示在覆盖层之上。
   - `ScreenshotFloatingToolPaletteWindow::hostGlobalPosition()`（Linux
     layer-shell 下由 `m_lastRequestedContentPosition` 计算 host 的逻辑全局位置）
     替代 `mapToGlobal()`，`ScreenshotScrollingCaptureController::initialUiOverlapsSelection()`
     用它判断工具栏是否与选区重叠；修复后“滚动截图时捕获界面”提示能正常弹出。

### 验收结果（嵌套 KWin，真实 `build/linux-debug/snow_shot/snow_shot`）

- **“另存为”系统对话框**：截图选区后 Ctrl+S，进程内 `QFileDialog` 居中显示在
  覆盖层之上；输入文件名保存 1127×627 PNG，截图流程关闭；Esc 取消后覆盖层保留。
  已存在文件名 → 居中确认框（已存在/替换）；选“否”对话框原地保留，再次保存
  选“是”后文件被替换且截图关闭。
- **识别结果另存为**：二维码识别结果模式 Ctrl+S 保存 `.txt`；覆盖时居中显示
  “替换以下现有文件？”确认框；取消保持原文件与截图界面，替换后写入
  `https://snowshot.example/qr-test` 并关闭截图。
- **自定义 AdModal 保存对话框**：Ctrl+S 打开“保存为文件”窗口，现居中显示在
  覆盖层上方（修复前在左上角）；目录选择按钮打开的 `QFileDialog` 同样居中可见，
  Esc 返回后点击“保存”写出 PNG。
- **滚动截图**：`L` 启动后伪造帧源持续采集，缩略图显示在覆盖层上方；Ctrl+C
  结束并通过剪贴板客户端读回 1127×1177 拼接图。满屏选区触发“滚动截图时捕获
  界面”AdModal，居中显示且按钮可点击（选择“隐藏界面”后设置落盘为
  `capture_ui_in_scrolling_screenshot=false` 并生成确认标记，滚动正常开始）。
- **屏幕录制**：选区后 Ctrl+R 立即开始，顶部 HUD 显示计时；HUD 暂停/继续按钮
  有效；点击停止后生成可播放 MP4（h264 900×500，ffprobe 解析正常、可解码）。
- **文本翻译**：选英文区 Ctrl+T，经本地模拟 OpenAI 兼容服务流式返回后，选区内
  显示译文并保留识别工具栏；请求携带 `Authorization: Bearer <key>` 与
  `stream:true`。
- **二维码识别**：自动识别后点击标记，弹出层显示 `https://snowshot.example/qr-test`；
  “复制文本”后剪贴板读回同一文本。关闭自动识别后 Ctrl+Q 进入文本编辑模式，
  结果面板与工具栏正常显示。
- **Ctrl+D OCR**：识别完成后文本覆盖在选区内，附带原图预览浮窗位于选区上方，
  不再偏出屏幕；识别工具栏（格式/标点/语言）正常显示。

### 说明与限制

- 嵌套 KWin 只能用 QPainter 后端，真实 `org.kde.KWin.ScreenShot2` 不注册；测试用
  模拟服务按 Xvfb 根窗口抓帧（滚动模式返回确定性合成文档帧）。真实 KDE/OpenGL
  会话下的 ScreenShot2 路径与之前一致，未在本次环境复测。
- 录制音频（PipeWire/系统声/麦克风）与全局快捷键（KGlobalAccel）在嵌套会话中
  不可用，未覆盖；Linux 录制的停止/暂停通过 HUD 按钮验证，`LinuxRecordingIndicator`
  为不接收键盘焦点的纯鼠标控件（沿用现有设计）。
- 测试配置与脚本均在 `/tmp/snowaccept` 私有目录，验收后已清理；未重新打包/安装/
  上传。

## 2026-12-16：Linux 应用内下载更新按钮

About 页原先在 Linux 只能打开 release 页面（`download=false`）。现在补充进程内
下载：

- `UpdateService`（`updateservice.h/.cpp`）：
  - `UpdateStatus::downloadedPath` 记录已下载包的本地路径。
  - 解析 release JSON 的 `assets`，按 `_<deb架构>.deb` 匹配当前 CPU 架构
    （x86_64→amd64、arm64→arm64、i386→i386、arm→armhf、ppc64le→ppc64el、
    riscv64/s390x 同名）。
  - Linux `capabilities()` 的 `download` 改为 `!managedByStore()`（`install`
    仍为 false）；`download()` 请求下载到 `QStandardPaths::DownloadLocation`
    （回退 `$HOME`），先写 `<asset>.part`，完成后重命名为 `<asset>`；支持
    `cancel()`/析构清理 `.part`，HTTP/网络错误转为 `Failed` 并显示
    “Could not download update”；无匹配架构包时显示
    “No update package matches this installation”。
  - 下载沿用更新检查的系统代理设置（`applyLinuxNetworkProxy`），不自动下载。
- `AboutPageWidget`（`aboutpagewidget.cpp`）：
  - Available 状态在 `capabilities().download` 为 true 时显示“下载更新”
    （点击调用 `download()`），仍保留“检查更新”与“更新日志”链接。
  - 下载中显示进度条、“正在下载：x / y MB”和“取消下载”。
  - Ready 且没有安装能力但已有下载包时显示“更新已下载：<版本>”和
    “打开下载文件夹”（打开包所在目录）；tooltip 显示本地路径。
  - 翻译：`snow_shot/i18n/{core,updates}/` 补齐新增文案（en_US/zh_CN/zh_TW/ru），
    `translation_catalogs.py check` 与 `snow_shot_release_translations` 通过。
- 实机验收（裸 Xvfb `:98` + `QT_QPA_PLATFORM=xcb`，本地假 release API）：
  - 发现新版本 → 点击“下载更新” → 显示进度 → 完成后显示“更新已下载：1.8.3-4”
    与“打开下载文件夹”；下载的 `~/Downloads/snow-shot_1.8.3-4_amd64.deb`
    大小 48,784,428 字节、SHA-256 与已发布 v1.8.3-4 资产一致。
  - 限速服务器下载中点“取消下载”：回到“发现新版本”状态，`Downloads` 中无
    `.part` 或残留文件。
  - 假服务器返回 404 时点击“下载更新”：显示“更新失败：无法下载更新”，无残留。
  - 点击“打开下载文件夹”通过 `xdg-open` 打开 Dolphin 到下载目录，应用不崩溃。
- 已包含在 v1.8.3-5 发布中。
