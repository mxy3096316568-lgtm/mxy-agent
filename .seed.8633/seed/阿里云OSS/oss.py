#!/usr/bin/env python3
# 阿里云 OSS 命令行（只用标准库 + curl），凭据在 ~/.aliyunoss
# 用法见 oss.sh 头部注释
import base64, hashlib, hmac, os, subprocess, sys, tempfile, time
import xml.etree.ElementTree as ET
from email.utils import formatdate
from urllib.parse import quote

CONF = os.path.expanduser("~/.aliyunoss")
HERE = os.path.dirname(os.path.abspath(__file__))


def conf():
    c = {}
    with open(CONF, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, _, v = line.partition("=")
            c[k.strip()] = v.strip()
    return c


def human(n):
    for u in ("B", "KB", "MB", "GB"):
        if n < 1024 or u == "GB":
            return ("%d%s" % (n, u)) if u == "B" else ("%.1f%s" % (n, u))
        n = n / 1024.0
    return str(n)


def sign(c, method, key, date, ctype):
    sts = "\n".join([method, "", ctype, date, "/" + c["OSS_BUCKET"] + "/" + key])
    mac = hmac.new(c["ALIYUN_SK"].encode(), sts.encode("utf-8"), hashlib.sha1).digest()
    return "OSS %s:%s" % (c["ALIYUN_AK"], base64.b64encode(mac).decode())


def req(c, method, key, query="", src=None, dst=None, empty=False):
    """返回响应体 bytes（dst 给了就写文件，返回 b''）"""
    ctype = "application/octet-stream" if (src or empty) else ""
    date = formatdate(usegmt=True)
    auth = sign(c, method, key, date, ctype)
    url = "https://%s.%s/%s" % (c["OSS_BUCKET"], c["OSS_ENDPOINT"], quote(key, safe="/"))
    if query:
        url += "?" + query
    tmp = tempfile.mkdtemp(prefix="oss-")
    body = os.path.join(tmp, "body")
    cmd = ["curl", "-sS", "--connect-timeout", "20", "-X", method,
           "-H", "Date: " + date, "-H", "Authorization: " + auth]
    if ctype:
        cmd += ["-H", "Content-Type: " + ctype]
    if src:
        cmd += ["-T", src]
    if empty:
        cmd += ["--data-binary", "", "-H", "Content-Length: 0"]
    cmd += ["-o", dst or body, "-w", "%{http_code}", url]
    r = subprocess.run(cmd, capture_output=True)
    code = r.stdout.decode().strip()
    if r.returncode != 0:
        sys.exit("curl 失败: " + r.stderr.decode("utf-8", "replace"))
    if code not in ("200", "204", "206"):
        msg = ""
        if not dst and os.path.exists(body):
            msg = open(body, encoding="utf-8", errors="replace").read()[:400]
        sys.exit("OSS 报错 HTTP %s: %s" % (code, msg))
    if dst:
        return b""
    return open(body, "rb").read() if os.path.exists(body) else b""


def cmd_ls(c, args):
    prefix = args[0] if args else ""
    marker, total = "", 0
    while True:
        q = "max-keys=1000&prefix=" + quote(prefix)
        if marker:
            q += "&marker=" + quote(marker)
        root = ET.fromstring(req(c, "GET", "", q))
        for el in root.iter():
            if "}" in el.tag:
                el.tag = el.tag.split("}", 1)[1]
        for ct in root.findall("Contents"):
            k = ct.findtext("Key") or ""
            sz = int(ct.findtext("Size") or 0)
            print("%10s  %s" % (human(sz), k))
            total += 1
        if root.findtext("IsTruncated") == "true":
            marker = root.findtext("NextMarker") or ""
            if not marker:
                break
        else:
            break
    print("共 %d 个" % total)


def cmd_put(c, args):
    if not args:
        sys.exit("用法: put <本地文件> [云端key]")
    src = args[0]
    key = args[1] if len(args) > 1 else os.path.basename(src)
    if not os.path.isfile(src):
        sys.exit("找不到文件: " + src)
    req(c, "PUT", key, src=src)
    print("已上传 %s -> %s (%s)" % (src, key, human(os.path.getsize(src))))


def cmd_get(c, args):
    if not args:
        sys.exit("用法: get <云端key> [本地路径]")
    key = args[0]
    dst = args[1] if len(args) > 1 else os.path.join(HERE, "下载", os.path.basename(key))
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    req(c, "GET", key, dst=dst)
    print("已下载 %s -> %s (%s)" % (key, dst, human(os.path.getsize(dst))))


def cmd_rm(c, args):
    if not args:
        sys.exit("用法: rm <云端key> [...]")
    for k in args:
        req(c, "DELETE", k)
        print("已删除 " + k)


def cmd_mkdir(c, args):
    if not args:
        sys.exit("用法: mkdir <前缀>")
    k = args[0].rstrip("/") + "/"
    req(c, "PUT", k, empty=True)
    print("已建目录 " + k)


def cmd_size(c, args):
    """HEAD 拿远端字节数，打印纯数字（给脚本用）"""
    if not args:
        sys.exit("用法: size <云端key>")
    key = args[0]
    date = formatdate(usegmt=True)
    auth = sign(c, "HEAD", key, date, "")
    url = "https://%s.%s/%s" % (c["OSS_BUCKET"], c["OSS_ENDPOINT"], quote(key, safe="/"))
    r = subprocess.run(["curl", "-sSI", "--connect-timeout", "20", "-X", "HEAD",
                        "-H", "Date: " + date, "-H", "Authorization: " + auth, url],
                       capture_output=True)
    head = r.stdout.decode("utf-8", "replace")
    lines = head.splitlines()
    if not lines or " 200 " not in lines[0]:
        sys.exit("取不到: " + (lines[0] if lines else "无响应"))
    for line in lines:
        if line.lower().startswith("content-length:"):
            print(line.split(":", 1)[1].strip())
            return
    sys.exit("响应里没有 Content-Length")


def cmd_sign(c, args):
    """生成预签名下载链接（默认 1 小时有效）：sign <云端key> [有效秒数]"""
    if not args:
        sys.exit("用法: sign <云端key> [有效秒数]")
    key = args[0]
    exp = int(args[1]) if len(args) > 1 else 3600
    expires = str(int(time.time()) + exp)
    sts = "GET\n\n\n%s\n/%s/%s" % (expires, c["OSS_BUCKET"], key)
    mac = hmac.new(c["ALIYUN_SK"].encode(), sts.encode("utf-8"), hashlib.sha1).digest()
    sig = quote(base64.b64encode(mac).decode(), safe="")
    url = "https://%s.%s/%s?OSSAccessKeyId=%s&Expires=%s&Signature=%s" % (
        c["OSS_BUCKET"], c["OSS_ENDPOINT"], quote(key, safe="/"),
        quote(c["ALIYUN_AK"], safe=""), expires, sig)
    print(url)


def cmd_info(c, _args):
    print("Bucket   :", c["OSS_BUCKET"])
    print("Endpoint :", c["OSS_ENDPOINT"])
    print("AccessKey:", c["ALIYUN_AK"][:8] + "…" + c["ALIYUN_AK"][-4:])
    print("Secret   :", "已存 ~/.aliyunoss (600)")


def main():
    if len(sys.argv) < 2:
        sys.exit("用法: oss.sh ls|get|put|rm|mkdir|info ...")
    fn = {"ls": cmd_ls, "get": cmd_get, "put": cmd_put, "rm": cmd_rm,
          "mkdir": cmd_mkdir, "info": cmd_info, "size": cmd_size,
          "sign": cmd_sign}.get(sys.argv[1])
    if not fn:
        sys.exit("不认识的动作: " + sys.argv[1])
    fn(conf(), sys.argv[2:])


if __name__ == "__main__":
    main()
