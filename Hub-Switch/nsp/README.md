# HubVideo 本地打包

该目录提供可选的 Windows 工具链。默认使用仓库根目录下的 `deps/` 和 `out/`。请自行准备可合法使用的本地工具和素材，勿提交任何密钥或生成的包。

- Python 3.11+、Pillow、PowerShell 7、Zig 0.14.1、elf2nso、LLD。启动器脚本默认读取 devkitA64 15.2.0 的 PIC 库目录，支持手动传入 `-Lld`。
- `deps/NTON/nton/assets` 中需要 NTON 的 `exefs/main.npdm` 和 `logo/` 模板。可通过 `HUB_NTON_ASSETS` 指定其他位置。
- 最终打包、校验工具分别放在 `deps/Carafe/hacbrewpack.exe`、`deps/NTON/nton/bin/nstool.exe`。可选缓存测试依赖 `deps/switch-tools/src` 中的 SHA-256 参考实现和 GCC。

在仓库根目录执行以下命令，输出目录必须尚不存在。启动器使用 `05C820C3AA1E0000` 和 `sdmc:/config/HubVideo`，包内自带客户端。

```powershell
python Hub-Switch/nsp/prepare.py out/package --hubvideo-nro out/switch/HubVideo.nro
& ./out/package/tools/launcher.ps1 -OutDir out/package/build -Sdk $env:DEVKITPRO
& ./Hub-Switch/nsp/package.ps1 -BuildRoot out/package -KeyArchive $env:HUB_LOCAL_KEY_ARCHIVE
```

安装包输出到 `NSP/`。打包脚本会在核验成功后清理倒数第三个版本，需长期保留的版本应另行存档。可用 `python Hub-Switch/nsp/test_cache.py out/package/build` 检查启动时的解包、恢复和历史记录保留行为。
