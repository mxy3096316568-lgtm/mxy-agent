#!/data/data/com.termux/files/usr/bin/bash
# 阿里云 OSS 命令行，凭据在 ~/.aliyunoss
# 用法:
#   bash 阿里云OSS/oss.sh ls [前缀]            # 列文件
#   bash 阿里云OSS/oss.sh put <本地文件> [云端key]   # 上传（不给 key 就用文件名）
#   bash 阿里云OSS/oss.sh get <云端key> [本地路径]   # 下载（默认存 阿里云OSS/下载/）
#   bash 阿里云OSS/oss.sh rm <云端key>             # 删（可多个）
#   bash 阿里云OSS/oss.sh mkdir <前缀>            # 建空目录
#   bash 阿里云OSS/oss.sh size <云端key>          # 只打印远端字节数
#   bash 阿里云OSS/oss.sh sign <云端key> [秒数]   # 生成预签名下载链接（默认 3600 秒）
#   bash 阿里云OSS/oss.sh info                   # 看配置
exec python3 "$(dirname "$0")/oss.py" "$@"
