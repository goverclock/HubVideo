# HubVideo

**Nintendo Switch · 2.5.0**　[使用说明](HUB.md) · [English](#english) · [上游文档](README.upstream.md) · [许可证](LICENSE)

HubVideo 是一个基于 wiliwili、Borealis 和 mpv 的个人片库播放器。它支持在同一片库浏览漫画、图片和剧集、直连电脑缓存原片、断点续传和跨设备同步观看进度。还可在 Windows 热点下离线访问电脑片库，并将截图和录像按游戏自动备份到[电脑相册](HUB.md#switch-相册自动备份)。

## 快速开始

1. 使用带子模块的克隆命令获取源码。GitHub 的源码 ZIP 不含外部子模块。
2. 按下方说明构建 `HubVideo.nro`，复制到 SD 卡的 `switch/HubVideo/`，通过完整应用模式启动。
3. 在「连接设置」输入自己的 HTTPS 媒体接口和密钥。也可按[热点直传说明](HUB.md#windows-热点直传)配置局域网访问。

```sh
git clone --recurse-submodules git@github.com:goverclock/HubVideo.git
cd HubVideo
```

| 路径 | 内容 |
| --- | --- |
| `wiliwili/`、`resources/` | 客户端、播放器、蓝牙、缓存与界面资源 |
| `library/borealis/` | 已纳入本仓库的自定义界面框架，含 Joy-Con 分组、按钮映射和音效修复 |
| `Hub-Switch/` | 电脑热点服务、局域网工具、Orange Pi 代理示例和打包脚本 |
| `tests/` | 蓝牙、Joy-Con、缓存、时间轴、音频和观看进度测试 |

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
- 网络模式依赖独立部署的 Hub 媒体服务。仓库包含代理配置示例，完整的 Hub 手机应用、账户服务和生产环境配置由各自的项目维护。
- [可选本地打包说明](Hub-Switch/nsp/README.md)涵盖启动器、外部工具和验证步骤。运行 NRO 无需 NSP 工具。
- 本地媒体、访问凭据、设备密钥、配对文件、历史记录、SDK 和安装包均不随源码分发。SD 卡配置目录为 `config/HubVideo/`。

## 测试

```sh
python -m unittest discover -s Hub-Switch -p test_hub.py
c++ -std=c++17 -Itests/joy_pair -Ilibrary/borealis/library/include tests/joy_pair/test.cpp -o joy-test
./joy-test
c++ -std=c++17 -pthread -Itests/bluetooth -Iwiliwili/include tests/bluetooth/test.cpp -o bluetooth-test
./bluetooth-test
```

手柄和蓝牙测试使用模拟接口。发布前应在真机检查配对、休眠唤醒、播放、缓存与 HOME 返回行为。

## English

HubVideo is a personal media player for Nintendo Switch. Use L/R to switch between Library, Album Sync and Connection Settings. Album Sync shows screenshot and video backups to a paired PC over the LAN. Press ZR there to check now. Browse comics alongside videos. Use the D-pad to turn pages, L/R to zoom out or in, either stick to pan, and ZL/ZR to rotate by 90 degrees. It supports offline playback of available parts of unfinished downloads, original-quality downloads, resumable transfers, playback history and a Windows hotspot mode. Clone with `--recurse-submodules` and follow the commands above. The build produces `out/switch/HubVideo.nro`. Supply your own Hub media endpoint or pair a local hotspot. No server credentials, private keys, media or SDKs are included.

## 来源与许可

基于 [wiliwili](https://github.com/xfangfang/wiliwili/tree/88e5876bea9502d06f46a8656e3530684d3aaf7d) 和 [Borealis](https://github.com/xfangfang/borealis/tree/5f08b286f3df737f3321d2247a6fe633fcead03c) 的源码快照。保留 [GPL-3.0](LICENSE)、[Borealis 许可证](library/borealis/LICENSE)、[NOTICE](library/borealis/NOTICE) 和 [nx-hbloader 许可](Hub-Switch/nsp/launcher/LICENSE)。第三方库和资源各自遵循原许可证。
