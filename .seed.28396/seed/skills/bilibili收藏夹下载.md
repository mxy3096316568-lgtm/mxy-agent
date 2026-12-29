# Bilibili 收藏夹视频下载

来源：魔搭技能中心 `hhjinhh/bilibili_favorites_download`（https://github.com/hhjin/bilibili-favorites-downloader）

**正文和脚本在**：`skills/第三方技能/bilibili收藏夹下载/`
- `SKILL.md` —— 完整说明书
- `scripts/download_favorites.py` —— 真正干活的脚本（324 行，纯标准库）

## 什么时候用

用户说「下 B 站收藏」「备份收藏夹」「把收藏的视频存下来」时。

## 怎么用

```bash
python3 skills/第三方技能/bilibili收藏夹下载/scripts/download_favorites.py \
  --url "https://space.bilibili.com/<用户ID>/favlist?fid=<收藏夹ID>" \
  --list-only
```

常用参数：`--url` / `--fid` / `--size-limit`（MB，默认 500）/ `--max-download N` / `--output` 输出目录（默认 `~/Downloads/bilibili_favorites/`）/ `--list-only` 只列不下载

**先 `--list-only` 给用户看清单，确认了再下。**

## 前置

- 依赖 `yt-dlp`：本机还没装 → `pip install yt-dlp`；`ffmpeg` 已有
- 只支持公开收藏夹，私密的不行（脚本不带登录）

## 安全审查（已做）

无 eval / base64 / 外发数据 / 读 ~/.ssh，不索要 cookie，只访问 bilibili.com 和 api.bilibili.com，只调 yt-dlp。
