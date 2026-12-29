<!-- 描述：纯 Java + 原生 View/Canvas 写安卓 App，devkit v2.18 离线一条命令出签名 APK；要做安卓 App 或改 Java 界面时读 -->
# Java 安卓打包（devkit v2.18）

> 用纯 Java + 原生 View/Canvas 写安卓 App，一条命令出签名 APK。
> **不碰 Gradle / Android Studio / SDK Manager**，全离线。
> **首选 `01-源码/纯Java安卓模板/`**（v1.6，含 AI_RULES 铁律 + SVG 转 VectorDrawable + 一键脚本；离线包在 `02-文档/`）。
> **WebView 唯一例外**：只有「本地面板容器」工程能用（`app.conf` 里 `allowWebView=1`，装 `http://127.0.0.1:8080/`）。游戏类一律不许。参考现成工程 `01-源码/手机助手/`。
> **每个 APK 必装沉浸状态栏**：复制 `snippets/Immerse.java` 改包名 → 根布局底色取顶栏色 → `onCreate` 里 `setContentView` 之前 `Immerse.apply(this, root)`。不做的话 `check_rules.py` 报 R10 错误，顶栏也会被状态栏截掉一截。
> 本文档是旧 devkit 原脚本那条路，保留备用。工具链装在 `~/dk`（`/sdcard` noexec）。
> 旧的 `安卓开发文档/`（645MB）已于 2026-12-13 删除。

## 一次性安装

```bash
bash 自动化/java打包/装devkit.sh
```

装完 `~/dk`（54M）。它把 devkit 自带的 glibc 版 JDK 换成软链到 Termux 自带
`$PREFIX/lib/jvm/java-21-openjdk`（`pkg install openjdk-21` 装的），
因为 devkit 自带的 `jdk/00-glibc/bin/java` 在 Termux 下起不来（`grun` 缺 glibc 加载器）。

## 打包

```bash
bash ~/dk/scripts/build.sh <工程目录> <输出名>
# 产物：<工程目录>/out/<输出名>.apk（已签名，demo.keystore）
```

可选标记：
- `--skip-structure` 跳过结构检查（应急，日志留痕）
- `--skip-validate` 跳过资源表校验
- `--skip-check` 跳过 dex 自检

正常输出长这样（**必须看到「自检通过：N 个类已在 dex 中」和 `OK:` 两行**）：
```
结构检查：0 个错误，0 个提醒
校验通过：0 个表、0 个 id、0 处资源引用
自检通过：2 个类已在 dex 中，0 个 assets，0 个 .so
OK: /path/out/x.apk
```

## 工程结构（build.sh 认这个）

```
myproject/
├─ AndroidManifest.xml
├─ java/包路径/.../*.java       ← 源码，包名对应子目录
├─ res/                          ← values/strings.xml、mipmap-*/ic_launcher.png 等
└─ assets/                       ← 可选
```
参考现成工程：`~/dk/samples/java-game`（霓虹打砖块，纯 Canvas 手绘，180KB APK）、
`~/dk/samples/{logic-test,sensor-app,webview-app,farm-lua}`。

## 工具位置

| 工具 | 路径 |
|---|---|
| javac / java | `~/dk/jdk/jdk-21.0.13+9/bin/`（软链到 Termux JDK 21） |
| aapt2 | `~/dk/tools/aapt2`（arm64 静态，版本 2.19） |
| zipalign | `~/dk/tools/zipalign` |
| android.jar | `~/dk/libs/android.jar`（API 34，26M） |
| d8 | `~/dk/libs/d8.jar`（`java -cp ~/dk/libs/d8.jar com.android.tools.r8.D8`，8.6.2） |
| apksigner | `~/dk/libs/apksigner.jar`（`java -jar`，0.9） |
| 签名 | `~/dk/keys/demo.keystore`（固定 demo 签名，别删） |
| 可选库 | `~/dk/libs/optional/`（OkHttp / Okio / Gson） |

## 在 Debian 容器里打

容器里能直接用 devkit 自带的正版 JDK 21（Temurin），不用换软链：

```bash
R=$PREFIX/var/lib/proot-distro/containers/debian/rootfs
cp -r ~/dk $R/opt/dk
proot-distro login debian -- bash -c 'cd /opt/dk && bash scripts/build.sh /opt/w/工程名 输出名'
```
注意容器 PATH 串 Termux 的 `/usr/bin`，所以脚本里若调 `java` 要写全路径。

## 已知坑

1. **`/sdcard` noexec**：devkit 放 `/sdcard/MXY` 下直接跑会 `Permission denied`，必须先
   `cp -r` 到 `$HOME/`（脚本已处理）。
2. **`JAVA_HOME` 路径必须纯 ASCII**：devkit 的 `env.sh` 里明确写了中文目录会让 javac 报
   `InternalError: Error loading java.security file`。所以装到 `~/dk`，不要装到
   `~/文档/安卓工具`。
3. **`cp -r` 会丢执行位**（从 `/sdcard` 这个 fuse 挂载点复制）→ 装完必须 `chmod`，
   脚本已处理。
4. **Debian 源的 `android-sdk-build-tools` 是空壳**（只有 doc + 一个空软链），
   apt 里也没有 `aapt2`/`d8` 包。所以容器里也要用 devkit 的二进制，别去 apt 找。
5. 验签：
   ```bash
   java -jar ~/dk/libs/apksigner.jar verify --print-certs x.apk
   ~/dk/tools/aapt2 dump badging x.apk | head -6   # 看包名/版本/权限/图标
   ```

## 这套能干什么、不能干什么

- ✅ 纯 Java 逻辑 + 原生 View / Canvas / OpenGL ES 手绘界面，出独立 APK
- ✅ 手动建 View 层级（不写 XML 布局也能跑，代码里 `new LinearLayout`）
- ✅ 用 `res/` 放图、字符串、mipmap 图标，aapt2 编译进去
- ✅ 引第三方 jar 丢 `libs/optional/` 或工程自己的 `libs/`
- ❌ 不支持 Kotlin（没 kotlinc）、不支持 Jetpack Compose（要 Gradle + AGP）
- ❌ 没有 Gradle 依赖解析（不能 `implementation "..."`），第三方库得手动放 jar
- ⚠️ 别指望编辑器补全，写代码靠我 + 编译报错迭代

## 历史

2026-12-13 实测通过：`samples/java-game` 打出 `t1.apk`（180,702 字节，签名
SHA-256 `486d3129176b4a34cff8fe6dd3056960555c62e2b915bac8361cd3d7f6b169d4`，
包名 `com.demo.breakout`，minSdk 24 / target 34）。
