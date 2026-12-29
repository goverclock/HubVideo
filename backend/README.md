<!--
SPDX-FileCopyrightText: 2026 goverclock
SPDX-License-Identifier: LicenseRef-MITNC-1.0
-->

# HubVideo 从安装到播放

前端是 Switch 上的 HubVideo，后端运行在存放视频的电脑或服务器上。可以先用一段自己的 MP4 验证播放，再导入完整片库。无需作者的服务器、账号或密钥。

| 我想做什么 | 从哪开始 | 需要什么 |
| --- | --- | --- |
| 只在 Switch 上看本地视频 | 第 1 节 | SD 卡和客户端 |
| 在电脑旁看片，不买域名 | 第 1、2 节 | 支持移动热点的 Windows 电脑 |
| 在外面看片，几台设备共享进度 | 第 1、3、4、5 节 | 能运行 Python 的主机、Switch 可访问的 HTTPS 地址 |
| 额外启用 WebRTC 直传或相册备份 | 第 6 节 | 各自的可选依赖和网络条件 |

## 1. 安装前端

已有可信的 `HubVideo.nro` 可以直接复制。仓库只分发源码，构建需要 Git 子模块。下列命令在准备好 devkitPro 的终端中运行。如果已经拿到了完整本地仓库，直接从 `git submodule` 那行开始。

```sh
git clone --recurse-submodules https://github.com/goverclock/HubVideo.git
cd HubVideo
git submodule update --init --recursive
git submodule status --recursive
```

