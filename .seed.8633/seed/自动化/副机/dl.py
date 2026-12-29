#!/usr/bin/env python3
# 副机下载用：系统 DNS 坏了（getaddrinfo 解析不了），自己用 UDP 问 223.5.5.5，
# 再直连 IP + SNI 校验证书，支持跳转和 Basic 认证。
# 用法: python3 dl.py <url> <本地文件> [user:pass]
import base64, socket, ssl, struct, sys, random, urllib.parse

def resolve(name, server=("223.5.5.5", 53)):
    if name.replace(".", "").isdigit():
        return name
    tid = random.randint(0, 65535)
    pkt = struct.pack(">HHHHHH", tid, 0x0100, 1, 0, 0, 0) + \
        b"".join(bytes([len(p)]) + p.encode() for p in name.split(".")) + b"\x00" + \
        struct.pack(">HH", 1, 1)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(4)
    s.sendto(pkt, server)
    d, _ = s.recvfrom(4096)
    i = 12
    while d[i] != 0:
        i += d[i] + 1
    i += 5
    an = struct.unpack(">H", d[6:8])[0]
    for _ in range(an):
        if d[i] & 0xC0 == 0xC0:
            i += 2
        else:
            while d[i] != 0:
                i += d[i] + 1
            i += 1
        typ, cls, ttl, rdlen = struct.unpack(">HHIH", d[i:i + 10])
        i += 10
        if typ == 1 and rdlen == 4:
            return socket.inet_ntoa(d[i:i + 4])
        i += rdlen
    raise RuntimeError("解析失败: " + name)

def get(url, out, auth=None, depth=0):
    if depth > 5:
        raise RuntimeError("跳转太多")
    u = urllib.parse.urlsplit(url)
    host = u.hostname
    ip = resolve(host)
    ctx = ssl.create_default_context()
    raw = socket.create_connection((ip, u.port or 443), timeout=30)
    s = ctx.wrap_socket(raw, server_hostname=host)
    path = u.path + ("?" + u.query if u.query else "")
    hdr = "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\nUser-Agent: curl/8\r\n" % (path, host)
    if auth:
        hdr += "Authorization: Basic %s\r\n" % base64.b64encode(auth.encode()).decode()
    s.sendall((hdr + "\r\n").encode())
    buf = b""
    while b"\r\n\r\n" not in buf:
        c = s.recv(65536)
        if not c:
            break
        buf += c
    head, rest = buf.split(b"\r\n\r\n", 1)
    lines = head.decode("latin1").split("\r\n")
    code = int(lines[0].split()[1])
    hs = {}
    for l in lines[1:]:
        if ":" in l:
            k, v = l.split(":", 1)
            hs[k.strip().lower()] = v.strip()
    if code in (301, 302, 303, 307, 308) and "location" in hs:
        s.close()
        return get(urllib.parse.urljoin(url, hs["location"]), out, auth, depth + 1)
    if code != 200:
        s.close()
        raise RuntimeError("HTTP %d" % code)
    total = int(hs.get("content-length", 0))
    n = 0
    with open(out, "wb") as f:
        f.write(rest)
        n += len(rest)
        while True:
            c = s.recv(1 << 16)
            if not c:
                break
            f.write(c)
            n += len(c)
            if total and n % (1 << 20) < len(c):
                print("  %d%%" % (n * 100 // total), flush=True)
    s.close()
    print("完成 %d 字节" % n)

if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("用法: dl.py <url> <本地文件> [user:pass]")
        sys.exit(2)
    get(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
