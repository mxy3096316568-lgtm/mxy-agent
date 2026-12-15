<!-- 描述：proot-distro Debian 容器，能跑真 Linux 二进制（Godot/GUI/编译工具链全在里头）；要在 Termux 里跑 Linux 程序、做真渲染截图、跑 aapt/apksigner 时读 -->
# Debian 容器（proot-distro）

> 装于 2026-12-13。位置：`$PREFIX/var/lib/proot-distro/containers/debian/rootfs`
> 体积 1.7G。Debian 13 trixie / aarch64 / Debian gcc 14 / Python 3.13 / Node 20

## 怎么进去

```bash
proot-distro login debian                 # 交互
proot-distro login debian -- bash -c '命令'   # 单条执行（脚本里用这个）
```

## 关键点：PATH 会串

容器 PATH 末尾带 Termux 的 `.../usr/bin`，所以 `gcc`/`python3`/`curl` 会先命中 **Termux 的**版本。
要用容器自己的，写全路径：

| 要什么 | 写 |
|---|---|
| Debian Python | `/usr/bin/python3` |
| Debian gcc | `/usr/bin/gcc` |
| Debian curl | `/usr/bin/curl`（默认没装，`apt install curl`） |

## 共享目录

- `/sdcard/MXY` 容器里可读**可写**（实测 OK）
- `~` 不是同一个：容器 root 的 home 是 rootfs 里的 `/root`，要传文件直接用 `/sdcard/MXY`

## 已装的东西

| 类别 | 内容 |
|---|---|
| 图形 | Xvfb、xdotool、Mesa llvmpipe（OpenGL 4.5 软件渲染）、vulkan-tools |
| 编译 | gcc/g++ 14、make |
| 运行时 | Python 3.13 + pip、Node 20、Java（Termux 的） |
| 媒体 | ffmpeg 7.1、ImageMagick 7.1 |
| 工具 | git 2.47、xdotool |

Godot 4.8-stable 在容器里 `/opt/godot/godot`（128M，能跑）。

## 能干什么（实测过）

### 1. 跑 GUI 程序并截图

```bash
proot-distro login debian -- bash -c '
  export GODOT_SILENCE_ROOT_WARNING=1 LIBGL_ALWAYS_SOFTWARE=1
  xvfb-run -a -s "-screen 0 1280x720x24" 你的程序 --参数'
```

llvmpipe 软渲染，1280×720 一帧几十毫秒，**能出真画面**。截图在程序里 `get_viewport().get_texture().get_image().save_png()`。

### 2. 模拟鼠标/触屏操作

`xdotool` 可以注入真实的 X11 鼠标事件，配合 `emulate_touch_from_mouse=true` 就是触屏点击：

```bash
xdotool mousemove 200 600
xdotool mousedown 1
xdotool mousemove 200 570     # 拖动
xdotool mouseup 1
xdotool click --repeat 3 --delay 120 1
```

**⚠️ 坑**：Godot headless 模式下 viewport 尺寸是错的（1280×1280），触屏坐标全废。
要测触屏必须走 `xvfb-run` 真渲染那条路，`--headless` 只能测逻辑。

### 3. 编译 Linux 原生程序

Debian gcc 14，产出 **glibc aarch64 二进制**——Termux（bionic）跑不了，只能在容器里跑。

### 4. 跑官方 Linux 版二进制

Godot、以及其他只发 glibc arm64 包的程序，Termux 直接跑会 `Not found`（动态链接器路径不对），容器里正常。
之前 `./Godot_v4.8-stable_linux.arm64` 在 Termux 报 `sh: not found` 就是这个原因。

### 5. 装 Debian 软件

```bash
proot-distro login debian -- bash -c 'export DEBIAN_FRONTEND=noninteractive; apt-get install -y 包名'
```

apt 源里有：`aapt` / `apksigner` / `zipalign` / `android-sdk-build-tools` / `openjdk-21-jdk` / `gradle` /
`chromium` / `firefox-esr` / `qemu-user-static` / `wine64` / `redis` / `tesseract-ocr` …

**意味着**：Android APK 编译签名、无头浏览器爬虫、Windows 程序、OCR，都能在这台手机上原生跑。

## 落地：X11 程序 → MP4（实测通过）

`Xvfb` + 自绘 framebuffer + ffmpeg，全程在容器里跑通（640×480、900 帧、几十秒）：

```bash
./prog 900 raw.rgb            # 每帧 W*H*3 字节 rgb24，直接写文件
ffmpeg -y -loglevel error -f rawvideo -pix_fmt rgb24 -s 640x480 -r 60 -i raw.rgb \
       -c:v libx264 -pix_fmt yuv420p -crf 19 out.mp4
ffmpeg -y -loglevel error -ss 5 -i out.mp4 -frames:v 1 f5.png   # 抽帧检查
```

坑：
- 900 帧 640×480 的 raw 有 **829MB**，转完必须删
- 程序往 stdout 写 raw 再管道给 ffmpeg 会「Output file is empty」，**必须写文件**
- `ffmpeg ... 2>&1 | tail` 会吞进度，看不出问题

## 坑

| 坑 | 解法 |
|---|---|
| PATH 串到 Termux | 用全路径 `/usr/bin/xxx` |
| `--headless` 下 viewport 尺寸错 | 用 `xvfb-run` 真渲染 |
| 音频永远失败 | 正常，ALSA 找不到卡，自动退 dummy，不影响画面 |
| root 警告 | `export GODOT_SILENCE_ROOT_WARNING=1` |
| 内存吃紧 | 手机 11G 总，容器 + 渲染同时跑注意别 OOM |
