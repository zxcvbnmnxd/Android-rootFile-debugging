## Dny 管理器 3.1.0

3.1 随包提供 Lite XL 2.1.8 和 Dny 编辑插件。每个平台包都包含图形界面和独立的 MCP stdio 服务，无需 Python。

| 系统 | 下载文件 | 解压后启动 |
| --- | --- | --- |
| Windows x64 | `dny-3.1.0-windows-x64.zip` | 双击 `dny.exe` |
| Linux x64 | `dny-3.1.0-linux-x64.tar.gz` | 运行 `./dny` |
| macOS Apple Silicon | `dny-3.1.0-macos-arm64.tar.gz` | 运行 `./dny` |

请下载对应平台的压缩包并完整解压。可用 `SHA256SUMS.txt` 核对文件。需要将 Android Platform-Tools 的 `adb` 加入 PATH，并在手机上授权调试和 Root。Linux 需要 GTK 3 和图形桌面，压缩工具需要 bsdtar。macOS 包未做 Apple 公证，暂不提供 Intel 版。

### 主要更新

- 设置中可以管理 MCP 工具权限并查看最近 300 条调用记录。HTTP 和 stdio 共用权限，默认允许所有工具。记录不含参数和返回正文。
- 回收站显示已记录的文件和目录、原路径及占用空间，可逐项恢复。书签与历史按手机保存，在能取得序列号时 USB 和网络连接共用数据。
- 支持独立选择音频和视频播放器，新增 HEIC、HEIF 和 AVIF 图片预览及 64 MiB 缩略图缓存。Windows 已带解码器，Ubuntu 24.04 可安装 `libheif1 libheif-plugin-libde265 libheif-plugin-aomdec`，macOS 可运行 `brew install libheif`。
- 进程按内存、CPU、PID、用户或名称升降序排列。优化设备自动选择、文件拖放和书签分组。
- Lite XL 插件支持将编辑保存的内容回写到手机。请保留整个 editor 目录。

**从 3.0 升级**建议备份配置后完整解压到新目录。旧书签与目录历史会自动迁移。

**从 2.0 升级**请保留旧版配置并解压到新目录。覆盖写入和 MCP 删除不经过回收站，请先备份重要文件。

[迁移指南](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.1.0/native/MIGRATION.md) · [更新日志与已知限制](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.1.0/native/CHANGELOG.md)
