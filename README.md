# HubVideo

**Nintendo Switch · 2.5.2**　[前后端部署指南](backend/README.md) · [使用说明](HUB.md) · [English](#english) · [上游文档](README.upstream.md) · [许可范围](#来源与许可)

HubVideo 是一个基于 wiliwili、Borealis 和 mpv 的个人片库播放器。它支持在同一片库浏览漫画、图片和剧集、直连电脑缓存原片、断点续传和跨设备同步观看进度。还可在 Windows 热点下离线访问电脑片库，并将截图和录像按游戏自动备份到[电脑相册](HUB.md#switch-相册自动备份)。

## 运行截图

![HubVideo 播放《潮汐之间》，控制栏显示播放进度、音量和倍速](docs/images/hubvideo-player.png)

播放时拨动左摇杆或轻触屏幕调出控制栏。按 **A** 暂停或继续，按 **L / R** 快退或快进。

| 我的片库 | 连接设置 |
| :--- | :--- |
| [![片库中第 5 集已看到 00:17，前四集已看完](docs/images/hubvideo-library.png)](docs/images/hubvideo-library.png) | [![连接设置中的媒体接口、缓存测速和蓝牙音频选项](docs/images/hubvideo-connection.png)](docs/images/hubvideo-connection.png) |
| 选中看过一部分的剧集，按 **A** 从上次位置回退 5 秒续播，按 **Y** 从头播放。 | 填写接口地址和媒体密钥后选择「测试并保存」。按 **ZR** 检查相册备份。 |

以上画面截自 Switch 模拟器中运行的 HubVideo 2.5.2，使用示例片库。点击图片可查看原图。

## 快速开始

首次安装请看[从安装到播放](backend/README.md)。仓库包含 Switch 客户端和可独立运行的媒体后端，使用自己的片库和密钥即可。

1. 用下面的命令下载源码。GitHub 的源码 ZIP 不含外部子模块。
2. 按下方说明构建 `HubVideo.nro`，放入 SD 卡的 `/switch/HubVideo/`。可以先把 MP4 放入 `/config/HubVideo/media/`，用完整应用模式启动并试播。
3. 要看电脑上的视频，可选 Windows 热点直传（指南第 2 节），或在 Windows、Linux 上启动独立后端，配置 HTTPS 并配对 Switch（第 3～5 节）。跨设备进度同步使用独立后端。WebRTC 直传与相册备份见第 6 节。

```sh
git clone --recurse-submodules https://github.com/goverclock/HubVideo.git
cd HubVideo
```

| 路径 | 内容 |
| --- | --- |
| `wiliwili/`、`resources/` | 客户端、播放器、蓝牙、缓存与界面资源 |
| `library/borealis/` | 已纳入本仓库的自定义界面框架，含 Joy-Con 分组、按钮映射和音效修复 |
| `backend/` | 独立媒体服务、密钥生成、进度同步、验收工具和部署模板 |
| `Hub-Switch/` | 电脑热点服务、局域网工具、Orange Pi 代理示例和打包脚本 |
| `tests/` | 蓝牙、Joy-Con、缓存、时间轴、音频和观看进度测试 |

## 电脑删除原片后

刷新片库后，已缓存的视频会留在原目录并显示「仅本地」。完整缓存可以续播，部分缓存只能播放已下载的片段。重新放回相同内容并刷新后，条目会跟随电脑端的目录，保留观看进度。删除「仅本地」缓存会移除该条目。

通过 USB 导入的缓存如果没有对应的片名记录，会显示在「未识别缓存」中。让电脑重新提供相同原片并刷新，即可恢复片名。删除电脑原片前，建议先在 Switch 上刷新片库并确认能离线播放。

## 构建 Switch 客户端

按[上游 Switch 构建文档](README.upstream.md#本地编译)准备 devkitPro、devkitA64、libnx、Switch 版 mpv、FFmpeg、curl、GLFW、WebP 和配套依赖。使用启用网络播放的媒体库。以下命令在仓库根目录运行，要求 CMake、Git、Python 3.11+，以及正确配置的 `DEVKITPRO` 和 `DEVKITA64`。

完整的电脑直连功能还需要 libdatachannel v0.24.6、Mbed TLS 2.28.10 和相同版本的 switch-mbedtls。准备脚本会修改本地依赖副本。使用全新副本，避免改动其他项目。

```sh
git clone --branch v0.24.6 --recurse-submodules https://github.com/paullouisageneau/libdatachannel.git deps/libdatachannel
git clone --branch mbedtls-2.28.10 https://github.com/Mbed-TLS/mbedtls.git deps/mbedtls
python cmake/prepare_switch_webrtc.py deps/libdatachannel
cmake -S . -B out/switch -DPLATFORM_SWITCH=ON -DCMAKE_BUILD_TYPE=Release -DDISABLE_OPENCC=ON -DBRLS_UNITY_BUILD=ON -DCMAKE_UNITY_BUILD_BATCH_SIZE=12 -DHUB_WEBRTC_SOURCE_DIR="$PWD/deps/libdatachannel" -DHUB_MBEDTLS_SOURCE_DIR="$PWD/deps/mbedtls"
cmake --build out/switch --target HubVideo.nro --parallel 4
```

输出为 `out/switch/HubVideo.nro`。只需 HTTPS 和热点功能时可省略两项源码依赖、准备脚本和两个 `-DHUB_...` 参数。Windows 使用 MinGW Makefiles 时可通过 `-DPKG_CONFIG_EXECUTABLE` 指定本机的 pkg-config，并设置 Switch 的 `PKG_CONFIG_PATH`。

## 本地工具与数据

- Windows 热点工具需要 Python 的 `cryptography` 包。运行 `Hub-Switch/Start-HubHotspot.ps1 -Library <目录>`。内置只读索引模块位于 `Hub-Switch/source/`。
- 独立后端复用 `Hub-Switch/source/` 的索引模块，请保留两个目录的相对位置。仅将准备共享的媒体放入片库，密钥和进度数据库保存在仓库外。
- [可选本地打包说明](Hub-Switch/nsp/README.md)涵盖启动器、外部工具和验证步骤。运行 NRO 无需 NSP 工具。
- 本地媒体、访问凭据、设备密钥、配对文件、历史记录、SDK 和安装包均不随源码分发。SD 卡配置目录为 `config/HubVideo/`。

## 测试

```sh
python -m unittest discover -s Hub-Switch -p test_hub.py
c++ -std=c++17 -Iwiliwili/include tests/hub_merge.cpp -o merge-test && ./merge-test
c++ -std=c++17 -Itests/joy_pair -Ilibrary/borealis/library/include tests/joy_pair/test.cpp -o joy-test
./joy-test
c++ -std=c++17 -pthread -Itests/bluetooth -Iwiliwili/include tests/bluetooth/test.cpp -o bluetooth-test
./bluetooth-test
```

手柄和蓝牙测试使用模拟接口。发布前应在真机检查配对、休眠唤醒、播放、缓存与 HOME 返回行为。

## English

HubVideo is a personal media player for Nintendo Switch. Switch between Library and Connection Settings with the stick, D-pad or L/R. Check album backup status in Connection Settings and press ZR there to sync now. Browse comics alongside videos. Use the D-pad to turn pages, L/R to zoom out or in, either stick to pan, and ZL/ZR to rotate by 90 degrees. It supports offline playback of available parts of unfinished downloads, original-quality downloads, resumable transfers, playback history and a Windows hotspot mode. Clone with `--recurse-submodules` and follow the commands above. The build produces `out/switch/HubVideo.nro`. Follow the [self-hosting guide](backend/README.md) to run the included Python media server on Windows or Linux, or pair a local Windows hotspot. No server credentials, private keys, media or SDKs are included.

## 来源与许可

本仓库按组件授权。下列许可分别适用。

| 范围 | 许可证 |
| --- | --- |
| Switch 客户端、构建脚本和客户端测试 | [GPL-3.0](LICENSE)，第三方组件按原许可 |
| [独立媒体后端](backend/)，包括测试、部署配置和文档 | [MIT + NO CLAUDE 1.0](backend/LICENSE) |
| [Hub-Switch](Hub-Switch/) 中标有 `LicenseRef-MITNC-1.0` 的电脑端服务、热点、相册接收、转发工具、测试和文档，以及 [HUB.md](HUB.md) | [MIT + NO CLAUDE 1.0](Hub-Switch/LICENSE-MITNC-1.0) |

`Hub-Switch/make_client.py` 和 `Hub-Switch/nsp/` 属于客户端打包工具，不适用 MITNC。单独分发上述服务或工具时，请附带对应的完整许可文本。

The standalone backend, marked Hub-Switch companion files and HUB.md use [MITNC-1.0](https://github.com/the-shop/mitnc/tree/main/versions/MITNC-1.0) (MIT + NO CLAUDE). Its exclusions do not apply to the GPL client, its build tools or third-party components.

Switch 客户端基于 [wiliwili](https://github.com/xfangfang/wiliwili/tree/88e5876bea9502d06f46a8656e3530684d3aaf7d) 和 [Borealis](https://github.com/xfangfang/borealis/tree/5f08b286f3df737f3321d2247a6fe633fcead03c) 的源码快照。保留 [GPL-3.0](LICENSE)、[Borealis 许可证](library/borealis/LICENSE)、[NOTICE](library/borealis/NOTICE) 和 [nx-hbloader 许可](Hub-Switch/nsp/launcher/LICENSE)。第三方库和资源各自遵循原许可证。
