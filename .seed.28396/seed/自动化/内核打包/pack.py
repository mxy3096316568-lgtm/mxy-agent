# -*- coding: utf-8 -*-
"""内核打包 —— 把源码树打成离线安装包 mxy-c-<版本>.sh

用法（要写 src/，必须解锁）：
  MXY_KERNEL_UNLOCK=1 bash -c 'python3 自动化/内核打包/pack.py 8.4.39 --说明 "这版改了什么"'

  注意：文件名不能叫「打包.py」——src/tools.c:691-695 保护标记表里有这一项，
        任何含它的命令都会被 KERNEL_LOCK 拦下，加 MXY_KERNEL_UNLOCK 也拦。

  --说明 文字     写在包头注释里的本版摘要（可多行，用 ; 分隔）
  --检查          只校验不落盘，用来看会不会失败
  --源树 路径     默认 /data/data/com.termux/files/home/src834/mxy-src
  --成品 目录     默认 /storage/emulated/0/csagent

前置：改完 src/ 必须先在源码树跑 `bash build.sh --build-only`，
      否则 prebuilt/mxy 跟源码对不上（本脚本会检查时间戳并警告）。

做的事：
  1. 改 src/version.h 的版本号
  2. 重算 SHA256SUMS
  3. 拿同目录里最高版本的旧包当模板，逐条照抄 tar 条目顺序/权限/uid/gid/mtime
  4. gzip 9 级、mtime=0，保证可重现
  5. 写新包并打印 sha256
"""
import io, os, re, sys, gzip, tarfile, hashlib

SRC = "/data/data/com.termux/files/home/src834/mxy-src"
OUTDIR = "/storage/emulated/0/csagent"
MARK = b"\n__PAYLOAD_BELOW__\n"


def vkey(v):
    return tuple(int(x) for x in v.split("."))


def newest_old(outdir, ver):
    """同目录里比 ver 小的最高版本包，当模板用。"""
    best = None
    for name in os.listdir(outdir):
        m = re.fullmatch(r"mxy-c-([\d.]+)\.sh", name)
        if not m:
            continue
        v = m.group(1)
        if vkey(v) < vkey(ver) and (best is None or vkey(v) > vkey(best[0])):
            best = (v, os.path.join(outdir, name))
    return best


