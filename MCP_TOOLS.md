# MCP 工具扩展清单（Dny管理器）

> 目标：把 `adb_bridge.AdbBridge` + `qml_model.Bridge` 里已经成型、但没暴露给模型的能力，
> 按批次包成 MCP 工具。**每实现一个就把 `[ ]` 改成 `[x]`**，并注明校验方式。
>
> 校验口径（手机当前 USB 调试没开、只有 MTP 接口，所以多数工具**没法端到端验证**）：
> - `静态`＝`ast.parse` 语法通过 + `qmllint`（若涉及 QML）通过
> - `注册`＝用桩 bridge 起一个 MCP 客户端，确认工具名/参数/描述/注解正确、能通过 JSON-RPC 调用
> - `实机`＝真机跑通（**待手机恢复后补**）
>
> 危险工具统一走 `--unsafe`（可细粒度：`--unsafe=shell,apk,input`，`--unsafe` 等价全开）。

## 批次 1 · 文件管理补全

- [x] `file_info(path)` — stat 详情（权限/属主/大小/类型/时间/软链目标）｜静态+注册
- [x] `exists(path)` — 轻量预检（存在性+类型+大小）｜静态+注册
- [x] `rename(path, new_name)` — 同目录改名｜静态+注册
- [x] `move(src, dst)` — 移动/改名（可跨目录）｜静态+注册
- [x] `copy(src, dst)` — 复制文件或目录（`cp -a`，保留属性/SELinux 上下文）｜静态+注册
- [x] `chmod(path, mode)` — 改权限（`755` / `u+x` 两种写法都收）｜静态+注册（注入写法已被拒）
- [x] `hash_file(path, algo)` — md5/sha1/sha256 校验｜静态+注册
- [x] `symlink(target, link_path)` — 建软链｜静态+注册
- [x] `du(path)` — 目录占用（`du -sh`）｜静态+注册
- [x] `tree(path, depth, limit)` — 浅层目录树（一次看清结构）｜静态+注册
- [x] `archive(paths, out_path)` — 打包（按扩展名选 tar/tar.gz/zip）｜静态+注册
- [x] `extract(archive_path, dest_dir)` — 解包（同上）｜静态+注册

## 批次 2 · 传输

- [x] `download(remote, local_path)` — 手机→电脑（`.part` + 原子改名，防半截文件）｜静态+注册
- [x] `upload(local_path, remote_dir)` — 单个文件/目录推到手机（内部复用下面的批量版）｜实机
- [x] `upload_files(remote_dir, local_paths, overwrite)` — **批量**：一次推多个文件/目录到同一个手机目录
      （参数形态 `{手机目录, [电脑完整路径…]}`）｜实机 17/17
- [x] `read_bytes_b64(path, max_bytes)` — 二进制安全读取（base64）｜静态+注册

## 批次 3 · 读取增强

- [x] `read_file_range(path, offset, limit)` — 按行区间读（大文件不再整段塞）｜静态+注册
- [x] `tail_file(path, lines)` — 看日志尾部｜静态+注册
- [x] `grep_content(pattern, root, name_glob, ...)` — 按**内容**搜索（`grep -rn`）｜静态+注册
- [x] `count_lines(path)` — 行数/词数/字节数｜静态+注册

## 批次 4 · 设备与应用

- [x] `device_status()` — 电池/内存/存储/运行时间/温度｜静态+注册
- [x] `blocks()` — 分区与挂载（`df` + `mount`）｜静态+注册
- [x] `packages(filter, third_party_only)` — 已装应用列表｜静态+注册
- [x] `package_info(package)` — 单个应用详情（版本/路径/uid/权限数）｜静态+注册
- [x] `processes(filter, sort, top_n)` — 进程列表（可按内存排）｜静态+注册
- [x] `net_info()` — IP/路由/监听端口（`ip addr`/`ip route`/`ss`）｜静态+注册
- [x] `screenshot(scale, format)` — 截屏并**直接返回图片**（MCP image content）｜静态+注册
- [x] `logcat(lines, tag, level, package)` — 抓日志（可限定进程）｜静态+注册
- [x] `dumpsys(service, args)` — 任意 dumpsys（包名/电池/窗口…）｜静态+注册
- [x] `input_tap(x, y)` — 点击【unsafe】｜静态+注册
- [x] `input_swipe(x1,y1,x2,y2,duration_ms)` — 滑动【unsafe】｜静态+注册
- [x] `input_text(text)` — 输入文本【unsafe】｜静态+注册
- [x] `input_key(key)` — 按键/键码（HOME/BACK/锁屏…）【unsafe】｜静态+注册
- [x] `install_apk(local_path, reinstall, grant)` — 装应用【unsafe】｜静态+注册
- [x] `uninstall_package(package, keep_data)` — 卸应用【unsafe】｜静态+注册
- [x] `app_start(package, activity)` / `app_force_stop(package)` — 启停应用【unsafe】｜静态+注册
- [x] `prop_get(name)` / `prop_set(name, value)` — 系统属性（set 为 unsafe）｜静态+注册
- [x] `settings_get(ns, key)` / `settings_put(ns, key, value)` — Settings 数据库（put 为 unsafe）｜静态+注册
- [x] `remount_rw(mount_point)` — 重新挂载为可写【unsafe】｜静态+注册
- [x] `reboot(mode)` — 重启/进 recovery/bootloader【unsafe】｜静态+注册
- [x] `battery_saver(on)` / `stay_awake(on)` — 省电与常亮开关【unsafe】｜静态+注册

