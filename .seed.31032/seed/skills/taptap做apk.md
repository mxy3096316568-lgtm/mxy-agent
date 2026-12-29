<!-- 描述：TapTap 链接 / 网页小游戏 → 独立 APK，一键脚本用法与踩坑；用户丢链接说「做成 apk」时读 -->
# TapTap 网页小游戏 → 独立 APK

用户丢一个 TapTap 链接说「做成 apk 能用」，照这个走。

## 一条命令

```bash
bash 自动化/taptap/一键.sh <appId 或 链接> [应用名] [--install] [--url 入口] [--cheat 脚本]
```

例：
```bash
bash 自动化/taptap/一键.sh 1083767 --install
bash 自动化/taptap/一键.sh https://lite.taptap.cn/game-detail/1083767
bash 自动化/taptap/一键.sh 1083767 砍竹子模拟器 --install
```

产物 `04-成品/<应用名>.apk`，源码留 `01-源码/<应用名>/`。

## 必须先判断：能不能做成 APK

TapTap 上的「小游戏」有三种，只有第一种能做：

| 类型 | 特征 | 能不能做 |
|---|---|---|
| **H5 网页游戏**（Vite/Cocos/Godot wasm） | index.html 里有 `<script type="module" src="./assets/index-xxxx.js">` | ✅ 能，本技能 |
| **SCE 引擎游戏**（urhox） | 资源在 `_sce_res/update/tapcode-sce.spark.xd.com/src/m_xxxx/`，.lua 文件头 `TNND` 加密 | ❌ 要重写 TapTap 客户端 |
| **原生 APK 游戏** | 有真实 APK 下载地址 | ❌ 不用套壳，直接下 APK |

判断方法：把整站抓下来后看 `index.html` 的 script 标签。有 `index-XXXX.js` 就是 H5。

## 前提：游戏必须在 TapTap 极速版里打开过

资源地址藏在 WebView 缓存里，没打开过就没有记录。
**WebView 缓存是轮换的**，打开别的游戏会把旧记录挤掉 —— 所以让用户在开完游戏后立刻跑。

## 分步（一键脚本会做，出问题时单独跑）

```bash
# 1. 找入口地址（缓存 -> 真实 URL）
python3 自动化/taptap/找地址.py 1083767
python3 自动化/taptap/找地址.py 1083767 --cache 03-临时/ttbuild/Cache_Data

# 2. 抓整站
python3 自动化/taptap/crawl.py 'https://ma-h5-al.tapimg.com/h/.../index.html' 03-临时/site

# 3. 套壳打包
bash 自动化/taptap/套壳.sh 03-临时/site 应用名 [包名] [.cheat.js 路径]
```

## 关键实现（改代码前必须知道）

- **不能用 `file://`**：Vite 的 `<script type="module">` 在 file:// 下会被 CORS 拒。
  壳里用假域名 `https://appassets.mxy.local/`，在 `shouldInterceptRequest` 从 assets 返回文件。
- **沉浸式**：`setDecorFitsSystemWindows(false)` + `WindowInsetsController`，
  **必须等 `setContentView` 之后才能调**（decorView 不存在时 `getInsetsController()` 直接 NPE 闪退）。
  onCreate 开头只做窗口属性，那个函数叫 `setupWindow()`。
- **javac 不认 lambda**：android.jar 的 LambdaMetafactory 解析会报 `cannot find symbol metafactory`，
  监听器一律写匿名内部类。
- **不能有位图**：`build_apk.sh` 会拦 .webp/.png，套壳.sh 已经带 `--no-rules`。
- 壳模板在 `自动化/taptap/壳模板/`（MainActivity.java / AndroidManifest.xml / ic_launcher.svg）。

## 作弊按钮

壳会读 `assets/www/.cheat.js`，存在就在右上角显示一个小按钮，每点一次 `evaluateJavascript` 跑一遍。

**按钮位置**：`topMargin=96dp`、`rightMargin=8dp`、字号 10sp。改之前先问用户要多高，别自己试。

`.cheat.js` 格式：
```js
//@label 竹节 +5000
(function(){ ... })();
```

要作弊得先有钩子。Vite 打包的代码变量名都被压缩了，得先注入一个全局引用：

```python
# 在游戏 js 里找 `x=new ClassName({...},...)` 这种唯一构造点，改成
# x=window.__mxy=new ClassName({...},...)
```

砍竹子模拟器的做法（可复用思路，具体名字每个游戏不同）：
- 找到游戏主类实例化那一行（`q=new hr({...a,seed:t,...},V,i,Jo)`），前面加 `q=window.__mxy=`。
- 货币变量是 `g.bank`；改完设 `g.dirty=true`，再直接改 `#money` 的 textContent 立刻刷新。
- **存档靠 `dirty` 触发**：`(q.autoSave>4||q.dirty&&q.autoSave>.85)&&$()`，所以必须置 dirty。

## 独立包会丢什么

`globalThis.tap` 是 TapTap 注入的 SDK，独立包里没有：
- **云存档失效**（`ka()` 返回 null，游戏会退回 localStorage）
- **全服排行榜失效**（显示「请在 TapTap 中查看」）

单机玩没问题。用户问起就这么答。

## 踩过的坑

| 现象 | 原因 |
|---|---|
| 一开就闪退 | `getInsetsController()` 在 setContentView 前调用，NPE |
| javac: cannot find symbol metafactory | 用了 lambda |
| 白屏 / module 不加载 | 用 file:// 加载 |
| 打出来是别的游戏 | 找地址.py 匹配失败时原来会兜底拿缓存最多的，**已改成直接报错** |
| 应用名变成「游戏砍竹子模拟器」 | 参数解析把名字当成 appId，**已修** |
| 缓存目录不存在 | Termux 读不了 /data/data，得先把 Cache_Data 拷到工作区，再用 --cache 指定 |

## 已知未做

- SCE 引擎游戏（urhox）套壳，暂判死路
- 云存档/排行榜本地替代
