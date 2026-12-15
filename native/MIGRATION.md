# 从 Dny 2.0 迁移到 3.0 测试版

建议把测试版解压到新目录，保留原来的 2.0 程序、配置和 MCP 客户端配置。两版可以分别启动，但会操作同一台手机上的真实文件。**退回 2.0 无法撤销手机上的覆盖、移动或删除。** 请先备份重要文件。

## 1. 选包并启动

在 [GitHub Actions 测试构建](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/actions/workflows/native.yml?query=branch%3Adev%2Fv3-cpp) 打开最近一次成功的运行，在 Artifacts 区域下载对应平台的压缩包。下载可能需要登录 GitHub，构建产物保留 14 天。解开外层 ZIP 后，再完整解压里面的平台包。

| 平台 | 平台包 | 在解压目录中启动 |
| --- | --- | --- |
| Windows x64 | `dny-3.0-beta-windows-x64.zip` | 双击 `dny.exe` |
| Linux x64 | `dny-3.0-beta-linux-x64.tar.gz` | `./dny` |
| macOS Apple Silicon | `dny-3.0-beta-macos-arm64.tar.gz` | `./dny` |

保留程序旁的 Slint 动态库。预编译包无需 Python 和编译器，仍需将 Android SDK Platform-Tools 中的 `adb` 加入应用可用的 `PATH`。Linux 需要图形桌面和 GTK 3，压缩解压另需 `bsdtar`。macOS 包为命令行启动的测试构建，未做 Apple 公证。Intel Mac 暂无对应构建。

## 2. 在首次连接前准备书签

1. 退出 2.0，找到并备份 `bookmarks.json`。Windows 打包版通常保存在旧版 exe 旁，源码版保存在 `qml_model.py` 旁。
2. 将该文件的**副本**放到新版 `dny` 或 `dny.exe` 旁。首次导入时建议只连接目标手机，并只保留一种 ADB 连接。
3. 用 USB 连接手机并允许调试。在终端运行 `adb devices`，确认目标状态是 `device`。启动测试版并允许设备上的 Root 授权。
4. 核对左栏 `/sdcard` 和右栏 `/data`，打开书签页检查目录、分组和备注。正常退出后再打开一次，确认已保存。

旧版书签没有设备标识。3.0 将它们导入首次成功读取旧文件时选中的 ADB 设备，USB 序列号和 TCP 地址分别保存。切换连接后看不到书签时，先切回导入时的连接检查。

| 项目 | 迁移行为 |
| --- | --- |
| 书签、分组和备注 | 支持旧数组和带 `bookmarks` 字段的对象。同设备同路径保留新版内容，原 JSON 不变 |
| 目录历史、语言、主题、莫奈设置 | 不从 2.0 导入。在设置页重新选择语言和配色 |
| 局域网信任 | 重新核验手机和接入点，不沿用 2.0 的信任记录 |
| 旧 Python 插件或启动脚本 | 保留在原目录，按下节调整 MCP 客户端 |

**没有导入时**，检查以下配置目录中是否已有优先级更高的 `bookmarks.json`。查找顺序为配置目录、程序目录、Linux 用户数据目录、包含 `qml_model.py` 的当前工作目录。只导入第一个可用文件。正常退出后，新版 `bookmarks` 首行为 `#3` 表示已完成迁移。之后放入另一份 JSON 不会重复导入，也不会恢复主动删除的书签。请勿删除现有书签库来强制重导。

| 平台 | 3.0 配置目录 |
| --- | --- |
| Windows | `%LOCALAPPDATA%\DnyManager` |
| Linux | `$XDG_CONFIG_HOME/DnyManager`，未设置时为 `~/.config/DnyManager` |
| macOS | `~/Library/Application Support/DnyManager` |

## 3. 切换连接和 MCP

**只用 USB** 时无需启用局域网。需要拔线时，在「设备」页确认当前局域网可信，启用自动切换，等到提示 USB 和局域网均已核验后再拔线。传统 ADB TCP 流量未加密，退出程序不会关闭手机监听。用完接回 USB，选择「恢复仅 USB」。VPN 或路由器阻止局域网互访时，请使用 USB。

**使用桌面 MCP** 时，先停止 2.0 的服务，避免占用相同端口。在 3.0「设备」页启动服务，客户端继续使用 Streamable HTTP 和 `http://127.0.0.1:8744/mcp`。USB 和局域网共用这个地址。旧的 `/sse` 配置需要改为 `/mcp`。需要控制双栏或书签的客户端请选择此方式。

**使用独立 stdio** 时，把原 Python 命令和脚本参数替换为包内 `dny-mcp` 的绝对路径。下面以 Windows 为例，实际目录按解压位置修改。

```json
{
  "mcpServers": {
    "dny": {
      "command": "C:/Tools/Dny-3.0/dny-mcp.exe",
      "args": []
    }
  }
}
```

Linux 和 macOS 使用 `dny-mcp`，无需启动桌面窗口。多设备时将 `args` 改为 `["--serial", "adb devices 显示的目标标识"]`。独立服务仅提供设备工具，不提供 `ui_` 工具。重新连接后先调用只读的 `device_info` 核对目标。批量上传 `upload_files` 默认拒绝覆盖，设置 `overwrite=true` 会替换同名文件并合并目录。

## 4. 验收与回退

- 在下载目录用新建的测试文件检查复制、重命名和传输。最近访问的目录可缓存 4 秒，外部修改后按 F5 刷新。批量停止会等当前项结束，已完成的项目不会回滚。
- Linux X11 和 macOS 的直接拖出需要按住鼠标等待暂存。Wayland 或无法直接拖出时，请使用传输窗口。自动化界面测试不覆盖所有桌面环境里的实际拖放。
- 如需回退，先等传输结束，按需恢复仅 USB，关闭 3.0 的 MCP 服务并退出程序。将客户端配置恢复为原来的 2.0 命令，再启动旧版。3.0 新增或修改的书签不会自动写回 2.0。

更多操作请参阅[测试版使用说明](README.md)。反馈问题时请附平台、构建提交号、连接方式和复现步骤，先隐藏序列号、IP 地址和私人路径。
