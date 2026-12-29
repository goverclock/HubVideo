<!--
SPDX-FileCopyrightText: 2026 goverclock
SPDX-License-Identifier: LicenseRef-MITNC-1.0
-->

# HubVideo for Switch

这是可在 Switch 原系统运行的 Hub 视频客户端。它使用 [NXMP 0.9.3](https://github.com/proconsule/nxmp/releases/tag/v0.9.3) 的播放器，并在网络列表中预先填好 **Hub** 片库。Windows 端从手机 Hub 正在使用的 `hubshare` 目录读取原始 MP4。Switch 和电脑需在同一局域网。目录和视频由电脑直接提供，手机端和香橙派的原有服务继续独立运行。

## 安装与播放

1. 安装 `NSP/Hub-Video-1.0.4.nsp`，然后从 Switch HOME 菜单打开 **HubVideo**。使用早期 NRO 版时，从安装包把 `switch` 文件夹复制到 microSD 卡根目录，再从 Homebrew Menu 的应用模式运行。
2. 在电脑运行 `Start-HubVideo.ps1`，保持电脑开机。客户端按构建时的电脑内网地址连接。换地址后需重建包或更新本机与卡上的地址。
3. 打开 **网络**，在 NSP 版选择 **Hub - LAN**，在早期 NRO 版选择 **Hub**。进入文件夹后按 A 播放。
4. 播放器支持手柄、触屏、跳转和本机续播。NSP 版将进度保存在 SD 卡的 `config/HubVideo/history.db`，早期 NRO 版使用 `switch/HubVideo/history.db`。手机端的进度保存在手机上。首次使用时可在主机上确认手柄和触屏手势。

## 构建和验证

用 Python 3.12 从上级工作目录运行以下命令。示例的局域网配置适合当前电脑，其他设备请填写自身地址。

```powershell
python Hub-Switch/make_client.py --player .hub-switch-build/nxmp-0.9.3.zip --config .hub-switch-build/hub-video.local.json --library "$env:USERPROFILE/Desktop/hubshare" --bind 192.168.0.102 --subnet 192.168.0.0/24 --out Hub-Video-Switch-1.0.0.zip
python -m unittest discover -s Hub-Switch -p test_hub.py
```

生成包和电脑配置包含相同的随机片库访问码，请仅在自己的设备间使用。连接使用局域网 HTTP。媒体服务只提供可访问目录里的 MP4，支持分段读取，拒绝链接和父目录跳转。移动网络和跨网访问留待后续接入现有 Hub 协议。

播放器与解码器来源见 [NXMP.md](NXMP.md)。

本目录的独立电脑端服务和文档采用 [MIT + NO CLAUDE 1.0](LICENSE-MITNC-1.0)。客户端打包工具和第三方组件除外，详见[许可范围](../README.md#来源与许可)。
