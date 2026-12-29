#!/bin/bash
# ============================================================
# MXY 内核发版 —— 打包 + 传云盘 + 更新 部署.txt，一条命令跑完
#
# 用法（必须解锁，因为要写 ~/src834 的 src/）：
#   MXY_KERNEL_UNLOCK=1 bash 自动化/内核打包/发版.sh 8.4.41 "这版改了什么"
#
# 参数：
#   $1  版本号，三段式，如 8.4.41
#   $2  本版摘要（会写进包头注释和云盘 部署.txt 旁），可省略
#
# 做的事：
#   1. 重编 mxy 并同步 prebuilt/mxy
#   2. 重建 seed（工作区脚本/技能打进 pkg/seed.tar.gz）
#   3. pack.py 打离线包到 /storage/emulated/0/csagent/
#   4. 上传到阿里云 OSS 的 部署/ 前缀（Bucket mxy676，凭据 ~/.aliyunoss）
#   5. 改 csagent/部署.txt 的版本号并一起上传
#   6. 校验远端字节数 == 本地字节数（不一致就报错退出）
#
# 干跑（只看会做什么，不动任何东西）：
#   bash 自动化/内核打包/发版.sh 8.4.41 --检查
# ============================================================
set -uo pipefail

WS=/sdcard/MXY
SRC=$HOME/src834/mxy-src
OUT=/storage/emulated/0/csagent
DAV="$WS/阿里云OSS/oss.sh"
REMOTE_DIR="部署"

VER=""
NOTE=""
DRY=0
for a in "$@"; do
    case "$a" in
        --检查|--dry-run) DRY=1 ;;
        *)
            if [ -z "$VER" ]; then VER="$a"
            elif [ -z "$NOTE" ]; then NOTE="$a"
            fi ;;
    esac
done

if [ -z "$VER" ] || ! printf '%s' "$VER" | grep -qE '^[0-9]+\.[0-9]+\.[0-9]+$'; then
    echo "用法: bash 自动化/内核打包/发版.sh <版本号 如 8.4.41> [摘要] [--检查]" >&2
    exit 2
fi
[ "$NOTE" = "--检查" ] && NOTE=""

PKG="mxy-c-$VER.sh"

echo "━━━ 发版 $VER ━━━"
echo "  源码树  $SRC"
echo "  成品目录 $OUT"
echo "  远端    $REMOTE_DIR/$PKG"
echo

if [ "$DRY" = 1 ]; then
    echo "[干跑] 会执行："
    echo "  sed 改 $SRC/src/version.h → $VER（若不一致）"
    echo "  cd $SRC && bash build.sh --build-only && cp mxy prebuilt/mxy"
    echo "  python3 $WS/自动化/内核打包/建seed.py（重建 pkg/seed.tar.gz）"
    echo "  python3 $WS/自动化/内核打包/pack.py $VER --说明 \"$NOTE\""
    echo "  bash $DAV put $OUT/$PKG \"$REMOTE_DIR/$PKG\""
    echo "  sed 改 $OUT/部署.txt 版本号 → 上传"
    exit 0
fi

# ---- 1. 先同步版本号，再重编（顺序不能反：先编后改版本，二进制里还是老版本号）----
echo "[1/6] 同步版本号并重编 mxy…"
cd "$SRC" || { echo "进不去源码树 $SRC" >&2; exit 1; }
CURVER=$(grep -oE '"[0-9]+\.[0-9]+\.[0-9]+"' src/version.h | head -1 | tr -d '"')
if [ "$CURVER" != "$VER" ]; then
    python3 - "$SRC/src/version.h" "$VER" <<'PYEOF'
import io, re, sys
p, ver = sys.argv[1], sys.argv[2]
t = io.open(p, encoding="utf-8").read()
new = re.sub(r'"\d+\.\d+\.\d+"', '"%s"' % ver, t, count=1)
if new == t and ver not in t:
    raise SystemExit("version.h 里没找到版本号，改不了")
io.open(p, "w", encoding="utf-8").write(new)
PYEOF
    echo "      version.h $CURVER → $VER"
else
    echo "      version.h 已是 $VER"
fi
if ! bash build.sh --build-only 2>&1 | tail -3; then
    echo "编译失败，中止" >&2; exit 1
fi
cp -f mxy prebuilt/mxy && chmod 700 prebuilt/mxy || { echo "同步 prebuilt 失败" >&2; exit 1; }
BUILTVER=$("./mxy" --版本 2>/dev/null | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -1)
if [ "$BUILTVER" != "$VER" ]; then
    echo "      ✗ 编出来的二进制报 $BUILTVER，不是 $VER，中止" >&2; exit 1
fi
echo "      编译完成，二进制自报版本 $BUILTVER ✓"

