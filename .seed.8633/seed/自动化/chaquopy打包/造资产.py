# 用法: python3 造资产.py <素材目录> <python源码目录> <工程目录>
# 把 Chaquopy 需要的 assets/chaquopy/* 和 lib/arm64-v8a/* 从素材拼进工程，不需要 Gradle。
# 素材目录需要：bootstrap-*.imy、target-*-stdlib-pyc.zip、target-*-arm64-v8a.zip、
#              chaquopy-*-arm64-v8a.so、libchaquopy_java-*-arm64-v8a.so、chaquopy_java-*.jar、
#              cacert.pem
import os, sys, json, glob, shutil, hashlib, zipfile

ABI = "arm64-v8a"
# 3.15 需要预解压到 bootstrap-native 的 stdlib 原生模块（按 Chaquopy 插件源码动态规则算出）
BOOTSTRAP_SO = [
    "_bz2", "_ctypes", "_lzma", "_random", "_struct", "binascii",
    "math", "mmap", "zlib", "_math_integer",
]
ZIP_TS = (1980, 2, 1, 0, 0, 0)


def 一个(pat):
    r = sorted(glob.glob(pat))
    if not r:
        raise SystemExit("素材缺少：%s" % pat)
    return r[-1]


def 打Zip(目录, 出文件, 排除=()):
    """把目录内容打成 zip（扁平，文件名保持原样），时间戳固定成 1980-02-01。"""
    f = None
    try:
        f = zipfile.ZipFile(出文件, "w", zipfile.ZIP_DEFLATED)
        for 名 in sorted(os.listdir(目录)):
            p = os.path.join(目录, 名)
            if not os.path.isfile(p):
                continue
            if any(名.startswith(x) or 名.endswith(x) for x in 排除):
                continue
            zi = zipfile.ZipInfo(名, ZIP_TS)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            with open(p, "rb") as src, f.open(zi, "w") as dst:
                dst.write(src.read())
    finally:
        if f:
            f.close()


def 打Zip目录(根, 出文件):
    """按相对路径打包整棵目录（给 app.imy 用）。"""
    f = None
    try:
        f = zipfile.ZipFile(出文件, "w", zipfile.ZIP_DEFLATED)
        for 根路径, 子目录, 文件们 in os.walk(根):
            子目录[:] = [d for d in 子目录 if d != "__pycache__"]
            for 名 in sorted(文件们):
                if 名.endswith((".dist-info", ".egg-info")):
                    continue
                p = os.path.join(根路径, 名)
                相对 = os.path.relpath(p, 根).replace(os.sep, "/")
                # 有 .pyc 的 .py 不收（Chaquopy 的 excludePy 行为），我们没有 pyc，全收
                zi = zipfile.ZipInfo(相对, ZIP_TS)
                zi.compress_type = zipfile.ZIP_DEFLATED
                zi.external_attr = 0o644 << 16
                with open(p, "rb") as src, f.open(zi, "w") as dst:
                    dst.write(src.read())
    finally:
        if f:
            f.close()


def sha1(p):
    h = hashlib.sha1()
    with open(p, "rb") as f:
        for 块 in iter(lambda: f.read(1 << 20), b""):
            h.update(块)
    return h.hexdigest()


