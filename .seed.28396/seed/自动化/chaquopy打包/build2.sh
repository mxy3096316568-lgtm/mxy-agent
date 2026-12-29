#!/bin/bash
# 离线打包：build.sh <工程目录> [输出名] [--skip-validate] [--skip-check]
set -euo pipefail

PROJ=""
NAME="app"
SKIP_VALIDATE=0
SKIP_CHECK=0
SKIP_STRUCT=0
for a in "$@"; do
  case "$a" in
    --skip-validate)  SKIP_VALIDATE=1 ;;
    --skip-check)     SKIP_CHECK=1 ;;
    --skip-structure) SKIP_STRUCT=1 ;;
    *) if [ -z "$PROJ" ]; then PROJ="$a"; else NAME="$a"; fi ;;
  esac
done
if [ -z "$PROJ" ]; then
  echo "用法: build.sh <工程目录> [输出名] [--skip-validate] [--skip-check] [--skip-structure]" >&2
  exit 2
fi
if [ ! -f "$PROJ/AndroidManifest.xml" ]; then
  echo "找不到 $PROJ/AndroidManifest.xml，传工程目录而不是文件名" >&2
  exit 2
fi

DEVKIT="/data/data/com.termux/files/home/dk"

# 可选引擎：工程根 engine.conf 写 engine=<id>，从 devkit/engines/<id> 取 jar 与 .so。
# 没有 engine.conf 就完全按老流程打包，不引入任何引擎内容。
ENGINE=""
ENGINE_DIR=""
if [ -f "$PROJ/engine.conf" ]; then
  ENGINE=$(sed -nE 's/^[[:space:]]*engine[[:space:]]*=[[:space:]]*([A-Za-z0-9_.-]+).*/\1/p' "$PROJ/engine.conf" | head -1)
  if [ -z "$ENGINE" ]; then
    echo "engine.conf 里没有 engine=<id> 这一行" >&2; exit 2
  fi
  ENGINE_DIR="$DEVKIT/engines/$ENGINE"
  if [ ! -d "$ENGINE_DIR" ] || [ ! -f "$ENGINE_DIR/README.md" ]; then
    echo "找不到引擎 $ENGINE（$ENGINE_DIR），先看 devkit/engines/engines.tsv" >&2; exit 2
  fi
  echo "== 引擎：$ENGINE =="
fi

# 第 -1 步：结构检查（默认开；--skip-structure 应急跳过，日志留痕）
if [ "$SKIP_STRUCT" -eq 0 ] && [ -x "$DEVKIT/scripts/check-structure.sh" ]; then
  echo "== 结构检查 =="
  if ! bash "$DEVKIT/scripts/check-structure.sh" "$PROJ"; then
    echo "结构检查有错误，已停下。应急可加 --skip-structure（日志会留痕）。" >&2
    exit 1
  fi
else
  echo "WARN: 跳过结构检查（--skip-structure）"
fi