## 批次 5 · 与 app 界面联动（只在 app 内嵌的 MCP 里可用）

> 单独 `python mcp_server.py` 跑的时候没有 GUI 桥，这些工具会返回一句说明。
> app 内嵌时 `qml_model._start_mcp` 会把 `mcp_server.ui = self` 接上。

- [x] `ui_panels()` — 左右两栏路径/活动栏/选中项/滚动位置｜静态+注册
- [x] `ui_navigate(panel, path)` — 让界面跳目录｜静态+注册
- [x] `ui_set_active(panel)` — 切换活动栏｜静态+注册
- [x] `ui_refresh(panel)` — 刷新面板｜静态+注册
- [x] `ui_select(panel, names)` / `ui_clear_selection(panel)` — 选中/清空｜静态+注册
- [x] `ui_open_file(path)` — 用 app 的编辑器打开｜静态+注册
- [x] `ui_toast(message)` — 界面弹提示｜静态+注册
- [x] `ui_theme(theme)` — 读/切主题（dark/light）｜静态+注册
- [x] `ui_memory()` — 内存/存储那三个数字（界面顶部用的）｜静态+注册
- [x] `ui_bookmarks()` / `ui_bookmark_add(...)` / `ui_bookmark_remove(path)` / `ui_bookmark_goto(path)` — 书签全套｜静态+注册
- [x] `ui_history()` — 访问历史｜静态+注册
- [x] `ui_mcp_status()` / `ui_mcp_toggle()` — MCP 自管理｜静态+注册
- [x] `ui_run_file(path, as_root)` — 用 app 的方式执行脚本【unsafe】｜静态+注册

## 批次 6 · 协议层改进

- [x] `list_dir`/`find_files`/`tree` 支持 `offset` 分页｜静态+注册
- [x] 列表类工具返回**单个 JSON** 文本块（修正"一个条目一段 content"）｜已验证：段数=1、structured=有
- [x] 给所有工具加注解：`readOnlyHint`/`destructiveHint`/`idempotentHint`｜静态+注册
- [x] `--unsafe=shell,apk,input,...` 细粒度危险开关（`--unsafe` 仍等价全开）｜静态+注册
- [x] 危险工具集中放在 `_register_unsafe()` 里按开关注册（**幂等**，app 反复启停安全）｜静态+注册
- [x] MCP Resources：手机文本文件暴露成资源模板（`phone://{path}`）｜静态+注册
- [x] MCP Prompts：`inspect_dir` / `debug_app` / `cleanup_space`｜静态+注册

> 注：`structured_output=True` + 裸 `dict` 返回类型本机 SDK **不支持**（要求强类型模型），
> 所以列表类工具走"返回单个 JSON 文本字符串"这条路 —— 实测 content 段数=1、structured=有，够用。

## 实机验证（2026-09-23，手机恢复后完成）

- [x] 全部只读工具实机跑一遍 → **71/71 PASS**（`cache/repro/mcp_runtime_check.py`）
- [x] 写类工具在 `/data/local/tmp/dsh_mcp_rt_<ts>/` 里跑一遍并清理（跑完目录已删、手机上无残留）
- [x] `screenshot` 返回的图片能正常显示（有效 PNG、PIL 可打开、缩放生效）
- [x] `ui_*` 工具在 app 内嵌 MCP 里实机验证（含"导航生效""选中真的落到界面"两项闭环）

**实机跑出来的两个真 bug（已修）**：

1. **`screenshot` 拿到的 PNG 是坏的** —— 原来用 `exec-out su -c 'screencap -p'`，
   su 的 pty 把 `\n` 转成 `\r\n`，文件头变成 `\x89PNG\r\r\n\x1a`。
   改成**不带 su** 的 `exec-out screencap -p`（必要时退回 `su -c 'screencap -p | base64'` 再解码）。
   修后：66121 字节、头 `\x89PNG\r\n\x1a\n`、PIL 正常打开。