若输出行首有 `-`，子模块尚未就绪。先按[上游本地编译说明](../README.upstream.md#本地编译)安装 devkitA64、libnx、Switch 的 GLFW、WebP、curl、CMake，以及**支持网络播放的 FFmpeg 和 mpv**。只使用其中的依赖安装步骤。构建本项目时使用下列目标，需 Python 3.11+、可用的 `DEVKITPRO` 和 `DEVKITA64`。

```sh
cmake -S . -B out/switch -DPLATFORM_SWITCH=ON -DCMAKE_BUILD_TYPE=Release -DDISABLE_OPENCC=ON -DBRLS_UNITY_BUILD=ON -DCMAKE_UNITY_BUILD_BATCH_SIZE=12
cmake --build out/switch --target HubVideo.nro --parallel 4
```

这个版本支持 HTTPS 和电脑热点。需要 WebRTC 时按[完整构建说明](../README.md#构建-switch-客户端)添加直传依赖并重新构建。

1. 将 `out/switch/HubVideo.nro` 复制到 SD 卡的 `/switch/HubVideo/HubVideo.nro`。请用能运行自制软件的 Switch，以完整应用模式启动，避免小程序模式的内存限制。
2. 先不配对，放一个视频到 `/config/HubVideo/media/旅行/01.mp4`，重新打开应用。远程目录不可用时，片库会列出本地视频。即使显示「片库离线」也能选中视频按 **A** 播放。在线目录成功加载时以在线列表为准。
3. 按 **B** 返回。再次打开时 **A** 续播，**Y** 从头播放。更多操作见[手柄说明](../HUB.md)。下文所有 SD 卡路径从卡根目录开始。

## 2. Windows 热点直传（无域名）

电脑只需仓库中的 `Hub-Switch` 目录及其 `source` 子目录。使用 Python 3.12，在仓库根目录打开 PowerShell。将片库改为自己的专用目录，不要选择用户主目录、源码目录或包含个人文档的目录。

```powershell
$Library = "$HOME\HubMedia"
New-Item -ItemType Directory -Force $Library | Out-Null
py -3.12 -m venv backend\.venv
$Python = (Resolve-Path backend\.venv\Scripts\python.exe).Path
& $Python -m pip install cryptography
```

将视频放进 `HubMedia`，例如 `旅行\01.mp4`。打开 Windows 移动热点，确认电脑热点网卡的 IPv4 为 `192.168.137.1`，在同一窗口运行以下命令并保持窗口开启。

```powershell
.\Hub-Switch\Start-HubHotspot.ps1 -Library $Library -Python $Python
```

若本机策略不允许运行脚本，等效 Python 命令为 `& $Python Hub-Switch/hub_hotspot.py --library $Library --source-tools Hub-Switch/source --state .HubVideo-build/hotspot`。首次索引会读取原片计算 SHA-256。等待输出 `Hub Hotspot listening`。

只将 `.HubVideo-build/hotspot/switch/` 下的 `hotspot.json` 和 `hotspot-ca.pem` 复制到 SD 卡 `/config/HubVideo/`。私钥留在电脑。Switch 加入该热点，打开 HubVideo，在片库按 **ZR**，选择一集按 **A**；按 **X** 可缓存原片。如有必要，仅允许热点子网访问 TCP 17832。热点模式有独立配对，不能用普通媒体密钥代替。跨设备进度需要另配第 3～5 节的接口。

## 3. 独立媒体后端

只需一台主机。路径为 Switch → HTTPS 入口 → 本机 `127.0.0.1:17834` → 只读片库。保留 `backend/` 和同级 `Hub-Switch/source/` 的相对目录。后端不依赖个人版 Hub、SSH、香橙派或额外数据库。以下操作从仓库根目录开始。

### Windows PowerShell

```powershell
$Library = "$HOME\HubMedia"
$State = "$env:LOCALAPPDATA\HubVideoServer"
New-Item -ItemType Directory -Force $Library | Out-Null
py -3.12 -m venv backend\.venv
$Python = (Resolve-Path backend\.venv\Scripts\python.exe).Path
& $Python -m pip install -r backend/requirements.txt
& $Python backend/server.py --state $State init
```

把至少一个非空 MP4 放入片库。首次启动执行下列命令，后续只需在仓库根目录运行这一行。

```powershell
backend\.venv\Scripts\python.exe backend/server.py --state "$env:LOCALAPPDATA\HubVideoServer" serve --library "$HOME\HubMedia"
```

### Linux

使用带 venv 的 Python 3.12。以下为普通用户前台运行方式。需要系统服务时改用第 7 节，避免两份进程争用端口。

```sh
mkdir -p "$HOME/HubMedia"
python3.12 -m venv backend/.venv
. backend/.venv/bin/activate
python -m pip install -r backend/requirements.txt
python backend/server.py --state "$HOME/.local/share/hubvideo" init
python backend/server.py --state "$HOME/.local/share/hubvideo" serve --library "$HOME/HubMedia"
```

`init` 只运行一次，生成随机 `media.key`，遇到已有文件会拒绝覆盖。状态目录和片库必须分开。首轮扫描完成才会开始监听，之后约每 10 秒重新检查。视频以内容哈希标识，相同内容的多个副本只列出一次。图片按目录浏览，例如 `漫画/第一话/001.png`。只放准备共享的文件，避免符号链接、目录联接和无关的个人文件。所有持钥设备共用同一片库和观看记录，互不信任的用户应使用独立实例。

### 先在服务器本机验收

另开终端进入仓库。Windows 使用下列命令。

```powershell
backend\.venv\Scripts\python.exe backend/verify.py --state "$env:LOCALAPPDATA\HubVideoServer"
```

Linux 使用 `backend/.venv/bin/python backend/verify.py --state "$HOME/.local/share/hubvideo"`。预期看到视频数大于零和 `Range OK`。工具检查无密钥访问是否返回 401、带密钥能否读取目录和进度、能否读取首个视频的第一个字节。不会打印密钥、片名或修改进度。

## 4. 配置 HTTPS 入口

Switch 需要 HTTPS 和受信任的证书。普通接口使用应用自带的 CA 包，不接受直接填入回环 HTTP 地址。没有可用公网入口可先用第 2 节。

- **已有 HTTPS 隧道**：将自己的域名转发到同机 `http://127.0.0.1:17834`，原样保留路径、Authorization、Range 和 Content-Range，关闭页面缓存、访问插页和重定向。无需对外开放 17834。
- **有域名和公网地址**：将域名解析到服务器，确保外部能访问 TCP 80、443；在路由器后则转发到该主机。安装 Caddy 2，将 [Caddyfile.example](Caddyfile.example) 复制为 `backend/Caddyfile`，将 `media.example.com` 改为自己的域名。执行 `caddy validate --config backend/Caddyfile --adapter caddyfile`，再执行 `caddy run --config backend/Caddyfile --adapter caddyfile`。已有 Caddy 服务可把示例站点块加入原配置后验证并重载。不要把片库、配对目录或仓库设成静态网站根目录。

最终接口地址形如 `https://media.example.com/media-api/v1/`，不要漏掉路径。使用第 3 节的验收命令，末尾再追加你的完整 HTTPS 接口地址。只在确认该域名属于自己且指向正确的服务器后才带密钥测试。根路径 404 是正常现象。

## 5. 配对 Switch

选一种方法。电脑端的私钥、数据库和 `media.key` 均无需复制到 Switch。

**文件配对**。在仓库根目录执行对应命令，先把示例域名替换为自己的域名。目标文件存在时拒绝覆盖。

```powershell
backend\.venv\Scripts\python.exe backend/server.py --state "$env:LOCALAPPDATA\HubVideoServer" pair https://media.example.com/media-api/v1/ "$env:LOCALAPPDATA\HubVideoServer\media-api.json"
```

```sh
backend/.venv/bin/python backend/server.py --state "$HOME/.local/share/hubvideo" pair https://media.example.com/media-api/v1/ "$HOME/.local/share/hubvideo/media-api.json"
```

关闭应用，将生成的 `media-api.json` 私下复制到 `/config/HubVideo/media-api.json`。该文件含访问密钥，妥善保管。重启应用。

**手动配对**。在「连接设置」先填写完整 HTTPS 接口地址，再填写 `media.key` 的单行内容，选「测试并保存」。修改地址会清空已填密钥。

**端到端验收**。先断开专用电脑热点，避免热点优先。片库按 **ZR**，选一集按 **A**，拖动时间轴检查跳转。退出播放后按 **X** 缓存，完成后断网试播。两台设备共用同一后端时，第一台播放一段后返回片库并保持联网，第二台重新打开片库检查进度。两端校准系统时间，服务端按视频 ID 保留时间戳较新的记录。列表最多返回最近 400 条，指定 ID 可单独查询。

## 6. 可选功能

**WebRTC 直传**。前端须按完整构建步骤启用 WebRTC。停止服务，用同一个虚拟环境执行 `python -m pip install -r backend/requirements-direct.txt`，再在 `serve --library ...` 后追加 `--direct`。Windows 请用 `backend\.venv\Scripts\python.exe` 代替 python。此模式使用外部 STUN 探测地址，连接协商会交换候选网络地址，仅给可信设备使用。最多同时 4 个会话，单次请求最多 32 MiB，空闲约 120 秒回收。网络不支持 UDP 穿透时仍可走 HTTPS。未启用时 `/connect` 返回 501，单路、双路直连测速不可用。客户端中的「cpolar 中转」表示当前 HTTPS 路径，不要求特定厂商。

**相册备份**。此功能在电脑局域网运行，和公网只读 API 分开。按第 2 节生成并复制热点配对文件。在第二个 PowerShell 窗口执行以下命令，备份目录与公开片库分开。

```powershell
New-Item -ItemType Directory -Force "$HOME\SwitchBackup" | Out-Null
backend\.venv\Scripts\python.exe -m pip install Pillow cryptography
backend\.venv\Scripts\python.exe Hub-Switch/hub_screenshots.py --library "$HOME\SwitchBackup" --state .HubVideo-build/hotspot
```

电脑与 Switch 加入同一可信局域网，允许该网络的 UDP 和 TCP 17833，勿将相册端口映射到公网。连接设置按 **ZR**，检查 `SwitchBackup/SwitchGallery`。详见[相册说明](../HUB.md#switch-相册自动备份)。

## 7. Linux 开机启动、维护与排错

[systemd 模板](hubvideo.service) 使用独立系统用户。先将仓库置于 `/opt/HubVideo`，按第 3 节在该路径创建虚拟环境并安装依赖。以下假定系统有 useradd，使用全新专用目录，已有账号或密钥时跳过对应创建步骤。

```sh
cd /opt/HubVideo
sudo useradd --system --user-group --home-dir /var/lib/hubvideo --shell /usr/sbin/nologin hubvideo
sudo install -d -m 0700 -o hubvideo -g hubvideo /var/lib/hubvideo
sudo install -d -m 0750 -o root -g hubvideo /srv/hubvideo
sudo -u hubvideo backend/.venv/bin/python -B backend/server.py --state /var/lib/hubvideo init
sudo install -m 0644 backend/hubvideo.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now hubvideo.service
sudo systemctl status hubvideo.service
sudo -u hubvideo backend/.venv/bin/python -B backend/verify.py --state /var/lib/hubvideo
```

将片源放到 `/srv/hubvideo` 并授予 hubvideo 用户读取和遍历权限后再验收。配对时同样用 `sudo -u hubvideo` 运行，状态和配对文件放在 `/var/lib/hubvideo`，继续第 4、5 节。排查用 `sudo journalctl -u hubvideo.service -n 30`。服务模板无法读取家目录。如需换目录，同时调整权限和 ExecStart。

| 现象 | 先检查 |
| --- | --- |
| 连接失败或 404 | 确认 HTTPS 域名、端口、路径和证书链。先做本机验收，再做公网验收。 |
| 401 | 密钥是否与当前状态目录匹配，代理是否保留 Authorization。 |
| 片库为空 | 目录权限、扩展名、文件是否为空，等待索引完成后按 ZR。 |
| 能看目录但拖动失败 | 验收脚本应收到 206。检查代理是否改写 Range，文件是否仍在复制中。 |
| 图片不显示 | 使用解压的图片目录，单张不超过 64 MiB、3200 万像素。 |
| 切换后看不到进度 | 两端需使用相同内容和后端。热点配对本身不提供进度接口。 |

升级前停止进程，私下备份状态目录中的 `media.key` 和 `progress.sqlite3`。密钥遗失时停止服务，移走旧密钥和配对文件，重新执行 init、启动服务并重新配对所有设备。不要将任何运行目录、生成的证书、密钥、数据库、截图备份或真实媒体提交到 Git。

## 接口与测试

所有路由在 `/media-api/v1/` 下，使用 `Authorization: Bearer <媒体密钥>`。基础模式没有媒体写入、删除或管理员接口。

| 方法与路径 | 用途 |
| --- | --- |
| GET videos | SHA-256 标识、相对标题、大小、容器 |
| GET 或 HEAD videos/{id}/content | 原片，支持单段字节范围 |
| GET files?path=…、GET files/content?path=… | 列目录和读取图片，路径使用 UTF-8 URL 编码 |
| GET video-progress、GET video-progress?id=… | 读取最近记录或指定单集 |
| POST video-progress | entries 数组，每批 1～3 条，字段见 [测试](test_server.py)，时间单位为毫秒 |
| GET cache-benchmark?id=… | 取原片开头最多 32 MiB，返回 206 |
| POST connect | 可选直传，提交 id 与 SDP offer，返回 SDP answer 和 max_range |

在虚拟环境运行 `python -B backend/test_server.py -v`。基础依赖运行 7 项，安装直传依赖后另测真实回环 DataChannel。测试使用临时文件、一次性随机密钥，不访问用户片库。

本目录的独立媒体服务、配置、测试和文档采用 [MIT + NO CLAUDE 1.0](LICENSE)。依赖库保留各自的许可证。
