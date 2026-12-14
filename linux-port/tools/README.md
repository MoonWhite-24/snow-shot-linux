# EIS 输入注入工具（开发/自动化测试用）

KWin 6.3 在会话总线上暴露：

```
org.kde.KWin /org/kde/KWin/EIS/RemoteDesktop
  org.kde.KWin.EIS.RemoteDesktop.connectToEIS(int capabilities) -> (h fd, i cookie)
```

`capabilities`：1=键盘，2=指针，4=触摸。工具用 GDBus 取得 EIS fd，再通过
libei（发送端模式）注入绝对指针移动、按键与拖拽，用于 Wayland 下无法使用
物理输入时验证 Snow Shot 的选区、工具栏、对话框等 UI。

## 编译

libei 只需运行时库；头文件可从 Debian 的 `libei-dev` 包中解出（无需安装）：

```bash
cd /tmp && mkdir -p libei-dev && cd libei-dev
apt-get download libei-dev && dpkg-deb -x libei-dev_*.deb root

gcc -O2 -o eis_inject eis_inject.c \
    -I/tmp/libei-dev/root/usr/include \
    $(pkg-config --cflags --libs gio-2.0) \
    -L/usr/lib/x86_64-linux-gnu -l:libei.so.1
```

## 用法

```bash
./eis_inject move X Y                  # 绝对移动（逻辑坐标）
./eis_inject click X Y [BTN]           # 点击，BTN 默认 0x110（左键）
./eis_inject drag X1 Y1 X2 Y2          # 拖拽（左键）
./eis_inject key CODE                  # evdev 键码，例：1=Esc，28=Enter
./eis_inject keycombo 29 46            # 依次按下再逆序释放（Ctrl+C）
```

坐标为 KWin 逻辑坐标（125% 缩放下物理像素 = 逻辑 × 1.25）。

注意：这是测试工具，会真实操作当前桌面；不要在用户正在使用的会话里
随意点击未知区域。
