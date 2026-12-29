#!/bin/bash
# 用法: bash 自动化/chaquopy打包/打包.sh <工程目录> [输出名]
# 一条命令出 APK：Python 写逻辑 + Java 做底子（Chaquopy 17.2.0 / CPython 3.15）。
# 工程目录需要有：AndroidManifest.xml、java/、python/、libs/（chaquopy_java-*.jar）
# 产物：<工程目录>/out/<输出名>.apk，并复制到 04-成品/<输出名>.apk
# 例：bash 自动化/chaquopy打包/打包.sh 03-临时/pyq/工程 链路测试
set -euo pipefail

DEVKIT=/data/data/com.termux/files/home/dk
HERE="$(cd "$(dirname "$0")" && pwd)"
MAT="$HERE/素材"
BUILD2="$HERE/build2.sh"

PROJ="${1:-}"; NAME="${2:-app}"
if [ -z "$PROJ" ] || [ ! -f "$PROJ/AndroidManifest.xml" ]; then
  echo "用法: bash 打包.sh <工程目录> [输出名]" >&2
  echo "工程目录里要有 AndroidManifest.xml" >&2
  exit 2
fi
PROJ="$(cd "$PROJ" && pwd)"
[ -d "$PROJ/python" ] || { echo "缺 $PROJ/python（放 .py 的地方）" >&2; exit 2; }
[ -d "$PROJ/libs" ] || mkdir -p "$PROJ/libs"

# 1. 素材齐全性
for f in bootstrap-*.imy target-*-stdlib-pyc.zip target-*-arm64-v8a.zip \
         chaquopy-*-arm64-v8a.so libchaquopy_java-*-arm64-v8a.so \
         chaquopy_java-*.jar cacert.pem; do
  ls "$MAT"/$f >/dev/null 2>&1 || { echo "素材缺：$f（应放在 $MAT）" >&2; exit 2; }
done

# 2. 拼 Chaquopy 资产（每次都重跑，保证 app.imy 跟上 .py 的改动）
echo "== 拼装资产 =="
python3 "$HERE/造资产.py" "$MAT" "$PROJ/python" "$PROJ"

# 3. chaquopy_java.jar 放进工程 libs（D8 要把它编进 dex）
cp "$MAT"/chaquopy_java-*.jar "$PROJ/libs/"

# 4. 生成打过补丁的 build2.sh（从 devkit 复制，幂等）
echo "== 准备打包器 =="
cp "$DEVKIT/scripts/build.sh" "$BUILD2"
python3 - "$BUILD2" "$DEVKIT" <<'PY'
import sys
p, devkit = sys.argv[1], sys.argv[2]
s = open(p, encoding="utf-8").read()

# (1) Chaquopy 的 .imy 必须不压缩：AndroidPlatform 用 AAssetManager 读，DEFLATE 会失败
old = 'NO_COMPRESS_EXT = (".ogg", ".wav", ".mp3", ".m4a", ".mp4", ".webm", ".jet")'
new = 'NO_COMPRESS_EXT = (".ogg", ".wav", ".mp3", ".m4a", ".mp4", ".webm", ".jet", ".imy", ".pem", ".so")'
assert old in s, "devkit build.sh 里找不到 NO_COMPRESS_EXT 行，可能升级了"
s = s.replace(old, new)

# (2) so 要页对齐，Chaquopy 直接从 APK 里 mmap 加载
old2 = '"$ZIPALIGN" -f 4'
assert old2 in s, "找不到 zipalign 行"
s = s.replace(old2, '"$ZIPALIGN" -f -p 4')

# (3) build2.sh 挪出了 devkit/scripts，自定位会算错，写死
old3 = 'DEVKIT="$(cd "$(dirname "$0")/.." && pwd)"'
assert old3 in s
s = s.replace(old3, 'DEVKIT="%s"' % devkit)

open(p, "w", encoding="utf-8").write(s)
PY

# 5. 打包
echo "== 打包 =="
cd "$PROJ"
bash "$BUILD2" . "$NAME"

# 6. 交付
mkdir -p /sdcard/MXY/04-成品
cp "$PROJ/out/$NAME.apk" "/sdcard/MXY/04-成品/$NAME.apk"
echo
echo "OK: /sdcard/MXY/04-成品/$NAME.apk"
ls -la "/sdcard/MXY/04-成品/$NAME.apk"
sha256sum "/sdcard/MXY/04-成品/$NAME.apk"