JDK_BIN=$(ls -d "$DEVKIT"/jdk/*/bin 2>/dev/null | head -1)
if [ -z "$JDK_BIN" ]; then
  echo "找不到内置 JDK，请检查 $DEVKIT/jdk"; exit 1
fi
JAVA="$JDK_BIN/java"
JAVAC="$JDK_BIN/javac"

AAPT2="$DEVKIT/tools/aapt2"
ZIPALIGN="$DEVKIT/tools/zipalign"
ANDROID_JAR="$DEVKIT/libs/android.jar"
D8_JAR="$DEVKIT/libs/d8.jar"
SIGNER_JAR="$DEVKIT/libs/apksigner.jar"
KS="$DEVKIT/keys/demo.keystore"

OUT="$PROJ/out"
rm -rf "$OUT"; mkdir -p "$OUT/classes" "$OUT/dex"

# 第 0 步：表与资源校验（可跳过，失败即中止）
if [ "$SKIP_VALIDATE" -eq 0 ] && [ -x "$DEVKIT/scripts/validate.sh" ]; then
  echo "== 校验表与资源 =="
  if ! "$DEVKIT/scripts/validate.sh" "$PROJ"; then
    echo "校验失败，中止。急用可加 --skip-validate，事后补跑。" >&2
    exit 1
  fi
fi

# 只把真正的库打进 dex，排除构建工具自身
collect_jars() {
  local dir="$1"
  [ -d "$dir" ] || return 0
  for j in "$dir"/*.jar; do
    [ -e "$j" ] || continue
    case "$(basename "$j")" in android.jar|d8.jar|apksigner.jar) continue;; esac
    echo "$j"
  done
}
JARS="$(collect_jars "$DEVKIT/libs"; collect_jars "$PROJ/libs"; if [ -n "$ENGINE_DIR" ]; then collect_jars "$ENGINE_DIR/libs"; fi)"
LIB_CP=""
EXTRA_JARS=""
for j in $JARS; do
  LIB_CP="$LIB_CP:$j"
  EXTRA_JARS="$EXTRA_JARS $j"
done

RESFLAG=""
if [ -d "$PROJ/res" ] && [ -n "$(ls -A "$PROJ/res" 2>/dev/null)" ]; then
  "$AAPT2" compile --dir "$PROJ/res" -o "$OUT/res.zip"
  RESFLAG="-R $OUT/res.zip"
fi

"$AAPT2" link -o "$OUT/base.apk" -I "$ANDROID_JAR" \
  --manifest "$PROJ/AndroidManifest.xml" $RESFLAG \
  --min-sdk-version 24 --target-sdk-version 34 --auto-add-overlay

find "$PROJ/java" -name '*.java' > "$OUT/sources.txt"
if ! "$JAVAC" -source 8 -target 8 -bootclasspath "$ANDROID_JAR" -classpath "$ANDROID_JAR$LIB_CP" \
    -d "$OUT/classes" @"$OUT/sources.txt" > "$OUT/javac.log" 2>&1; then
  echo "编译失败：" >&2
  grep -vE "obsolete|deprecat|warning: \[options\]" "$OUT/javac.log" >&2 || true
  exit 1
fi

find "$OUT/classes" -name '*.class' > "$OUT/classes.txt"
if [ ! -s "$OUT/classes.txt" ]; then
  echo "编译失败：没有产出任何 class" >&2; exit 1
fi

"$JAVA" -cp "$D8_JAR" com.android.tools.r8.D8 --lib "$ANDROID_JAR" --min-api 24 \
  --output "$OUT/dex" @"$OUT/classes.txt" $EXTRA_JARS > "$OUT/d8.log" 2>&1 || {
    echo "dex 失败：" >&2; grep -vE "^Info|missing EnclosingMethod" "$OUT/d8.log" >&2 || true; exit 1; }

cp "$OUT/base.apk" "$OUT/unsigned.apk"

# 引擎 jar 里的非 class 资源（GLSL、字体、内置配置）→ 打包到 APK 根目录。
# 原因：libGDX 在 Android 上按 classpath 找资源，走的是 getResourceAsStream，
# 只认 APK 根（java 资源），不认 assets/。3D 的 DefaultShader 就要从这里读源码。
ENGINE_ASSETS="$OUT/engine_assets"
if [ -n "$ENGINE_DIR" ]; then
  python3 - "$ENGINE_DIR/libs" "$ENGINE_ASSETS" <<'PY'
import sys, os, zipfile
libs, dest = sys.argv[1], sys.argv[2]
os.makedirs(dest, exist_ok=True)
count = 0
for name in sorted(os.listdir(libs)):
    if not name.endswith(".jar"):
        continue
    with zipfile.ZipFile(os.path.join(libs, name)) as z:
        for entry in z.namelist():
            if entry.endswith("/") or entry.endswith(".class") or entry.startswith("META-INF/"):
                continue
            target = os.path.join(dest, entry)
            parent = os.path.dirname(target)
            if parent:
                os.makedirs(parent, exist_ok=True)
            if not os.path.exists(target):
                with open(target, "wb") as fh:
                    fh.write(z.read(entry))
                count += 1
print("引擎资源：%d 个文件 → APK 根（classpath）" % count)
PY
fi
python3 - "$PROJ" "$OUT" "$ENGINE_DIR" "$ENGINE_ASSETS" <<'PY'
import sys, zipfile, os
proj, out = sys.argv[1], sys.argv[2]
eng = sys.argv[3] if len(sys.argv) > 3 else ""
engine_assets = sys.argv[4] if len(sys.argv) > 4 else ""
apk = os.path.join(out, "unsigned.apk")
dexdir = os.path.join(out, "dex")
dexes = sorted(f for f in os.listdir(dexdir) if f.endswith(".dex"))
if not dexes:
    raise SystemExit("打包失败：没有生成任何 dex")
written = set()
# Android 播放音效要走 AssetManager.openFd + mmap，前提是条目不压缩（ZIP_STORED）。
# 被打成 DEFLATE 的 ogg/wav/mp3 会抛 "This file can not be opened as a file descriptor"，
# 表现为一进游戏就闪退。视频同理。
NO_COMPRESS_EXT = (".ogg", ".wav", ".mp3", ".m4a", ".mp4", ".webm", ".jet", ".imy", ".pem", ".so")
with zipfile.ZipFile(apk, "a", zipfile.ZIP_DEFLATED) as z:
    for d in dexes:
        z.write(os.path.join(dexdir, d), d)
    assets = os.path.join(proj, "assets")
    if os.path.isdir(assets):
        for root, _, files in os.walk(assets):
            for f in files:
                p = os.path.join(root, f)
                arc = "assets/" + os.path.relpath(p, assets).replace(os.sep, "/")
                if arc.lower().endswith(NO_COMPRESS_EXT):
                    z.write(p, arc, compress_type=zipfile.ZIP_STORED)
                else:
                    z.write(p, arc)
                written.add(arc)
    # 引擎资源：项目 assets 优先；这里按 APK 根路径写入（classpath 语义）
    if engine_assets and os.path.isdir(engine_assets):
        for root, _, files in os.walk(engine_assets):
            for f in files:
                p = os.path.join(root, f)
                arc = os.path.relpath(p, engine_assets).replace(os.sep, "/")
                if arc not in written:
                    z.write(p, arc)
                    written.add(arc)
    # 原生库：工程 lib/<abi>/*.so 与引擎 lib/<abi>/*.so → APK 的 lib/<abi>/
    for base in (os.path.join(proj, "lib"), os.path.join(eng, "lib") if eng else ""):
        if not base or not os.path.isdir(base):
            continue
        for abi in sorted(os.listdir(base)):
            d = os.path.join(base, abi)
            if not os.path.isdir(d):
                continue
            for f in sorted(os.listdir(d)):
                p = os.path.join(d, f)
                arc = "lib/%s/%s" % (abi, f)
                if os.path.isfile(p) and arc not in written:
                    z.write(p, arc)
                    written.add(arc)
PY

"$ZIPALIGN" -f -p 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"
"$JAVA" -jar "$SIGNER_JAR" sign --ks "$KS" --ks-pass pass:demodemo \
  --key-pass pass:demodemo --out "$OUT/$NAME.apk" "$OUT/aligned.apk"
"$JAVA" -jar "$SIGNER_JAR" verify "$OUT/$NAME.apk" >/dev/null

if [ "$SKIP_CHECK" -eq 1 ]; then
  echo "跳过产物自检（--skip-check），结果不可信"
  echo "OK: $OUT/$NAME.apk"
  ls -la "$OUT/$NAME.apk"
  exit 0
fi

# 产物自检：类进 dex、assets 一个不少、.so 在 lib/<abi>/ 里
python3 - "$PROJ" "$OUT/$NAME.apk" "$ENGINE_DIR" "$ENGINE_ASSETS" <<'PY'
import sys, os, zipfile, re
proj, apk = sys.argv[1], sys.argv[2]
eng = sys.argv[3] if len(sys.argv) > 3 else ""
engine_assets = sys.argv[4] if len(sys.argv) > 4 else ""
errors = []

names = []
for root, _, files in os.walk(os.path.join(proj, "java")):
    for f in files:
        if not f.endswith(".java"):
            continue
        txt = open(os.path.join(root, f), encoding="utf-8").read()
        m = re.search(r"^package\s+([\w.]+);", txt, re.M)
        if m:
            names.append((m.group(1).replace(".", "/") + "/" + f[:-5]).encode())
if not names:
    raise SystemExit("自检失败：找不到任何 Java 类")

with zipfile.ZipFile(apk) as z:
    entries = z.namelist()
    blob = b"".join(z.read(n) for n in entries if n.endswith(".dex"))

missing = [n.decode() for n in names if n not in blob]
if missing:
    errors.append("dex 里缺少 " + ", ".join(missing))

# assets 完整性
assets_dir = os.path.join(proj, "assets")
want_assets = []
if os.path.isdir(assets_dir):
    for root, _, files in os.walk(assets_dir):
        for f in files:
            p = os.path.join(root, f)
            want_assets.append("assets/" + os.path.relpath(p, assets_dir).replace(os.sep, "/"))
have_assets = set(n for n in entries if n.startswith("assets/"))
lost = [a for a in want_assets if a not in have_assets]
if lost:
    errors.append("APK 里缺少 %d 个 assets 文件，例如 %s" % (len(lost), lost[0]))

# 引擎资源完整性（jar 里搬出来的 GLSL/字体等必须在包根）
if engine_assets and os.path.isdir(engine_assets):
    entry_set = set(entries)
    missing_engine_assets = []
    for root, _, files in os.walk(engine_assets):
        for f in files:
            p = os.path.join(root, f)
            arc = os.path.relpath(p, engine_assets).replace(os.sep, "/")
            if arc not in entry_set:
                missing_engine_assets.append(arc)
    if missing_engine_assets:
        errors.append("APK 里缺少 %d 个引擎资源，例如 %s"
                      % (len(missing_engine_assets), missing_engine_assets[0]))

# 原生库完整性（工程 lib/ 与引擎 lib/ 都要在 APK 里）
want_libs = []
for base in (os.path.join(proj, "lib"), os.path.join(eng, "lib") if eng else ""):
    if not base or not os.path.isdir(base):
        continue
    for abi in sorted(os.listdir(base)):
        d = os.path.join(base, abi)
        if not os.path.isdir(d):
            continue
        for f in sorted(os.listdir(d)):
            if os.path.isfile(os.path.join(d, f)):
                arc = "lib/%s/%s" % (abi, f)
                if arc not in want_libs:
                    want_libs.append(arc)
lost_libs = [l for l in want_libs if l not in set(entries)]
if lost_libs:
    errors.append("APK 里缺少 .so：" + ", ".join(lost_libs))

if errors:
    raise SystemExit("自检失败：\n  " + "\n  ".join(errors))
print("自检通过：%d 个类已在 dex 中，%d 个 assets，%d 个 .so"
      % (len(names), len(want_assets), len(want_libs)))
PY

echo "OK: $OUT/$NAME.apk"
ls -la "$OUT/$NAME.apk"
