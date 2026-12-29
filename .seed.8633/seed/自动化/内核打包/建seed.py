# -*- coding: utf-8 -*-
"""建 seed.tar.gz —— 把工作区的脚本和技能打进内核安装包

用法：
  python3 自动化/内核打包/建seed.py           重建
  python3 自动化/内核打包/建seed.py --检查    只列清单不写文件

清单在 自动化/内核打包/seed清单.txt（一行一个，相对工作区；
带 / 结尾 = 整个目录，# 开头 = 注释）。

产物 <源码树>/pkg/seed.tar.gz。安装时由安装包铺到工作区，
已存在的文件跳过、不覆盖。

格式（跟原包一致，别改）：根名 seed/，目录 0700，文件 0644，
.sh/.py 0755，uid/gid 0，uname/gname root，文件 mtime 0，
gzip mtime 0 + compresslevel 9。
"""
import gzip
import io
import os
import re
import sys
import tarfile

WS = "/sdcard/MXY"
SRC = "/data/data/com.termux/files/home/src834/mxy-src"
清单 = os.path.join(WS, "自动化/内核打包/seed清单.txt")


def 读清单():
    """返回 [(相对路径, 是否目录)]"""
    项 = []
    for line in open(清单, encoding="utf-8"):
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        if s.endswith("/"):
            项.append((s.rstrip("/"), True))
        else:
            项.append((s, False))
    return 项


# 9.0.0 起清单是整目录，靠这两条剔除不该进包的东西：
# 1) 大二进制/素材（换手机可以重下，塞进安装包纯浪费流量）
排除前缀 = (
    "自动化/文件服务器/包/",          # termux.apk / 旧部署包 / 副机装机脚本，用时现放
    "自动化/chaquopy打包/素材/",       # chaquopy 编译依赖 15MB
    "02-文档/纯Java安卓模板-离线包-",   # 41MB 离线包，换手机单独传云盘
    "02-文档/城市末世-",              # 项目类文档，不进包（用户 12-20 定）
    "自动化/看屏/build/",             # 编译产物（.class/.dex/重复 jar），换手机重编译
)
# 2) 运行时产物
排除后缀 = (".pyc", ".log", ".pid", ".lock", ".bak", ".part")


def 该排除(rel, fname):
    if rel.startswith(排除前缀):
        return True
    if fname.endswith(排除后缀) or fname.startswith(".final"):
        return True
    return False


def 展开(项):
    """把目录展开成文件列表，返回排序后的 [(相对路径, mode)]"""
    文件 = {}
    for rel, 是目录 in 项:
        p = os.path.join(WS, rel)
        if 是目录:
            if not os.path.isdir(p):
                raise SystemExit("清单里的目录不存在：%s" % rel)
            for dp, dns, fns in os.walk(p):
                dns.sort()
                # 别把 __pycache__ 打进安装包（.pyc 跟 python 版本绑死，换机就是垃圾）
                dns[:] = [d for d in dns if d != "__pycache__"]
                for f in sorted(fns):
                    full = os.path.join(dp, f)
                    r = os.path.relpath(full, WS)
                    if 该排除(r, f):
                        continue
                    文件[r] = 0o755 if f.endswith((".sh", ".py")) else 0o644
        else:
            if not os.path.isfile(p):
                raise SystemExit("清单里的文件不存在：%s" % rel)
            文件[rel] = 0o755 if p.endswith((".sh", ".py")) else 0o644
    return sorted(文件.items())


