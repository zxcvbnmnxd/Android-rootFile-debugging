# Dny 管理器 3.0 测试版

[查看测试版更新日志](native/CHANGELOG.md)

本分支提供 C++20 + Slint 桌面测试版，支持 Windows x64、Linux x64 和 macOS Apple Silicon。使用预编译包时无需安装 Python。首次升级请保留 2.0，并在连接手机前准备好旧书签。

**[从 2.0 迁移到 3.0](native/MIGRATION.md)** · [测试版使用与构建说明](native/README.md) · [下载测试构建](https://github.com/zxcvbnmnxd/Android-rootFile-debugging/actions/workflows/native.yml?query=branch%3Adev%2Fv3-cpp)

## 2.0 旧版使用说明

以下内容适用于仓库根目录中的 Python / QML 版本。

Dny 管理器是一款支持 USB 和局域网连接的桌面端 Android 双栏文件管理器。它通过 ADB 和设备上的 `su` 访问文件系统，适合在电脑上浏览已 Root 手机的目录、修改配置文件和传输文件。界面使用 PySide6 和 QML 编写，也可以通过 MCP 客户端操作设备。

> **操作前请备份重要文件。** 保存、覆盖和删除会直接修改手机上的文件。首次使用建议先在下载目录中用测试文件熟悉操作。

## 快速开始

准备一台已 Root 的 Android 设备，开启 USB 调试，并在电脑上安装 Android SDK Platform-Tools。将 Platform-Tools 目录加入 `PATH`。Windows 已实测，Linux 和 macOS 已适配源码，仍需实机验证。以下命令需要 Python 和 Git。

### 1. 检查设备

用 USB 连接手机，在手机上允许这台电脑调试。首次使用时建议只连接一台设备。

```powershell
adb devices
adb shell su -c "id -u"
```

第一条命令应在设备序列号旁显示 `device`。第二条命令应输出 `0`。如果手机弹出 Root 授权请求，请核对请求来源后再允许。

### 2. 安装并启动

**Windows PowerShell**

```powershell
git clone https://github.com/zxcvbnmnxd/Android-rootFile-debugging.git
cd Android-rootFile-debugging
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements.txt
.\.venv\Scripts\python.exe qml_ui.py
```

**Linux / macOS**

```bash
git clone https://github.com/zxcvbnmnxd/Android-rootFile-debugging.git
cd Android-rootFile-debugging
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python qml_ui.py
```

以后从项目目录运行对应系统的最后一条命令即可。

## 局域网连接手机

使用手机已有的 `adbd`，无需安装手机端应用，也无需打开系统「无线调试」配对开关。首次开启需要已授权的 USB 连接。部分 ROM 会限制传统 ADB TCP。

1. 手机和电脑接入同一可信局域网，插入 USB 并授权。点击顶部「仅 USB · 拔线会断开」打开设备连接。
2. 核对所选手机，勾选「我信任当前局域网」，点「启用自动切换」。程序自动读取手机 IP，校验两条连接的设备身份，并在本机缓存手机和 Wi-Fi 接入点的识别摘要及端口。
3. 看到「USB + 局域网 · 可拔线」后再拔线。插回时优先使用 USB。再次启动程序，检测到同一手机和同一接入点时会自动准备备用连接。换接入点或路由器后需重新确认。
4. 只使用一次可选「单次开启并连接」。无法识别 Wi-Fi 时支持手动填写地址。手机已开启 TCP 时可以「直接连接」。单次操作会取消记住的自动切换设置。
5. 「恢复仅 USB」会清除自动切换设置并请求手机关闭 TCP。若已断线，请接回 USB，选择对应设备再执行。切换期间正在传输的文件可能需要重试。内嵌 MCP 跟随界面切换，独立进程的指定设备不会自动改变。

> **仅用于可信网络。** [传统 ADB TCP](https://android.googlesource.com/platform/packages/modules/adb/+/refs/heads/main/docs/dev/adb_wifi.md) 的传输未加密。「取消自动连接」、拔线和退出程序都不会主动关闭手机监听。不要把端口映射到公网。

**VPN 和代理**　程序直接调用 ADB，读取手机 WLAN 地址时忽略 VPN 虚拟接口。两端仍需允许局域网互访。若连接超时，请检查 VPN 的局域网设置、路由器客户端隔离和防火墙。MCP 客户端若通过代理访问本机出现 502，请在客户端的代理例外中加入 `localhost` 和 `127.0.0.1`。

## 常用操作

| 任务 | 操作 |
| --- | --- |
| 对照两个目录 | 在左右两栏分别打开手机上的不同路径 |
| 上传文件 | 从桌面文件管理器拖动文件到目标栏 |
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

若有多台设备，或同一台手机同时通过 USB 和 TCP 在线，请在生成配置时追加 `--serial 192.168.1.8:5555`，替换为 `adb devices` 中的实际地址或序列号。独立进程不跟随界面切换设备。Linux 和 macOS 使用 `.venv/bin/python`。

### 连接正在运行的界面

在侧边栏展开「网络」，点击「启动 MCP Server」。点击显示的地址即可复制。在客户端选择 Streamable HTTP，填写 `http://127.0.0.1:8744/mcp`。使用完毕后点击「停止 MCP Server」。

手机通过局域网连接时，上述地址仍指向电脑本机。若 MCP 客户端在另一台电脑上，运行 Dny 的电脑须已配置 SSH 登录和端口转发。在客户端电脑运行以下命令，将 `user@host` 替换为已授权的主机账号和地址，核对 SSH 主机指纹后保持会话开启。

```bash
ssh -N -o ExitOnForwardFailure=yes -L 127.0.0.1:8744:127.0.0.1:8744 user@host
```

客户端仍填写上述本机地址。2.0 的 HTTP 服务仅监听本机，原来指定非本机监听地址的命令需改用隧道。

> **权限提示**　内嵌服务会启用 Shell、应用管理、输入模拟等高权限工具。仅连接可信的本机客户端，并在执行前核对操作和目标路径。

## Windows 打包

在项目根目录运行以下命令。也可在安装打包依赖后使用 [build.bat](build.bat)。

```powershell
.\.venv\Scripts\python.exe -m pip install pyinstaller pillow
.\.venv\Scripts\python.exe -m PyInstaller --noconfirm --windowed --onefile --name DnyManager --icon img/dfy.jpg --add-data "main.qml;." --add-data "svg;svg" --add-data "img;img" --collect-all PySide6 qml_ui.py
```

生成文件位于 `dist\DnyManager.exe`。目标电脑仍需能从 `PATH` 找到 ADB。`img/dfy.jpg` 用作窗口和可执行文件图标，`svg/` 存放界面图标。

## 常见问题

- **找不到 adb**　检查 `PATH` 是否包含 Platform-Tools 所在目录，重新打开终端 后运行 `adb version`。
- **设备显示 unauthorized**　解锁手机，确认 USB 调试授权，再运行 `adb devices`。
- **能连接但打不开受保护目录**　检查设备的 Root 管理器是否允许 ADB Shell 使用 `su`，再重复上面的权限检查。

## 许可证

本项目采用 [MIT 许可证](LICENSE)。
