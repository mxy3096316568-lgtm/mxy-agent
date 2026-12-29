# Linux 小主机折腾计划

> 记于 2026-12-23。买来之后照这份走。

## 一、买什么

候选：淘宝「RK3528 数码管显示 5G WIFI 低功耗 Ubuntu 小主机」**4+64G 约 300 元**（另有 2+16G 249 起）。

- 芯片 RK3528：4×Cortex-A53（1.5~2.0GHz）+ Mali-450/G45 核显，无风扇，功耗约 5W
- 性能：约等于十年前的中端安卓机，跟你现在这台手机比**更慢**（大概三分之一到五分之一）
- 该机型标了 5G WiFi（买之前确认详情页写没写 WiFi）

**买前必问卖家两句：**
1. Ubuntu 下 WiFi 能不能用？（很多盒子 WiFi 芯片在 Armbian/Ubuntu 内核里没驱动，安卓能用≠Linux 能用）
2. 能不能刷社区 Armbian / mainline 内核？固件是不是厂商改的老内核？

**选版本：服务器版（Server）**
- 服务器版 = 只有命令行，SSH 操作，内存占用低（4G 内存剩 3G）
- 桌面版 = 装了 XFCE/LXDE，开图形界面能看窗口，但 Mali-450 + 4G 会很卡
- 「Linux 或安卓」= 刷机时二选一，不是双系统同时装
- 建议先服务器版，要图形界面以后自己 `apt install xfce4`

**平替对比**：N100 迷你机（500 左右，x86 4核 6W）没有驱动问题，能真开桌面。只挂服务/折腾 → RK3528 够；当小电脑 → N100。

## 二、为什么买（用户原话的意思）

- 主要要一个**永远在线、随时能让 AI 进去干活的「操作空间」**，不是要一台电脑
- 对纯 Linux、底层硬件有心理洁癖：手机上是 proot 套壳，权限/路径/dev 都残缺（ps：手机上 proot-distro 那个 Debian 不是模拟，是原生 ARM 指令，无 QEMU 翻译；差别在 systemd、/dev、内核驱动、GPIO/UART 这些）
- 看看视频、浏览网页就行，不玩游戏
- 300 块不贵

## 三、买来能干什么

- 24 小时挂机跑脚本/定时任务（备份、抓数据、发通知），不依赖手机开机
- 下载机：`aria2c` 挂几天拉 120G 的包
- 文件服务器 / 内网网盘
- 小机器人、监控（B站监控之类）
- 不关机的 Git 仓库
- 完整 Linux：systemd、apt、/dev 完整、GPIO/UART/I2C 能碰真硬件
- 不能：开桌面流畅用、编译大项目、跑 AI、Godot 3D

## 四、外网 SSH 怎么连（家里 WiFi 内网 → 外面）

**首选 Tailscale**（副机已在用，账号同一个）：
- 盒子上：`curl -fsSL https://tailscale.com/install.sh | sh` → `sudo tailscale up`
- 输出的链接手机浏览器打开登录
- Linux 版还能 `tailscale up --ssh`（自带 SSH，不用另开 sshd）、可配 `--advertise-exit-node`
- 免费 20 台设备；打洞直连，不用公网 IP、不用改路由器
- 之后任何网络下 `ssh 用户@100.x.x.x` 直连

备选：
- frp / Cloudflare Tunnel（要中转服务器，慢点）
- 家里有 IPv6 + DDNS 直连（手机外面不一定有 IPv6）

注意：**手机上（副机）跑不了 Linux 版 Tailscale**——要 /dev/net/tun + 改路由，proot 里不给，安卓内核也不一定有 tun。副机继续用安卓 App 版就对了。

## 五、两个待定问题（买来再定）

1. **AI 框架搬到盒子上还是只用 SSH 连？**
   - 框架（mxy-c）是长在 Termux + 安卓上的：通知、剪贴板、开应用、看电量、看屏都是 Termux-API，搬去 Ubuntu ARM 会整块没了
   - 命令行能力（读写文件、跑 Python、联网查、执行命令）能活
   - 需要先看内核代码有多少 Termux 依赖，再决定搬多少
2. 电源/散热放哪、要不要配 USB 转网口（只有百兆网口）、要不要挂硬盘

## 六、相关背景速查

- 现用部署包：`/sdcard/MXY/部署包/mxy-c-9.0.5.sh`（58M），硬盘 `/storage/6BFB-5901/mxy agent/` 也有一份 + 工作区备份
- 新手机部署：把 `mxy-c-9.0.5.sh` 拷到 `/sdcard/csagent/` 下，Termux 里 `bash /sdcard/csagent/mxy-c-9.0.5.sh`
- 副机 iQOO Z5：Tailscale __PEER_IP__，SSH 2223（`ssh -p 2223 __PEER_IP__`），root 可用
- 那天 SSD（范想 S500 512G）已重做成单分区 exFAT，卷标 SSD，UUID 6BFB-5901，挂 `/storage/6BFB-5901`；手机 USB 2.0 实测 ~37MB/s

## 六、玩法清单（2026-12-23 记）

硬件瓶颈先记住：4×A53 + 4G 内存 + 无 GPU 加速 → 能长跑小服务，跑不动大模型/Blender/大编译。

**A. 让框架有个家**
- 把 MXY 框架装到盒子上（能跑的都是命令行类：读写文件、跑 Python、联网；通知/剪贴板/看电量这些安卓接口没了）
- 一直在线，随时 SSH 进去说话

**B. 文件与备份**
- NAS：Samba / WebDAV / SFTP 共享固态+机械盘（家里 WiFi 千兆跑满；外网受带宽上行限制）
- Syncthing：手机↔盒子↔电脑 自动同步文件夹
- 定时备份（cron），家里各设备的备份仓库

**C. 下载与媒体**
- aria2 / qBittorrent 下载机，24 小时挂着
- Jellyfin **服务端**（放电影；盒子自己播不动，手机/电脑/电视播）
- DLNA 投屏到电视
- 看视频、浏览网页（桌面版接显示器）

**D. 网络**
- Tailscale / ZeroTier 组网，外网 SSH
- AdGuard Home：家里 DNS 去广告
- 内网 DNS、旁路由、代理
- 内网穿透中转（frp，如果某天需要公网）

**E. 自动化与提醒**
- 定时抓网页（价格、天气、热搜）、发现变化推通知到手机
- 状态监控：硬盘温度/SMART、机器负载、断电告警
- 挂机脚本、定时任务中心

**F. 自建小服务**
- 密码库 Vaultwarden
- 照片备份 Immich（4G 内存偏紧，可试）
- 博客/静态网站（Hugo）
- 自建 Git（Gitea），把给你写的东西都存一份
- 笔记（Memos）、RSS 阅读器（FreshRSS）、Telegram/QQ 机器人
- 数据库练手：Postgres/MySQL/Redis

**G. 折腾学习**
- Docker 随便玩，装坏了刷镜像
- MQTT + 传感器（看板子有没有 GPIO/I2C 引出）
- Minecraft 小服（A53 带得动几个人，别指望人多）
- Linux 本身：systemd、网络、权限，真的学一遍
