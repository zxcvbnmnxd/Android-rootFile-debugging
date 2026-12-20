## Dny 管理器 3.1.1

设备工具、设置和 MCP 权限页的分段按钮在获得焦点时改用浅色背景提示，移除文字下方的横线。选中项仍保留勾选和主题底色。

3.1 随包提供 Lite XL 2.1.8 和 Dny 编辑插件。每个平台包都包含图形界面和独立的 MCP stdio 服务，无需 Python。

| 系统 | 下载文件 | 解压后启动 |
| --- | --- | --- |
| Windows x64 | `dny-3.1.1-windows-x64.zip` | 双击 `dny.exe` |
| Linux x64 | `dny-3.1.1-linux-x64.tar.gz` | 运行 `./dny` |
| macOS Apple Silicon | `dny-3.1.1-macos-arm64.tar.gz` | 运行 `./dny` |

请下载对应平台的压缩包并完整解压。可用 `SHA256SUMS.txt` 核对文件。需要将 Android Platform-Tools 的 `adb` 加入 PATH，并在手机上授权调试和 Root。Linux 需要 GTK 3 和图形桌面，压缩工具需要 bsdtar。macOS 包未做 Apple 公证，暂不提供 Intel 版。

从 3.1.0 升级无需迁移配置。退出旧版后，将新包完整解压到新目录。

[迁移指南](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.1.1/native/MIGRATION.md) · [更新日志与已知限制](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.1.1/native/CHANGELOG.md)