def main():
    args = sys.argv[1:]
    if not args or args[0] in ("-h", "--help"):
        print(__doc__)
        return
    ver = args[0]
    if not re.fullmatch(r"\d+\.\d+\.\d+", ver):
        raise SystemExit("版本号要写成 8.4.39 这样三段")
    note, check, src, outdir = "", False, SRC, OUTDIR
    i = 1
    while i < len(args):
        a = args[i]
        if a == "--说明" and i + 1 < len(args):
            note = args[i + 1]; i += 2
        elif a == "--检查":
            check = True; i += 1
        elif a == "--源树" and i + 1 < len(args):
            src = args[i + 1]; i += 2
        elif a == "--成品" and i + 1 < len(args):
            outdir = args[i + 1]; i += 2
        else:
            raise SystemExit("看不懂的参数：%s" % a)

    old = newest_old(outdir, ver)
    if not old:
        raise SystemExit("%s 里没有比 %s 低的旧包，没有模板打不了" % (outdir, ver))
    old_ver, old_path = old
    out = os.path.join(outdir, "mxy-c-%s.sh" % ver)
    print("模板 %s（%s）→ 成品 %s" % (os.path.basename(old_path), old_ver, os.path.basename(out)))

    # ---------- 1. 版本号 ----------
    vh = os.path.join(src, "src", "version.h")
    body = open(vh, encoding="utf-8").read()
    body2 = re.sub(r'#define MXY_VERSION "[^"]*"', '#define MXY_VERSION "%s"' % ver, body)
    assert body2 != body or ver in body, "version.h 里没找到 MXY_VERSION"
    if not check:
        open(vh, "w", encoding="utf-8").write(body2)
    print("version.h →", ver)

    # ---------- 2. 编好的二进制是不是新的 ----------
    exe = os.path.join(src, "prebuilt", "mxy")
    built = os.path.join(src, "mxy")
    if os.path.exists(built):
        # build.sh --build-only 出的是源码树根下的 mxy，要搬进 prebuilt/ 才算同步
        if (not os.path.exists(exe)) or os.path.getmtime(built) > os.path.getmtime(exe):
            if not check:
                import shutil
                shutil.copy2(built, exe)
                os.chmod(exe, 0o700)
            print("prebuilt/mxy ← 根目录 mxy%s" % ("（--检查，未落盘）" if check else ""))
    if os.path.exists(exe):
        exe_t = os.path.getmtime(exe)
        newer = []
        for root, _, files in os.walk(os.path.join(src, "src")):
            for f in files:
                if f.endswith((".c", ".h")) and f != "version.h":
                    p = os.path.join(root, f)
                    if os.path.getmtime(p) > exe_t:
                        newer.append(os.path.basename(p))
        if newer:
            print("!! 警告：这些源码比 prebuilt/mxy 新，先在源码树跑 bash build.sh --build-only：")
            print("   " + " ".join(sorted(newer)))

    # ---------- 3. 重算 SHA256SUMS ----------
    sums = os.path.join(src, "SHA256SUMS")
    changed, out_lines = [], []
    for line in open(sums, encoding="utf-8").read().splitlines():
        if "  " not in line:
            out_lines.append(line); continue
        old_hash, rel = line.split("  ", 1)
        local = os.path.join(src, rel)
        if not os.path.exists(local):
            out_lines.append(line); continue
        h = hashlib.sha256(open(local, "rb").read()).hexdigest()
        if h != old_hash:
            changed.append(rel)
        out_lines.append("%s  %s" % (h, rel))
    if not check:
        open(sums, "w", encoding="utf-8").write("\n".join(out_lines) + "\n")
    print("SHA256SUMS 改动 %d 条：%s" % (len(changed), " ".join(changed) or "（无）"))

    # ---------- 4. 包头 ----------
    raw = open(old_path, "rb").read()
    pos = raw.rfind(MARK)
    assert pos > 0, "旧包里找不到 payload 分隔标记"
    head = raw[:pos + len(MARK)].decode("utf-8")

    # 9.1.1：旧包头里可能还留着已删掉的 bili 代理兜底段（--update 后拉起代理、
    # 写 ~/.termux/boot/bili.sh）。模板是逐代继承的，这里统一剪掉，避免一直传下去。
    b0 = head.find("# 8.4.34：--update 会跳过 deploy")
    b1 = head.find("# 8.4.31：指针指向的工作区已经不存在时")
    if b0 >= 0 and b1 > b0:
        head = head[:b0] + head[b1:]
        print("包头剪掉 bili 兜底段 %d 字符" % (b1 - b0))

    head, n1 = re.subn(r"^# MXY [\d.]+，离线 Termux 安装包。$",
                       "# MXY %s，离线 Termux 安装包。" % ver, head, count=1, flags=re.M)
    head, n2 = re.subn(r"^version=[\d.]+$", "version=%s" % ver, head, count=1, flags=re.M)
    assert n1 == 1 and n2 == 1, "包头里版本行没对上（n1=%d n2=%d）" % (n1, n2)

    if note:
        lines = ["# " + s.strip() if not s.startswith("#") else s.strip()
                 for s in re.split(r"[;\n]", note) if s.strip()]
        block = "# %s " % ver + "\n".join(lines).lstrip("# ")
        block = "\n".join(["# %s" % ver + " " + lines[0].lstrip("# ").strip()] + lines[1:]) + "\n"
        head = head.replace("# MXY %s，离线 Termux 安装包。\n" % ver,
                            "# MXY %s，离线 Termux 安装包。\n%s" % (ver, block), 1)
        print("包头加注释 %d 行" % len(lines))

    # ---------- 5. 照旧包的条目顺序重打 tar ----------
    payload = gzip.decompress(raw[pos + len(MARK):])
    tfo = tarfile.open(fileobj=io.BytesIO(payload))
    template = [(m.name, m.mode, m.uid, m.gid, m.uname, m.gname, m.mtime, m.type)
                for m in tfo.getmembers()]

    buf = io.BytesIO()
    tf = tarfile.open(fileobj=buf, mode="w", format=tarfile.GNU_FORMAT)
    missing, have = [], set()
    for (name, mode, uid, gid, uname, gname, mtime, typ) in template:
        ti = tarfile.TarInfo(name=name)
        ti.mode, ti.uid, ti.gid, ti.uname, ti.gname, ti.mtime = mode, uid, gid, uname, gname, mtime
        if typ == tarfile.DIRTYPE:
            ti.type = tarfile.DIRTYPE; ti.size = 0
            tf.addfile(ti); have.add(name); continue
        local = os.path.join(src, name[len("mxy-src/"):])
        if not os.path.exists(local):
            missing.append(name); continue
        if os.path.islink(local):
            # 源码树里是符号链接（如 libcrypto.so → libcrypto.so.3）：
            # 打成 tar 的 SYMTYPE 条目，包体只占一个链接名，不再塞一份 5MB 副本
            ti.type = tarfile.SYMTYPE; ti.size = 0
            ti.linkname = os.readlink(local)
            tf.addfile(ti); have.add(name); continue
        data = open(local, "rb").read()
        ti.type = tarfile.REGTYPE; ti.size = len(data)
        tf.addfile(ti, io.BytesIO(data)); have.add(name)
    # 已从 SHA256SUMS 里删掉的条目（比如故意移除的 pkg/bili-payload.tar.gz）
    # 只是不再进包，跳过就行；还在清单里却找不到文件才是真缺。
    if missing:
        listed = set()
        for line in open(sums, encoding="utf-8"):
            if "  " in line:
                listed.add("mxy-src/" + line.strip().split("  ", 1)[1])
        real = [m for m in missing if m in listed]
        if real:
            raise SystemExit("源码树缺文件：\n  " + "\n  ".join(real))
        print("跳过已移除条目:", " ".join(missing))

    added = []
    for line in open(sums, encoding="utf-8"):
        line = line.strip()
        if "  " not in line:
            continue
        rel = line.split("  ", 1)[1]
        name = "mxy-src/" + rel
        if name in have or not os.path.exists(os.path.join(src, rel)):
            continue
        parts = name.split("/")[:-1]
        for k in range(1, len(parts) + 1):
            d = "/".join(parts[:k]) + "/"
            if d not in have:
                di = tarfile.TarInfo(name=d)
                di.type = tarfile.DIRTYPE; di.mode = 0o755; di.mtime = 0
                tf.addfile(di); have.add(d)
        data = open(os.path.join(src, rel), "rb").read()
        ti = tarfile.TarInfo(name=name)
        ti.mode = 0o755 if rel.endswith((".sh", ".py")) else 0o644
        ti.uid = ti.gid = 0; ti.uname = ti.gname = ""; ti.mtime = 0
        ti.type = tarfile.REGTYPE; ti.size = len(data)
        tf.addfile(ti, io.BytesIO(data)); have.add(name)
        added.append(rel)
    tf.close()

    tar_bytes = buf.getvalue()
    gz = io.BytesIO()
    with gzip.GzipFile(fileobj=gz, mode="wb", compresslevel=9, mtime=0) as g:
        g.write(tar_bytes)
    gz_bytes = gz.getvalue()

    if check:
        print("--检查 通过，没有写文件。预计成品 %s 字节" % format(len(head.encode()) + len(gz_bytes), ","))
        return

    open(out, "wb").write(head.encode("utf-8") + gz_bytes)
    os.chmod(out, 0o644)
    print("新增条目:", " ".join(added) or "（无）")
    print("包头 %s  tar %s  payload %s  成品 %s" % (
        format(len(head.encode()), ","), format(len(tar_bytes), ","),
        format(len(gz_bytes), ","), format(os.path.getsize(out), ",")))
    print("sha256", hashlib.sha256(open(out, "rb").read()).hexdigest())


if __name__ == "__main__":
    main()
