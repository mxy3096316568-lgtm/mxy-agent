<!-- 描述：阿里云 OSS 云盘中转（现用）—— ls/put/get/rm/mkdir/size/sign 用法、费用；要传/取云端文件前读 -->
# 阿里云 OSS（现用的云盘中转）

> 2026-12-20 起也配了 rclone 远端 `oss:`（`~/.config/rclone/rclone.conf`，读 `~/.aliyunoss` 生成），可 `rclone lsf oss:mxy676 -R` / `rclone copy` 整目录（shell 逐条 ops.sh 不适用时用它）。FUSE 挂载不可用：`/dev/fuse` 被 SELinux 挡、root 闸门守护没在跑。

- 桶 `mxy676`，Endpoint `oss-cn-hangzhou.aliyuncs.com`（华东1 杭州）
- 2026-12-18 00:39 搬迁完毕，桶里 17 个对象：`部署/` 9 个（含 8.4.48/49/50、工作区 zip 345MB、安卓 apk 开发文档 240MB、两个模板离线包）、`副机/上传/` 6 个、`配置/阿里云OSS-连接参数.txt`、根目录还有一个历史遗留的 `mxy-c-8.4.50.sh`
- **内网 Endpoint 用不了**：`oss-cn-hangzhou-internal.aliyuncs.com` 能解析出 `__TAILSCALE_IP__ / __TAILSCALE_IP__`，但手机在公网上，curl 20 秒超时（2026-12-18 实测）。内网免流量只对同地域的阿里云 ECS 有效，所以只能用外网 Endpoint。上传不收流量费，下载收（夜间 0.25 / 白天 0.5 元每 GB）
- 凭据 `~/.aliyunoss`（600）：`OSS_BUCKET / OSS_REGION / OSS_ENDPOINT / ALIYUN_AK / ALIYUN_SK`
- 脚本 `阿里云OSS/oss.sh`（exec `阿里云OSS/oss.py`，纯标准库 HMAC-SHA1 签名 + curl，不依赖 ossutil）

```bash
bash 阿里云OSS/oss.sh ls [前缀]
bash 阿里云OSS/oss.sh put <本地文件> [云端key]     # 不给 key 用文件名
bash 阿里云OSS/oss.sh get <云端key> [本地路径]     # 默认存 阿里云OSS/下载/
bash 阿里云OSS/oss.sh rm <云端key> [...]
bash 阿里云OSS/oss.sh mkdir <前缀>
bash 阿里云OSS/oss.sh size <云端key>               # 只打印字节数（HEAD）
bash 阿里云OSS/oss.sh sign <云端key> [秒数]        # 预签名 GET 链接，默认 3600 秒
bash 阿里云OSS/oss.sh info
```

- 目录约定：`部署/`（内核包、部署.txt、模板离线包、工作区 zip）、`副机/上传/`、`副机/下载/`
- 预签名链接只能 GET，用 `curl -I`（HEAD）会 403，属正常
- 费用：存储 0.12 元/GB/月（已买 9 元 40G/年资源包）；外网流出流量 00:00–08:00 0.25 元/GB，08:00–24:00 0.50 元/GB → 大文件尽量夜里传
- 桶的 ACL 应为「私有」，不要设公共读写

## 谁在用

- `自动化/内核打包/发版.sh`：`DAV=$WS/阿里云OSS/oss.sh`，`REMOTE_DIR=部署`，校验用 `oss.sh size`
- `自动化/副机/传云.sh`：put 到 `副机/上传/`，再 `oss.sh sign` 出链接让副机 `~/dl.py` 下
- 旧 123 云盘（`123云盘/dav.sh`）保留但不再接线