2. **`upload` 上传失败** —— 目标目录通常是 `su mkdir` 建的（root 属主），
   `adb push` 以 shell 身份写不进去。改成先 staging 到 `/data/local/tmp` 再由 su 搬到位
   （文件走 `bridge.push_file`；目录 `adb push` 到不存在的目标时放的是**源目录的内容**，
   所以搬完要改回本名，否则手机上会留个 `.dsh_up_xxx` 怪名字）。

**按用户要求默认不暴露、因此没做实机演练的**：

- `reboot` / `remount_rw` —— 从危险组里摘出，单独放 `root` 组，
  **`--unsafe` 不带它、app 内嵌的 MCP 也不带它**，只有显式 `--unsafe=root` 才注册（已实测三档数量）。
- `input_tap/swipe/text/key`、`install_apk`、`uninstall_package`、`app_start`、`app_force_stop`、
  `prop_set`、`battery_saver`、`stay_awake` —— 会真操作设备/改系统状态，只验证了注册、命令拼装与参数拒绝，
  没有真去点屏幕/卸应用/重启（`settings_put` 用临时 key 做了增删回环，跑完删掉）。

## 追加：批量上传（用户点名要的接口）

```python
upload_files(remote_dir="/data/local/tmp", local_paths=["C:\\a\\1.txt", "D:\\b\\2.png", "C:\\c\\整个目录"])
```

返回 JSON：`{"remote_dir","pushed":[{"name","local","bytes"}],"skipped":[{"local","reason"}],
"total_bytes","staging_cleaned","ok"}`

实现要点（都是实机踩出来的）：
1. staging 目录要用 **shell 身份**（`adb shell mkdir`）建 —— root 建的目录 `adb push` 写不进去；
   而且 `adb push` 多源时目标**必须已存在**（单源才会顺手建，多源会报错）。
2. 目标目录常是 root 属主，所以 push 完由 root `mv` 搬进去。
3. **中文/非 ASCII 文件名**：Windows 下 `adb push` 传中文名会直接失败
   （`failed to copy ...`），所以先在电脑上复制成 ASCII 别名再推，到手机上用
   `base64 -d` 解出真名再改名（`_mv_as_unicode`）。
4. 同理，**所有工具的路径参数**统一用 `_q()` 包一层 base64（命令行里只出现 ASCII）——
   否则 `stat`/`chmod` 中文路径全会失败。改完实测 mkdir/write/exists/file_info/read/grep/
   find/du/chmod/rename/copy/hash/delete **中文路径 14 项全通**。
5. 目录名含非 ASCII 时直接说明不支持（请先改名或打包 zip），不冒险去改用户本机文件名。

**实测（`cache/repro/mcp_bulk_check.py`）**：17/17 PASS —— 多来源目录的 3 个文件 + 1 个目录、
中文名文件、内容/大小/子文件都对、staging 无残留、`overwrite=False` 会跳过、
坏路径/相对路径/空列表/重名都有明确拒绝或跳过原因、手机与本机都清理干净。

## 变更记录

- 2026-09-20：建清单（全部未实现）。
- 2026-09-20：批次 1~6 **全部实现**。校验方式＝`ast.parse` + `qmllint` + 桩 bridge 的
  JSON-RPC 注册/调用测试（`cache/repro/mcptools_check.py`，不开窗口、不连手机）。
  **实机验证等手机 USB 调试恢复后补**（见上一节）。
  - 安全工具 **53** 个；危险工具 **17** 个（`--unsafe` 或 `--unsafe=分组` 才注册，全开共 **70** 个）
  - 另加 1 个 Resource 模板 `phone://{path}`、3 个 Prompt
  - app 内嵌的 MCP 现在也把危险组全开（只绑 127.0.0.1），`_register_unsafe` 幂等
  - 界面联动（`ui_*`）走 `Bridge.uiCall` 信号排队到 GUI 线程；选中高亮经 `selectRequested` 落到 QML
- 2026-09-23：手机 USB 调试恢复，**实机验证 71/71 PASS**；修掉实机发现的两个 bug
  （`screenshot` 被 su 的 CRLF 弄坏 PNG、`upload` 因目标目录 root 属主而 push 失败）。
  按用户要求把 `reboot` / `remount_rw` 划到 `root` 组并**默认不暴露**。
  最终：默认 **53** 个、`--unsafe` **68** 个、`--unsafe=root` **70** 个；Resource 模板 1 个、Prompt 3 个。
- 2026-09-23（追加）：用户点名要"电脑→手机 批量推送"接口 → 新增 **`upload_files`**（一次多个文件 +
  目标手机目录），`upload` 改为复用它。顺手修掉 Windows 下 adb 的**编码坑**（中文文件名/中文路径），
  现在所有路径参数走 base64。计数变为：默认 **54** / `--unsafe` **69** / `--unsafe=root` **71**。
  回归：`mcp_runtime_check.py` **71/71 PASS**、`mcp_bulk_check.py` **17/17 PASS**。
