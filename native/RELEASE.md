## Dny 管理器 3.0.0

3.0 使用 C++20 和 Slint 重构桌面端。每个平台包都包含图形界面和独立的 MCP stdio 服务，无需 Python。

| 系统 | 下载文件 | 解压后启动 |
| --- | --- | --- |
| Windows x64 | `dny-3.0.0-windows-x64.zip` | 双击 `dny.exe` |
| Linux x64 | `dny-3.0.0-linux-x64.tar.gz` | 运行 `./dny` |
| macOS Apple Silicon | `dny-3.0.0-macos-arm64.tar.gz` | 运行 `./dny` |

请下载对应平台的压缩包并完整解压。可用 `SHA256SUMS.txt` 核对文件。需要将 Android Platform-Tools 的 `adb` 加入 PATH，并在手机上授权调试和 Root。Linux 需要 GTK 3 和图形桌面，压缩工具需要 bsdtar。macOS 包未做 Apple 公证，暂不提供 Intel 版。

### 主要更新

- 双栏可连接不同手机，支持跨设备复制、移动和目录合并。新增传输队列、普通文件断点续传、失败重试和回收站。
- 新增应用与进程管理、Logcat、截图、网络和分区信息。支持中文和英文界面、动态莫奈取色和自定义快捷键。
- 文本编辑支持原位语法高亮、GBK 和自动缩进。支持大文件分页搜索、图片缩略图、EXIF 详情和压缩包单项提取。
- 桌面 MCP 继续提供本机 `http://127.0.0.1:8744/mcp` 接口，也可直接运行独立 `dny-mcp` 服务。

**从 2.0 升级**请保留旧版配置并解压到新目录。覆盖写入和 MCP 删除不经过回收站，请先备份重要文件。

[迁移指南](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.0.0/native/MIGRATION.md) · [更新日志与已知限制](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/blob/v3.0.0/native/CHANGELOG.md)
