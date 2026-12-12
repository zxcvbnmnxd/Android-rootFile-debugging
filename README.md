# Dny 管理器

Dny 管理器是一款 Windows 桌面端 Android 双栏文件管理器。它通过 ADB 和设备上的 `su` 访问文件系统，适合在电脑上浏览已 Root 手机的目录、修改配置文件和传输文件。界面使用 PySide6 和 QML 编写，也可以通过 MCP 客户端操作设备。

> **操作前请备份重要文件。** 保存、覆盖和删除会直接修改手机上的文件。首次使用建议先在下载目录中用测试文件熟悉操作。

## 快速开始

准备一台已 Root 的 Android 设备，开启 USB 调试，并在电脑上安装 Android SDK Platform-Tools。将包含 `adb.exe` 的目录加入 `PATH`。以下示例使用 Windows PowerShell 和 Python 3.14。

### 1. 检查设备

用 USB 连接手机，在手机上允许这台电脑调试。首次使用时建议只连接一台设备。

```powershell
adb devices
adb shell su -c "id -u"
```

第一条命令应在设备序列号旁显示 `device`。第二条命令应输出 `0`。如果手机弹出 Root 授权请求，请核对请求来源后再允许。

### 2. 安装并启动

```powershell
git clone https://github.com/zxcvbnmnxd/Android-rootFile-debugging.git
cd Android-rootFile-debugging
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements.txt
.\.venv\Scripts\python.exe qml_ui.py
```

以后从项目目录运行最后一条命令即可。

## 常用操作

| 任务 | 操作 |
| --- | --- |
| 对照两个目录 | 在左右两栏分别打开手机上的不同路径 |
| 上传文件 | 从 Windows 资源管理器拖动文件到目标栏 |
| 修改文本 | 打开文本文件，编辑后保存到手机原路径 |
| 管理书签 | 在底部工具栏向上滑动打开书签面板，右键书签可编辑备注、移动分组或删除 |
| 查看图片 | 按住 Ctrl 滚动鼠标滚轮缩放，双击恢复原始比例 |

## 手机动态配色

程序启动和设备重新连接时会通过 ADB 同步手机的浅色、深色两套配色。点击侧边栏顶部的太阳或月亮图标切换模式。更换手机壁纸或系统配色后，点击「刷新手机配色」即可重新取色。

Android 14 及以上优先读取系统的 Material 3 颜色角色。Android 12 和 13 使用系统色板近似映射。取色失败时保留当前配色，离线启动时优先使用 `cache/monet.json` 中最近一次同步的配色，无缓存时使用内置主题。

## 可选的 MCP 服务

只使用图形界面时，无需启动 MCP。需要接入客户端时，可以按用途选择一种方式。

### 独立进程（stdio）

在项目目录运行以下命令，生成包含本机 Python 和脚本绝对路径的客户端配置。

```powershell
.\.venv\Scripts\python.exe mcp_server.py --config
```

将输出中的 `android-root` 条目合并到客户端的 `mcpServers` 配置中，由客户端启动服务。独立模式无需打开图形界面，无法控制界面中的文件面板。默认工具仍可修改设备文件。

### 连接正在运行的界面（SSE）

在侧边栏点击「启动 MCP Server」，将客户端的 SSE 地址设为 `http://127.0.0.1:8744/sse`。使用完毕后点击「停止 MCP Server」。

> **权限提示**　内嵌服务会启用 Shell、应用管理、输入模拟等高权限工具。仅连接可信的本机客户端，并在执行前核对操作和目标路径。

## Windows 打包

在项目根目录运行以下命令。脚本 [build.bat](build.bat) 使用固定的 Python 路径，下面的命令直接使用项目虚拟环境。

```powershell
.\.venv\Scripts\python.exe -m pip install pyinstaller pillow
.\.venv\Scripts\python.exe -m PyInstaller --noconfirm --windowed --onefile --name DnyManager --icon img/dfy.jpg --add-data "main.qml;." --add-data "svg;svg" --add-data "img;img" --collect-all PySide6 qml_ui.py
```

生成文件位于 `dist\DnyManager.exe`。目标电脑仍需能从 `PATH` 找到 ADB。`img/dfy.jpg` 用作窗口和可执行文件图标，`svg/` 存放界面图标。

## 常见问题

- **找不到 adb**　检查 `PATH` 是否包含 `adb.exe` 所在目录，重新打开 PowerShell 后运行 `adb version`。
- **设备显示 unauthorized**　解锁手机，确认 USB 调试授权，再运行 `adb devices`。
- **能连接但打不开受保护目录**　检查设备的 Root 管理器是否允许 ADB Shell 使用 `su`，再重复上面的权限检查。

## 许可证

本项目采用 [MIT 许可证](LICENSE)。
