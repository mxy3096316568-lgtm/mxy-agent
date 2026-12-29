#!/data/data/com.termux/files/usr/bin/bash
# 反编译 APK → 可编译工程（jadx 拆包 + 整理目录 + 修 aapt2 报错 + 试编译）
#
# 用法：
#   bash 自动化/apk反编译/反.sh <apk路径> [工程目录] [--不编译] [--重来]
#
#   不给工程目录就放到 03-临时/apk反编译/<包名>/
#   --不编译   只拆包整理，不试编译
#   --重来     工程目录已存在时删掉重拆
#
# 出来的工程用 devkit 打包：
#   MXY_KERNEL_UNLOCK=1 bash ~/devkit/v2.18/scripts/build.sh <工程目录> 输出名 --skip-validate --skip-structure
#
# 做的事：
#   1. jadx --no-imports 拆 dex → java，resources → res
#   2. 摆成 build.sh 要的结构（AndroidManifest.xml / java/ / res/ / assets/）
#   3. 修「aapt2 把 ? 开头的属性值当引用」的报错（调 修XML.py）
#   4. 试编译一次，javac 错误按类型归类
#      混淆过的包有几十上百个错误，这不代表脚本失败——工程结构是好的，
#      改代码是下一步的事
#
# 环境：jadx（pkg install jadx）、devkit（~/devkit/v2.18）
set -uo pipefail

APK=""
PROJ=""
DO_BUILD=1
FORCE=0
for a in "$@"; do
    case "$a" in
        --不编译) DO_BUILD=0 ;;
        --重来)   FORCE=1 ;;
        -h|--help) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) if [ -z "$APK" ]; then APK="$a"; elif [ -z "$PROJ" ]; then PROJ="$a"; fi ;;
    esac
done

if [ -z "$APK" ]; then
    echo "用法: bash 自动化/apk反编译/反.sh <apk路径> [工程目录]" >&2
    exit 2
fi
if [ ! -f "$APK" ]; then
    echo "找不到文件：$APK" >&2
    exit 2
fi

WS=$(cd "$(dirname "$0")/../.." && pwd)
DEVKIT=${DEVKIT:-$HOME/devkit/v2.18}

APK=$(cd "$(dirname "$APK")" && pwd)/$(basename "$APK")
NAME=$(basename "$APK" .apk)
[ -z "$PROJ" ] && PROJ="$WS/03-临时/apk反编译/$NAME"

if [ -e "$PROJ" ]; then
    if [ "$FORCE" -eq 1 ]; then
        echo "== 删掉旧工程：$PROJ"
        rm -rf "$PROJ"
    else
        echo "工程目录已存在：$PROJ（要重拆加 --重来）" >&2
        exit 3
    fi
fi

command -v jadx >/dev/null 2>&1 || { echo "没装 jadx：pkg install jadx" >&2; exit 4; }

echo "== 1. jadx 拆包 =="
mkdir -p "$PROJ"
if ! jadx --no-imports -d "$PROJ/.jadx" "$APK" > "$PROJ/.jadx.log" 2>&1; then
    # jadx 个别类解码失败也退出非 0，只要还有 java 产出就继续
    if [ -z "$(ls -A "$PROJ/.jadx/sources" 2>/dev/null)" ]; then
        echo "jadx 拆不出东西，日志：$PROJ/.jadx.log" >&2
        tail -5 "$PROJ/.jadx.log" >&2
        exit 5
    fi
    echo "   注意：jadx 报了错（不影响目录结构），日志 $PROJ/.jadx.log"
fi
echo "   dex → $(find "$PROJ/.jadx/sources" -name '*.java' 2>/dev/null | wc -l) 个 java 文件"

echo "== 2. 摆工程结构 =="
mkdir -p "$PROJ/java" "$PROJ/res"
if [ -f "$PROJ/.jadx/resources/AndroidManifest.xml" ]; then
    cp "$PROJ/.jadx/resources/AndroidManifest.xml" "$PROJ/"
else
    echo "jadx 没输出 AndroidManifest.xml" >&2; exit 6
fi
[ -d "$PROJ/.jadx/sources" ] && cp -r "$PROJ/.jadx/sources/." "$PROJ/java/" 2>/dev/null
[ -d "$PROJ/.jadx/resources/res" ] && cp -r "$PROJ/.jadx/resources/res/." "$PROJ/res/" 2>/dev/null

# assets 和 lib 原包里才有，jadx 不输出
TMP="$PROJ/.unzip"
mkdir -p "$TMP"
unzip -q -o "$APK" 'assets/*' 'lib/*' -d "$TMP" 2>/dev/null
[ -d "$TMP/assets" ] && cp -r "$TMP/assets" "$PROJ/" && echo "   assets 已搬入"
[ -d "$TMP/lib" ] && cp -r "$TMP/lib" "$PROJ/" && echo "   lib 已搬入"
rm -rf "$TMP"
echo "   java $(find "$PROJ/java" -name '*.java' | wc -l) 个 / res $(ls "$PROJ/res" | wc -l) 个目录"

echo "== 3. 修 XML（aapt2 的 ? 引用误判）=="
python3 "$WS/自动化/apk反编译/修XML.py" "$PROJ"

if [ "$DO_BUILD" -eq 0 ]; then
    echo
    echo "工程：$PROJ"
    echo "（跳过试编译）"
    exit 0
fi

if [ ! -d "$DEVKIT" ]; then
    echo
    echo "工程：$PROJ"
    echo "没有 devkit（$DEVKIT），跳过试编译。要打包先装 devkit。" >&2
    exit 0
fi

echo "== 4. 试编译 =="
LOG="$PROJ/.build.log"
MXY_KERNEL_UNLOCK=1 bash "$DEVKIT/scripts/build.sh" "$PROJ" "$NAME-re" \
    --skip-validate --skip-structure > "$LOG" 2>&1
RC=$?

if [ $RC -eq 0 ]; then
    OUT="$PROJ/out/$NAME-re.apk"
    echo "   编译通过：$OUT"
    ls -l "$OUT" 2>/dev/null | awk '{print "   大小", $5, "字节"}'
    echo
    echo "工程：$PROJ"
    echo "成品：$OUT"
    exit 0
fi

# 失败：看是哪一类
if grep -q "error: resource" "$LOG"; then
    echo "   资源链接失败，前 5 行：" >&2
    grep "error: resource" "$LOG" | head -5 >&2
    echo "   完整日志：$LOG" >&2
    exit 7
fi

if grep -q " error: " "$LOG"; then
    N=$(grep -c " error: " "$LOG")
    echo "   javac 报 $N 个错。混淆过的包正常，按类型分布：" >&2
    grep " error: " "$LOG" | sed 's/.*error: //' | sed 's/[0-9]\+/N/g' | cut -c1-56 \
        | sort | uniq -c | sort -rn | head -8 >&2
    echo "   完整日志：$LOG" >&2
    echo
    echo "工程结构已就绪：$PROJ"
    echo "改完代码再编译，或先看 skills/安卓反编译打包.md 第 4 节的对症表"
    exit 8
fi

echo "   编译失败，日志：$LOG" >&2
tail -5 "$LOG" >&2
exit 9
