## Dny 管理器 3.2.0

- 新增工作台，集中管理传输队列、交互式 ADB Shell、资源监控、存储分析、草稿和环境检测。
- 目录传输支持检查点续传。手机端覆盖会保留旧版，MCP 删除接入回收站。移动和覆盖任务恢复前请核对目标。
- MCP 新增只读模式、敏感操作询问、调用筛选和统计。设备工具支持实时 Logcat、进程曲线和 APK 导出。
- Lite XL 默认使用深色主题，支持 4 MiB 以内二进制文件的等长十六进制编辑。新增文本分页编辑、媒体分段播放和版本更新记录。
- 修复拖入上传、长路径输入和菜单布局。普通弹窗可点击外部关闭。Windows 支持最小化到托盘。

应用数据恢复仅覆盖部分目录，尚未用真实应用验证。请先备份重要数据。剪贴板按需手动同步。详见[使用指南](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.2.0/native/GUIDE.md)。

3.2 随包提供 Lite XL 2.1.8 和 Dny 编辑插件。每个平台包都包含图形界面和独立的 MCP stdio 服务，无需 Python。

| 系统 | 下载文件 | 解压后启动 |
| --- | --- | --- |
| Windows x64 | `dny-3.2.0-windows-x64.zip` | 双击 `dny.exe` |
| Linux x64 | `dny-3.2.0-linux-x64.tar.gz` | 运行 `./dny` |
| macOS Apple Silicon | `dny-3.2.0-macos-arm64.tar.gz` | 运行 `./dny` |

请下载对应平台的压缩包并完整解压。可用 `SHA256SUMS.txt` 核对文件。需要将 Android Platform-Tools 的 `adb` 加入 PATH，并在手机上授权调试和 Root。Linux 需要 GTK 3 和图形桌面，压缩工具需要 bsdtar。macOS 包未做 Apple 公证，暂不提供 Intel 版。

从 3.1.x 升级无需迁移配置。退出旧版后，将新包完整解压到新目录。

[迁移指南](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.2.0/native/MIGRATION.md) · [更新日志与已知限制](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.2.0/native/CHANGELOG.md)