def main():
    if len(sys.argv) < 4:
        raise SystemExit(__doc__ or "参数不够")
    素材, 源码, 工程 = sys.argv[1], sys.argv[2], sys.argv[3]
    资产 = os.path.join(工程, "assets", "chaquopy")
    lib = os.path.join(工程, "lib", ABI)
    for d in (资产, lib):
        if os.path.isdir(d):
            shutil.rmtree(d)
        os.makedirs(d)

    # 1. bootstrap.imy（python 侧启动器：java/ 模块、setuptools）
    boot = 一个(os.path.join(素材, "bootstrap-*.imy"))
    shutil.copy(boot, os.path.join(资产, "bootstrap.imy"))
    # python_version 从素材文件名取，例如 bootstrap-17.2.0-3.15.imy → 3.15
    pyver = os.path.basename(boot).split("-")[-1].replace(".imy", "")
    print("python 版本:", pyver)

    # 2. stdlib-common.imy（纯 pyc 标准库）
    std_common = 一个(os.path.join(素材, "target-*-stdlib-pyc.zip"))
    shutil.copy(std_common, os.path.join(资产, "stdlib-common.imy"))

    # 3. lib-dynload 拆两半
    原生 = 一个(os.path.join(素材, "target-*-%s.zip" % ABI))
    临时 = os.path.join(工程, ".tmp-dynload")
    if os.path.isdir(临时):
        shutil.rmtree(临时)
    os.makedirs(临时)
    启动目录 = os.path.join(资产, "bootstrap-native", ABI)
    os.makedirs(启动目录)
    其余 = []
    用掉 = set()
    with zipfile.ZipFile(原生) as z:
        前缀 = "lib-dynload/%s/" % ABI
        for 名 in z.namelist():
            if not 名.startswith(前缀) or 名.endswith("/"):
                continue
            短 = 名[len(前缀):]
            模块 = 短.split(".")[0]
            数据 = z.read(名)
            if 模块 in BOOTSTRAP_SO:
                with open(os.path.join(启动目录, 短), "wb") as f:
                    f.write(数据)
                用掉.add(模块)
            else:
                with open(os.path.join(临时, 短), "wb") as f:
                    f.write(数据)
                其余.append(短)
    缺 = [m for m in BOOTSTRAP_SO if m not in 用掉]
    if 缺:
        raise SystemExit("这些模块在原生包里找不到：%s" % 缺)
    打Zip(临时, os.path.join(资产, "stdlib-%s.imy" % ABI))
    shutil.rmtree(临时)
    print("bootstrap-native: %d 个 · stdlib-%s.imy: %d 个" % (len(BOOTSTRAP_SO), ABI, len(其余)))

    # 4. bootstrap-native/<abi>/java/chaquopy.so（java 桥接扩展）
    桥 = 一个(os.path.join(素材, "chaquopy-*-%s.so" % ABI))
    java目录 = os.path.join(启动目录, "java")
    os.makedirs(java目录)
    shutil.copy(桥, os.path.join(java目录, "chaquopy.so"))

    # 5. cacert.pem
    证 = 一个(os.path.join(素材, "cacert.pem"))
    shutil.copy(证, os.path.join(资产, "cacert.pem"))

    # 6. app.imy（你的 .py）
    打Zip目录(源码, os.path.join(资产, "app.imy"))

    # 6.5 requirements.imy（空的，但 AndroidPlatform.onStart 会去 sys.path 找它，必须有）
    with zipfile.ZipFile(os.path.join(资产, "requirements.imy"), "w"):
        pass

    # 7. lib/arm64-v8a/*.so
    with zipfile.ZipFile(原生) as z:
        for 名 in z.namelist():
            if 名.startswith("jniLibs/%s/" % ABI) and not 名.endswith("/"):
                短 = 名.split("/")[-1]
                with open(os.path.join(lib, 短), "wb") as f:
                    f.write(z.read(名))
    shutil.copy(一个(os.path.join(素材, "libchaquopy_java-*-%s.so" % ABI)),
                os.path.join(lib, "libchaquopy_java.so"))
    print("lib/%s: %d 个 .so" % (ABI, len(os.listdir(lib))))

    # 8. build.json（AndroidPlatform 启动时读，键是 asset 路径，值是 sha1）
    表 = {}
    for 根路径, _, 文件们 in os.walk(资产):
        for 名 in 文件们:
            p = os.path.join(根路径, 名)
            相对 = os.path.relpath(p, 资产).replace(os.sep, "/")
            if 相对 == "build.json":
                continue
            表[相对] = sha1(p)
    with open(os.path.join(资产, "build.json"), "w", encoding="utf-8") as f:
        json.dump({"python_version": pyver, "assets": 表, "extract_packages": []},
                  f, indent=4, ensure_ascii=False)
    print("build.json: %d 项" % len(表))


if __name__ == "__main__":
    main()