# 打包前清洗：凭据一律换成占位符，真值不进安装包。
# 命中即打印，方便发现哪里又写死了真凭据。
清洗规则 = [
    (re.compile(rb"^DAV_USER=(?!<).+$", re.M), b"DAV_USER=__DAV_USER__"),
    (re.compile(rb"^DAV_PASS=(?!<).+$", re.M), b"DAV_PASS=__DAV_PASS__"),
    (re.compile(rb'AUTH="[^"_:]*:[^"_:]*"'),   b'AUTH="__DAV_USER__:__DAV_PASS__"'),
    (re.compile(rb"sk" rb"-sp-[A-Za-z0-9._-]+"), b"__MXY_API_KEY__"),
    # 通知服务 token（副机监控.sh 里写死的那个）
    (re.compile(rb'^TOKEN="[A-Za-z0-9]{16,}"', re.M), b'TOKEN="__NOTIFY_TOKEN__"'),
    # ---- 9.0.4 起：公开到 GitHub 前的脱敏（原值只留在本机，不进包）----
    (re.compile(rb'100\.73\.190\.122'), b'__PEER_IP__'),
    (re.compile(rb'100\.121\.18\.116'), b'__HOST_IP__'),
    (re.compile(rb'100\.\d{1,3}\.\d{1,3}\.\d{1,3}'), b'__TAILSCALE_IP__'),
    (re.compile(rb'192\.168\.\d{1,3}\.\d{1,3}'), b'__LAN_IP__'),
    (re.compile(rb'[0-9]{6,12}@qq\.com'), b'__QQ_EMAIL__'),
    (re.compile(rb'__PHONE__'), b'__PHONE__'),
    (re.compile(rb'__PASS_FRAG__'), b'__PASS_FRAG__'),
    (re.compile(rb'(?<![0-9A-Za-z\-])__QQ_NUM__(?![0-9])'), b'__QQ_NUM__'),
]


def 清洗(rel, data):
    for pat, rep in 清洗规则:
        new, n = pat.subn(rep, data)
        if n:
            print("  清洗 %s：%d 处凭据 -> 占位符" % (rel, n))
            data = new
    return data

def main():
    检查 = "--检查" in sys.argv
    文件 = 展开(读清单())
    print("清单 %d 个文件" % len(文件))
    for rel, mode in 文件:
        print("  %s  %o  %d 字节" % (rel, mode, os.path.getsize(os.path.join(WS, rel))))
    if 检查:
        return

    目录们 = set()
    for rel, _ in 文件:
        parts = rel.split("/")[:-1]
        for k in range(1, len(parts) + 1):
            目录们.add("/".join(parts[:k]))

    buf = io.BytesIO()
    tf = tarfile.open(fileobj=buf, mode="w", format=tarfile.GNU_FORMAT)

    def 加目录(name, mtime):
        ti = tarfile.TarInfo(name=name)
        ti.type = tarfile.DIRTYPE
        ti.mode = 0o700
        ti.uid = ti.gid = 0
        ti.uname = ti.gname = "root"
        ti.mtime = mtime
        ti.size = 0
        tf.addfile(ti)

    # 根目录用「最新一个文件的 mtime」不合适，原包根目录 mtime 是个时间戳，
    # 子目录 0。为可复现统一用 0：解包时目录 mtime 归零不影响使用。
    加目录("seed", 0)
    for d in sorted(目录们):
        加目录("seed/" + d, 0)

    for rel, mode in 文件:
        data = 清洗(rel, open(os.path.join(WS, rel), "rb").read())
        ti = tarfile.TarInfo(name="seed/" + rel)
        ti.type = tarfile.REGTYPE
        ti.mode = mode
        ti.uid = ti.gid = 0
        ti.uname = ti.gname = "root"
        ti.mtime = 0
        ti.size = len(data)
        tf.addfile(ti, io.BytesIO(data))
    tf.close()

    raw = buf.getvalue()
    gz = gzip.compress(raw, compresslevel=9, mtime=0)

    out = os.path.join(SRC, "pkg", "seed.tar.gz")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    open(out, "wb").write(gz)
    print("已写 %s：%d 个文件，%d 字节" % (out, len(文件), len(gz)))
    import hashlib
    print("sha256", hashlib.sha256(gz).hexdigest())


if __name__ == "__main__":
    main()