# ---- 2. 重建 seed（工作区脚本/技能打进安装包）----
# 必须放在打包之前：seed.tar.gz 是 pack.py 要嵌进包的素材，
# 忘了重建的后果是新手机铺出来还是旧脚本（scout.sh 就这样坏过一次）。
echo "[2/6] 重建 seed…"
cd "$WS" || exit 1
if ! SEEDOUT=$(python3 自动化/内核打包/建seed.py 2>&1); then
    echo "$SEEDOUT" | sed 's/^/      /'
    echo "      ✗ 重建 seed 失败，中止（否则包里会带旧脚本）" >&2
    exit 1
fi
echo "$SEEDOUT" | tail -2 | sed 's/^/      /'

# ---- 3. 打包 ----
echo "[3/6] 打包…"
cd "$WS" || exit 1
if [ -n "$NOTE" ]; then
    PACKOUT=$(python3 自动化/内核打包/pack.py "$VER" --说明 "$NOTE" 2>&1)
else
    PACKOUT=$(python3 自动化/内核打包/pack.py "$VER" 2>&1)
fi
echo "$PACKOUT" | sed 's/^/      /'
if [ ! -f "$OUT/$PKG" ]; then
    echo "打包没产出 $OUT/$PKG，中止" >&2; exit 1
fi
LOCAL_SIZE=$(stat -c %s "$OUT/$PKG")
LOCAL_SHA=$(sha256sum "$OUT/$PKG" | cut -d' ' -f1)
echo "      本地 $LOCAL_SIZE 字节  sha256 $LOCAL_SHA"

# ---- 3. 传包 ----
echo "[4/6] 上传安装包…"
if ! bash "$DAV" put "$OUT/$PKG" "$REMOTE_DIR/$PKG" 2>&1 | tr '\r' '\n' | tail -2 | sed 's/^/      /'; then
    echo "上传失败" >&2; exit 1
fi

# ---- 4. 部署.txt ----
echo "[5/6] 更新 部署.txt…"
if [ -f "$OUT/部署.txt" ]; then
    python3 - "$OUT/部署.txt" "$VER" <<'PYEOF'
import io, re, sys
p, ver = sys.argv[1], sys.argv[2]
t = io.open(p, encoding="utf-8").read()
new = re.sub(r"mxy-c-\d+\.\d+\.\d+\.sh", "mxy-c-%s.sh" % ver, t)
io.open(p, "w", encoding="utf-8").write(new)
print("      部署.txt → " + "mxy-c-%s.sh" % ver)
PYEOF
    bash "$DAV" put "$OUT/部署.txt" "$REMOTE_DIR/部署.txt" 2>&1 | tail -1 | sed 's/^/      /'
else
    echo "      ! $OUT/部署.txt 不存在，跳过"
fi

# ---- 5. 校验 ----
echo "[6/6] 校验远端大小…"
RSIZE=$(bash "$DAV" size "$REMOTE_DIR/$PKG" 2>/dev/null | tr -dc '0-9')
if [ "$RSIZE" = "$LOCAL_SIZE" ]; then
    echo "      ✓ 远端 $RSIZE == 本地 $LOCAL_SIZE"
else
    echo "      ✗ 远端 ${RSIZE:-取不到} != 本地 $LOCAL_SIZE" >&2
    exit 1
fi

# ---- 6. GitHub Release（失败不拦发版，只提醒）----
echo "[7/7] 建 GitHub Release v$VER…"
if command -v gh >/dev/null 2>&1; then
    if gh release view "v$VER" -R mxy3096316568-lgtm/mxy-agent >/dev/null 2>&1; then
        if gh release upload "v$VER" "$OUT/$PKG" -R mxy3096316568-lgtm/mxy-agent --clobber >/dev/null 2>&1; then
            echo "      ✓ Release v$VER 已存在，附件已覆盖上传"
        else
            echo "      ! 附件上传失败（Release v$VER 已存在），可手动补"
        fi
    else
        BODY="**MXY $VER${NOTE:+ —— $NOTE}**

离线一键部署包：\`$PKG\`（$(du -h "$OUT/$PKG" | cut -f1)），装法 \`bash $PKG\`。

sha256: \`$LOCAL_SHA\`"
        if timeout 900 gh release create "v$VER" "$OUT/$PKG" -R mxy3096316568-lgtm/mxy-agent -t "v$VER · $NOTE" -n "$BODY" --latest >/dev/null 2>&1; then
            echo "      ✓ https://github.com/mxy3096316568-lgtm/mxy-agent/releases/tag/v$VER"
        else
            echo "      ! Release 创建失败（不影响云端部署），可手动补"
        fi
    fi
else
    echo "      ! 没装 gh，跳过"
fi

echo
echo "━━━ 完成 ━━━"
echo "  包      $OUT/$PKG"
echo "  远端    $REMOTE_DIR/$PKG"
echo "  sha256  $LOCAL_SHA"
echo "  装机    bash \"$OUT/$PKG\""
