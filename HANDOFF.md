# Android Root 文件浏览器 — 项目交接文档

## 项目目标
PC 端双栏文件浏览器（MT 管理器风格），通过 adb + root 访问 Android 手机 `/data`、`/proc`、`/dev` 等目录。
支持拖拽上传、新建编辑文件直接保存到手机；同时暴露 MCP server 让 AI 也能操作手机文件。

---

## 最新进度（2026-09-18 更新）

### ✅ 已完成功能（稳定可用）

#### 图片查看弹窗
- 卡片弹窗：12px 圆角、描边、深浅主题配色
- Ctrl+滚轮以鼠标指针为中心缩放，双击还原，右上角显示缩放百分比
- 点卡片外或返回按钮关闭，浏览器界面在下面保持显示
- 弹窗尺寸缩小：最大 900x600，四周边距 160px
- 图片自动适应卡片大小（PreserveAspectFit）
- 返回按钮图标 35px，向上移动
- 滚轮事件拦截：弹窗打开时滚轮不穿透到下层文件列表
- 点击遮罩关闭：点击事件不穿透，不会误点下层文件夹

#### 文件列表 & 右键菜单
- 双栏布局，左默认 `/data`，右默认 `/storage/emulated/0`
- 右键菜单项：
  - 打开/进入
  - 复制路径
  - 重命名
  - 复制到对侧栏
  - 删除（带确认对话框）
  - **运行**（仅文件）：弹出确认框，可选 root 模式，打开新 cmd 窗口实时显示输出
  - **属性**：弹出属性对话框，显示基本信息 + 9 个权限复选框（所有者/用户组/其他 × 读/写/执行），确定后 chmod
- 拖拽上传：电脑文件拖到手机，后台线程上传，toast 显示进度
- 文件类型图标：文件夹、音频（mp3/wav/flac/ogg/m4a/aac）、代码文件（rc/sh/shell）、普通文档
- 所有图标适配深浅主题（深色自动切换 *_white.svg）

#### 设置侧边栏
- 顶部栏：项目名 + root 状态（绿色小字）+ 主题切换图标按钮（35px，纯图标）
- 存储状态进度条：显示已用百分比、可用/总容量（`df /data`，每 10 秒刷新）
- MCP Server 折叠抽屉（名称：网络）：
  - 展开/收起 chevron 图标（在最右边）
  - 状态指示：绿/灰圆点 + 运行中/未启动文字
  - 启动/停止按钮：一键启停 MCP server 进程
  - SSE 地址：点击复制到剪贴板

#### 书签系统（新增）
- **触发方式**：窗口底部 dock 栏（30px 高横条）向上滑超过 50px，书签面板从底部滑出
- **面板结构**：
  - 标题栏：书签标题 + 新建分组按钮 + 添加当前按钮 + 关闭按钮
  - 分组按钮行：一行胶囊按钮，显示"全部"和所有分组，点击筛选
  - 书签列表：每个书签显示文件夹图标 + 名称 + 备注/路径 + 所属分组
- **操作**：
  - 添加当前：自动取当前路径和文件夹名，加到当前选中的分组
  - 新建分组：单独按钮，只输入分组名即可
  - 左键书签：跳转路径，自动关闭面板
  - 右键书签：弹出菜单（编辑备注 / 移动到分组 / 删除）
- **数据存储**：`bookmarks.json`，全局共享，重启不丢

#### 其他
- **拖拽手机文件到电脑（2026-09-18 重做，同日晚修复了"拖放后行空白"bug，见下方"已修复"）**：
  - **必须按住 Ctrl 才能拖拽**：Bridge 全局 eventFilter 监听 Ctrl 按下/松开，暴露 `ctrlDown` 属性，QML 里 `DragHandler { enabled: rootObj.ctrlDown }`——不按 Ctrl 时 handler 彻底禁用，点击/滑动完全正常
  - Ctrl+点击多选，选中高亮实时更新（选中状态放 QML 侧 JS 对象，delegate 的 background Rectangle 绑定它，零 ListView 重载）
  - 选中通过 `rootObj.syncSelection(panel, names)` 同步到 `Panel.selected`
  - delegate 里 `DragHandler` 触发拖拽（被动抓取，和 MouseArea 点击不冲突），调 `startDrag(panel, name)`；多选时拖任意选中项整组拖出（多选尚未实测）
  - 后端：su cp -r → /sdcard 临时 → adb pull 缓存 → QDrag 拖本地 URL 列表
  - 拖拽浮标：QML 根节点 Rectangle（dragGhost，文件图标 + dragLabel，跟随鼠标）+ 根级/列表 DropArea onPositionChanged 更新位置；QDrag setPixmap（注意 PySide6 没有 setDragPixmap，只有 setPixmap）
  - drag.exec 用 try/finally 包住，异常时也复位 dragActive
  - 拖放结束后 panel.clearSelection() 清空高亮；点列表空白处或普通点击也会清空。注意：clearSelection 只清 Python 内部 selected 列表、不发 changed 信号（高亮归 QML 管，重载列表会导致视图 glitch/文件项消失）
  - 坑：DragEvent 没有 position 属性，坐标用 Qt.point(drag.x, drag.y)
  - 坑：Qt Quick Controls 2 的 onClicked 不带 mouse 参数拿不到 Ctrl 修饰键，点击统一用 delegate 内 MouseArea 处理并按 mouse.button 分流左右键
  - 坑：DragHandler 的 centroid.modifiers 不可靠（读不到 Ctrl），不要用它判断修饰键；用全局键盘跟踪 + enabled 绑定
  - 坑：DragHandler 拖放结束后 MouseArea 会补发一次 click，导致误进入目录/列表被顶掉，用 `dragJustEnded` 标志 + 400ms Timer 拦截
- 音频/视频文件：点击后 pull 到本地缓存，用系统默认播放器播放
- 深色/浅色主题切换
- MCP server 独立进程管理（从 UI 启停）
- 文件属性对话框：实时显示权限数字，随勾选实时更新

---

### ✅ 已修复（2026-09-18 晚）

#### 1. 拖放后被拖的那一行渲染空白 —— 已修复

**现象**：Ctrl+拖动某个文件/文件夹到资源管理器，拖放成功（文件确实落地、手机上文件还在），
但浏览页里**被拖的那一行变成空白**，其余行正常；手动刷新目录后恢复。

**根因（实测确认，不是猜的）**：**在被拖那一行的 DragHandler 信号里做长阻塞**，那一行的渲染节点就
会丢：`QDrag.exec()` 在 Windows 上是 OLE 嵌套消息循环（从 `DragHandler.onActiveChanged` 里同步调用），
而拖放前"没缓存过"时的 `adb pull` 同样会阻塞 GUI 线程好几秒——两种情况实测都会把那行的 delegate
从这一帧里弄丢，而 Qt 认为场景图是干净的，之后怎么重绘都补不回来。
证据（`cache/repro/harness.py` 复现测得）：
- 那一行不是"变淡/变灰"，而是**整条 band 只剩一个颜色** = 窗口底色 `#1C1B1F`（distinct=1），
  即 delegate 的像素完全没进这一帧；其余行 before/after 像素逐行完全一致（ink 数值相同）。
- delegate 本身是好的：`AFTER-DRAG idx=1 md=.recycle vis=true op=1 x=0 y=44 w=454 h=44 hovered=false`，
  拖放前后既没有 destroy 也没有 create。

**已实测排除的死路（都无效）**：
- 窗口级重绘：`QQuickWindow.update()` / `requestUpdate()` → 无效
- 逐 delegate `update()` → 无效；改 opacity 造成真实属性变化 → 无效
- `ListView.forceLayout()` → 无效
- `panel.refresh()` 重新列目录发模型 → **时灵时不灵**：QML 比较模型是"按内容"的，
  新一次 `ls` 的 mtime 等字段完全一样时模型被判为"没变"，ListView 根本不重填
- 先释放指针 grab 再开原生拖动（`enabled` 置 false + `Qt.callLater` 推迟 startDrag）→ 无效
- ~~setDragPixmap / DragEvent.position / clearSelection 重发信号~~（上一轮已排除）

**修复**：新增 `Panel.forceRebuild()`，在 `Bridge.startDrag()` 里调用——给模型第一行的 dict 塞一个
delegate 用不到的键（只换 dict/list 对象，不动 name/size/mtime 等显示字段），制造"内容差异"逼
ListView 真正重建 delegate；不重列目录、列表也不闪空。整个 `startDrag` 主体用 try/finally 包住，
**成功、失败、中途 return 都会走重建**（拖放前的阻塞式 `adb pull` 那条路径也会空白，所以必须覆盖）。

**验证**：`cache/repro/harness.py` 模拟 Ctrl+拖动并逐行比对像素：
- 修复前：被拖那一行 ink 1162 → **0**（对照组 4 次全部复现）
- 修复后：1162 → **1162**，14 行逐行像素完全一致（真实 app 2 次、复现副本 2 次）
- 拖放功能本身仍正常：目标目录里确实出现被拖的文件
- **Ctrl 多选整组拖出**：右面板 Ctrl+点 1/3/5 三行后拖出，目标目录拿到 3 个文件，被拖行 ink
  2029 → 2029（真实 app 连测 2 次都 OK）
- **拖没缓存过的文件夹**：`baidu`（21K）从手机 pull 下来后整目录拖出，目标目录出现 `baidu` 目录，
  被拖行 ink 1164 → 1164（这条路径以前是直接报错失败，见下面的 copytree 修复）

#### 2. Ctrl 多选之后不拖、松开 Ctrl，高亮一直留着 —— 已修复

**现象**：Ctrl+点几行选中后，如果不拖而直接松开 Ctrl，高亮（`#2a4d69`）一直留在那里。

**实测证据**（`harness.py --seltest`）：点前底色 `(28,27,31)` → 选中后 `(42,77,105)` →
松开 Ctrl 后 `(42,77,105)`（对照组：三行全部残留）。

**修复**：main.qml 里监听 `rootObj.ctrlDownChanged`，`ctrlDown` 变 false 且当前没有拖拽
（`!rootObj.dragActive`）时对左右两栏 `clearSel`。实测变成"点前 `(28,27,31)` → 选中 `(42,77,105)`
→ 松开后 `(28,27,31)`，无残留"（最后点的那行因为鼠标停在上面显示 hover 色，不是选中色）。
拖拽本身不受影响：拖出去落地后高亮也会被清掉（实测三行都回到窗口底色）。

#### 3. 顺手修掉的两个旧 bug

- **拖"没缓存过的文件夹"必失败**：`startDrag` 用 `shutil.copy2(local, drag_file)` 放载荷，而
  adb pull 一个目录时 `local` 自己就是目录，`copy2` 抛 `PermissionError`。新增
  `Bridge._copy_payload()`，目录走 `shutil.copytree`。
- **手机 /sdcard 攒下 `.tmp_drag_*.tmp` 空目录**：收尾用 `rm -f` 删中转目标，但那是目录，
  `rm -f` 删不掉。改成 `rm -rf`（两处，含多选分支）。实测拖完后手机不再新增中转目录。

#### 4. 拖拽时界面卡几秒 —— 载荷准备改成后台线程（2026-09-18 深夜）

**原来**：`startDrag` 在 QML `DragHandler.onActiveChanged` 里同步跑 `su cp -r` + `adb pull`，
大文件要卡好几秒（这正是"行空白"的诱因之一）。

**现在**：`startDrag` 只做三件事就立刻返回——记下要拖哪些、显示"正在准备…"跟手浮标、
起一个后台线程；线程里 `_prepareDragPayloads` 负责 pull + 复制载荷，好了发 `dragPrepDone`
（跨线程信号，自动排队）回 GUI 线程的 `_launchDrag` 再开原生拖放。

**硬约束**：Windows 上原生拖放必须在**鼠标左键按住**时启动，所以流程是
"按住并拖动 → 后台准备 → 准备好时你还按着就开拖"；准备期间标着"正在准备…"的浮标会跟着鼠标。
**松手就取消**（`_drag_watchdog` 每 200ms 查一次物理左键）。

**踩到的坑**：
- **不能用 `QGuiApplication.mouseButtons()` 判断松手** —— 那是 Qt 自己缓存的状态，指针离开本窗口
  后就过期了：实测拖到资源管理器那边松手，Qt 还以为左键按着，取消动作晚了 3.1 秒才发生。
  改用 Win32 `GetAsyncKeyState(VK_LBUTTON)`（`Bridge._leftButtonDown()`）→ 200ms 内就取消。
- 取消标记 `_drag_cancel` 必须在 worker 的每一项之前检查，否则用户都松手了还在接着 pull。
- 取消时**不能立刻重建 delegate**：这时 DragHandler 还持着指针 grab（松手事件发生在别的窗口里，
  本窗口收不到），带着 grab 重建反而会把那一行弄丢。正确顺序：禁用 handler 放掉 grab
  → 重建 delegate → 让列表滚 1px 再回位 → 恢复 handler。
- 重建 delegate 有**四个**触发点（`startDrag` 提前 return 的 finally、`_launchDrag` 的 finally、
  `_onDragPrepFailed`、看门狗取消），任何一条路退出都要走。

**验证**（沙箱 `cache/repro/harness.py`，加了 100ms 心跳日志）：
- 模拟 6 秒的慢 pull（`REPRO_SLOW_PREP=6`）+ 1.5 秒就松手：心跳**只在启动时有 0.28 秒空洞**，
  准备期间全程 ~100ms 一次跳动 → **GUI 没有卡住**
- 真实 app：热缓存单拖 ✓ 落 `BaiduNetdisk`；冷缓存单拖 ✓ 落 `baidu`（后台 pull）；
  Ctrl 多选 ✓ 落三个文件、14 行无空白；提前松手的情况见下面第 5 节的"已知残留"

#### 5. 拖拽的进一步优化 + 一个已知残留（2026-09-19 凌晨）

**优化**（都实测过）：
- **暂存目录从 `%TEMP%` 挪到 `cache/drag_stage`**（跟缓存同盘）→ 文件载荷直接**硬链接**过去，
  零拷贝（实测 500KB 载荷 0.28ms、和目标同一个 inode）；跨盘/目录才退回复制
- **pull 先落 `<缓存>.part` 再原子改名** → 中途失败/被取消不会留下半个文件被当成"已缓存"
  （老代码直接 pull 到缓存路径，中断后缓存就是坏的，下次会拖出个半成品）
- **取消时 `terminate()` 掉正在跑的 adb pull**，不再白拉几 MB；后面还没开始的项直接跳过
- 多选时跟手浮标显示 `正在准备 xxx（i/n）…`
- 诊断日志：`[drag] 看门狗取消…` / `[drag] 载荷就绪但鼠标已松开，取消…` / `[drag] 取消收尾…`

**"拖动时必须脱离列表、然后重新渲染吗？"—— 目前是的**，但代价比听起来小：
拖放结束后会**把这一栏可见的 delegate 全部重建一次**（不是重新列目录、也不是重来一遍数据），
约 13 个可见项、无 adb 调用、滚动位置不变、逐行像素比对完全一致。
更精细的几种修法都**实测无效**：hover 冻结（不让高亮在拖拽期间变）、`delegate.visible` 抖一下、
`delegate.update()`、`ListView.forceLayout()`、只滚 1px —— 这些都不能把丢失的那一行救回来，
只有真正重建 delegate 才行。

**已知残留（时序相关，未根治）**："拖一个没缓存过的大项、还没准备好就提前松手"这种情况，
**仍可能留下空白行**，而且时好时坏：
- 沙箱里人为让准备慢 6 秒的确定性取消：`重建 delegate + 列表滚 1px` 能修好（实测 ✓）
- 真实 app 上同样的取消时序（拉 4.5MB 的 `kugou` 途中松手）：timeline 显示那一行从松手起
  6.5 秒一直是空白（3 次连测都复现），但偶尔又会走成"正常拖放"路径而完好；没找到稳定修法
- 影响面：只在"大项 + 中途放弃"时出现；**拖成功的情况（单/多、冷/热）全部实测无空白**
- 绕过：点一下别的行或刷新目录就恢复。**根治方向是"预取"**（Ctrl+点选/悬停就先拉到缓存，
  准备阶段几乎不耗时，也就没机会中途松手）

**顺带堵住的副作用**：重建 delegate 会触发 QML 里的 `onModelChanged → contentY = restoreScroll()`，
而"已保存的滚动位置"只在点行/切目录时才更新。所以**列表滚下去之后**再拖文件，修好空白行的
同时会把列表拉回旧位置（实测：`contentY 281 → 0`，那一行 ink 从 773 跳成 1162）。
因此在两个 delegate 的 `DragHandler` 里各加一行 `xxxPanel.saveScroll(xxxList.contentY)`
（main.qml）先记住当前位置；加上之后实测 `contentY 281 → 281`，列表纹丝不动。

---

#### 6. 顶部"当前目录 / 文件数量"跟随焦点 + 手势自愈（2026-09-19 凌晨）

顶部那两行（main.qml：`text: rootObj.activeName === "left" ? leftPanel.path : rightPanel.path`，
以及下面一行的 `leftPanel.stats / rightPanel.stats`）本来就是"显示当前活动栏的目录和数量"。
实测点击行、进目录、切栏都能跟（探针读到的真实值：左栏进 `/data/anr` → 顶部目录 `/data/anr`、
数量 `文件夹 0  ·  文件 1`；右栏进 `baidu` → active=right、顶部 `/storage/emulated/0/baidu`）。

补上的两件事：

1. **滚动也算"焦点在这一栏"** —— 两个 `ListView` 加
   `onContentYChanged: if (!root.nudging) rootObj.setActive("left"/"right")`：
   只滚某一栏（不点击）顶部也会切过去。实测：只滚右栏 → 顶部像素变化 1673/27000；
   再滚回左栏 → 与最初只差 111（渲染噪声）。`setActive` 也加了"值没变就不发信号"。
2. **手势自愈看门狗** —— QML 的 DragHandler 用 `rootObj.setGestureActive(active)` 上报，
   Python 每 600ms 检查：如果"手势还活着但物理左键早松了"（松手发生在别的窗口上、本窗口收不到
   release，grab 一直被占着 → 整个界面点不动、顶部也不跟），就强制释放 grab + 取消未完成的拖拽
   + 重建 delegate。**只介入一次**（第一次写的时候会每 600ms 反复触发，
   每次都重建 delegate／滚一下，已修）。实测：拖完一次只打一条日志，之后点击/进目录照常。

注意：修复空白行用的 1px 滚动（nudge）期间用 `root.nudging` 屏蔽 `setActive`，
免得"修复动作"自己把焦点切走。

---

#### 7. 点开文本文件后"返回"点不动 / 卡在编辑器 —— 已修复（2026-09-19 凌晨）

**症状**：点一个普通 txt 打开编辑器后，点左下角"返回"有时没反应，就卡在编辑器里出不来。

**排查**（沙箱探针 + 在按钮附近逐点扫描）：
- 编辑器本身打开正常（状态日志 `idx=1`、`editPath` 正确）
- 按钮坐标：QML `mapToGlobal` 读到中心 **(472,708)、48×48**，但实测只有偏上一档的 **(472,690)** 才点得中；
  我起初按 (476,710) 点，一直不命中（差点误判成"按钮坏了"，其实是坐标/热区问题）
- **真凶是大文件排版卡死界面**：打开 1.5MB 的 txt 后，同一坐标连点，(470,686) 第 1 次没反应、
  到第 4 次（**3.8 秒**后）才生效；`iac-清理日志.txt`（3.3MB）那种更夸张。
  原因是 `TextArea` 把最多 2MB 文本按 `WrapAtWordBoundaryOrAnywhere` 排版，QML 排版极慢 →
  界面像死了一样，点按钮完全没反应。**完全对得上"有时候""卡那里了"**
- 顺带发现隐患：`StackLayout.currentIndex` 绑在 `editorView.visible` 上，而 **StackLayout 自己会写
  子项的 `visible`**（只显示 currentIndex 那一页）→ 两边互相打架，切换时机不稳定

**修复**：
1. 视图切换改成显式状态 `root.editorOpen`（`currentIndex: root.editorOpen ? 1 : 0`），不再读写子项
   `visible`；返回按钮、打开文件、图片打开三处都改用它
2. **大文件只读预览**：编辑器读取上限降到 400KB（`EDITOR_MAX_BYTES`），超出就 `readOnly`
   且路径行提示"（文件较大，只读预览前 400KB）"——这样也不会出现"截断了还能保存把原文件写坏"
3. 文本超过 2 万字符时**不自动换行**（`TextEdit.NoWrap`），排版开销立刻降下来
4. 兜底：按 **Esc** 也能退出编辑器（`Shortcut`）

**实测**（真实 app，用状态日志判定 + 点击计时）：
- 小文件 `a.txt`：点返回 **0.5s** 切回浏览器视图 ✓
- 1.5MB `c_big.txt`：点返回 **0.8s** 切回 ✓（改之前同一场景 3.8s，而且前几次点击被吃掉）

#### 8. 拖放后列表闪烁 / 滚动位置跳回开头（2026-09-19 凌晨）

**症状**：拖文件到电脑后浏览页会闪一下，有时直接跑回列表开头；底部 dock 的前进/后退点了也会
"先从开头、再跳回保存的滚动位置"。

**原因**（两条叠加）：
1. 滚动恢复是**"下一拍"**做的：`ListView.onModelChanged → Timer{interval:0} → contentY = restoreScroll()`
   → 模型一变，列表先按顶部渲染一帧，下一个事件循环回合才跳回保存的位置
   → 看到的就是"从开头又回到保存的滚动位置"
2. 修空白行必须的那步"重建 delegate"默认是**销毁 + 新建每一行** → 整个列表闪一下

**修复**：
1. 改成**同步恢复**：`onModelChanged: leftList.contentY = leftPanel.restoreScroll()`
   （去掉那两个 `interval: 0` 的 Timer）→ 模型变化和滚动位置在同一个回合内完成，不再有"顶部那一帧"
2. 两个 `ListView` 都加 **`reuseItems: true`**：模型变化时**复用** delegate 而不是销毁重建
   → 不再整列表闪；实测复用后"空白行"的修复仍然有效

**实测（真实 app）**：
- 普通拖拽：落地 `BaiduNetdisk`，被拖行 ink `1417 → 1417`（空白行修复照旧有效 ✓）
- **先滚 4 格再拖**：落地 `MT2`，14 行 ink 逐个一致（`755→755`、`773→773`…）→ **滚动位置没丢、没跳开头** ✓

#### 9. 底部 dock 按钮"点了没反应"，得重启 App 才好 —— 已找到真凶并修复（2026-09-19 凌晨）

**症状**：dock 上的 前进/后退/创建/同步同级/返回上级 有时候点了没反应。创建按钮点开一次、
点空白关掉，再点就再也弹不出来；重启 App 又正常。用户补充："有时候我是左右页滑动或者点击了后
再点 dock 就无效"。

**排查过程（每一步都有事件级证据，不是猜的）**：

1. 先在沙箱里量化"点不中"：给 dock 按钮加 `onPressedChanged` 日志
   → 干净点击：`创建 pressed=true` ✓；出问题的点击：**一条日志都没有**（事件根本没到按钮）
2. 再问 Qt 自己：`QGuiApplication.mouseButtons()=0`、`window.mouseGrabberItem()=None`
   → Qt 状态是干净的，不是"抓取没释放"，也不是"鼠标键卡住"
3. 关键一步：在 `QGuiApplication` 上装事件过滤器，把每个鼠标事件的**接收者**打出来：
   - 拖动**之前**按下：`who=ApplicationWindow` → **`who=Button`**（正常命中按钮）
   - 在 dock 工具条上**真的拖动过一次之后**按下：`who=ApplicationWindow` → **`who=ToolBar`**
     （事件被持续投递给工具条 item 自己，按钮再也拿不到，而且**永不自恢复**）
4. 最小复现：dock 上一次 40px 上滑 → 之后连点 8 次（换位置、移开鼠标、滚动列表、
   点面板空白、再滑一次）**全部无效**。干净启动下做同样的滚动/点行再点按钮，全部正常
   → 排除了"先交互"这个猜测，锁定"dock 上的 DragHandler 真的拖动过"

**原因**：dock 工具条的"上滑打开书签"手势用了 QML `DragHandler`。它一旦真的 grab 过一次，
Qt Quick 就把这个指针点的事件一直投递给 `ToolBar`（handler 的父 item），不再做子项命中测试
→ 5 个按钮全部失效。这是 Qt Quick 投递层的状态残留，QML 侧没有 API 能清掉
（试过 `enabled=false/true` 逼它放 grab：无效）。

**修复**：手势从 QML 挪到 **Python 侧**，QML 里一个指针处理器都不放：
- QML：`dockBar.reportRect()` 用 `mapToGlobal` 把工具条屏幕矩形上报（宽度/高度变化、
  窗口移动/缩放时都重报）；`Connections { onDockSwipeUp: bookmarksOpen = true }`
- Python（`qml_model.Bridge`）：`setDockRect(x,y,w,h)` + 40ms `QTimer` 轮询
  `GetAsyncKeyState(0x01)` / `GetCursorPos()`：按下瞬间落点在 dock 矩形内 → 记录起点 y，
  上滑 ≥55px → `dockSwipeUp.emit()`，松手复位

**实测（真实 app，`cache/repro/realcheck.py`，全程不拖拽、不写手机）**：
- QML 报错 0 行
- ① 干净点击「创建」→ 差异 20179 弹窗 ✅
- ② 40px 上滑**之后**再点「创建」→ 差异 19184 **仍然弹出 ✅（回归已修）**
- ⑥ 80px 上滑 → 差异 19120 书签面板打开 ✅（手势没丢）
- 沙箱里同一场景的 8 连点复测：修复后 ②⑤⑦⑧ 全部 `pressed=true` 命中（修复前 0/8）
- `cache/repro/uptest.py`（滚轮切焦点到右栏后）：点「返回上级」差异 7884 导航成功 ✅、
  紧接着点「创建」19151 弹窗 ✅（同一时刻两个按钮都活着）；`dockpeek.py` 里点「返回」7974 ✅

**顺带查清的两个"看似无反应"**：
- 按钮 `enabled` 绑定的是**当前活动面板**（`rootObj.activePanel.canGo*`）。左栏默认在根目录，
  所以"返回/返回上级"本来就是禁用的（按图标亮度可验证：禁用图标最亮值 ~120，可用 ~250）。
  真实按钮中心 x = **387 / 443 / 499 / 555 / 611**（不是 372/628，之前按 48+8 间距算错了）
- 40px 上滑如果松手时指针仍在按钮内，Qt 会当成点击 → 会弹出创建窗口。上滑要用 ≥55px，
  这样松手点在按钮外，点击会被取消（实测：上滑不产生 `弹窗 opened`）

**存储侧整改（同一轮一起做的，见下面第 10 条）**

#### 10. 拖拽的临时文件不再写到手机 /sdcard（2026-09-19 凌晨）

**背景（事故）**：harness 按序号盲拖，拖到过 `DCIM`；App 的 `_pullToCache` 会先
`su cp -r <源> /sdcard/.tmp_drag_xxx.tmp` 再 `adb pull`，而测试中途 kill 了 App，
`finally` 里的 `rm -rf` 没跑 → 手机上留下几十 GB 副本、存储被撑满。

**修复**：
1. **用户可见存储直接 pull**：`/storage/**`、`/sdcard/**` 走 `adb pull <源>`，
   不再往手机拷副本；只有 adb 读不到的系统路径才退回 `su cp -r`，且用完必删（`tmp` 为空串时跳过删除）
2. **启动清扫**：`Bridge.sweepStalePhoneTemps()`（启动 4 秒后 daemon 线程执行）
   只删 `/sdcard/.tmp_drag_*.tmp`，失败静默
3. **harness 体积护栏**：拖之前 `du -sk`，超过 50MB 直接拒绝
   （`DSH_ALLOW_BIG_DRAG=1` 可强行绕过）。实测拖 `Download`（9283.4 MB）被拒绝 ✅

**实测**：`adb pull /storage/emulated/0/Download/iac-次数.txt` 拉到 6 字节、与手机一致，
手机上 `.tmp_drag_*` 数量 = 0 ✅

#### 11. 右键菜单想关掉时"穿透"点到下面的文件/文件夹 —— 已修复（2026-09-20 凌晨）

**症状**：右键文件/文件夹弹出功能菜单，不想用了想点别处关掉 —— 结果这一下点到了下面的行：
点到文件直接进查看、点到文件夹直接进目录。

**原因**：`Menu` 是非模态 `Popup`，默认 `closePolicy` 里的 `CloseOnPressOutside`
**只负责"关"，不消费这次点击** → 关闭用的那一下继续落到下面的行上。

**修复**（三个菜单 `rowMenu` / `bookmarkMenu` / `moveGroupMenu` 都改）：
```qml
    Menu {
        modal: true                  // 让外面那一下被遮罩吃掉（关菜单 + 不穿透）
        Overlay.modal: Item {}       // 把遮罩换成空 Item：只吃点击，不要整屏变暗
    }
```
`bookmarkMenu` 的"移动到分组"顺手改成先 `bookmarkMenu.close()` 再弹子菜单，
免得两层 modal 互相挡。

**实测（真实 app，`cache/repro/menutest.py`，只点不拖、不写手机）**：

| 项 | 结果 |
|---|---|
| ① 右键一行 | 菜单卡片区变化 19015 菜单弹出 ✅（那一行同时被选中 → 蓝高亮） |
| ② 左键点菜单**外面** | 菜单关掉；**菜单盖不到的那半边列表只变了 1688**（= 清掉高亮那点量，没进目录/没进查看）✅；**高亮已还原** ✅ |
| ③ Esc 关菜单 | 同样：没穿透 ✅、高亮还原 ✅ |
| ④ 点菜单第一项「进入/打开」 | 画面确实变了（菜单项有效）✅ |
| ⑤ 菜单开着时右键另一处 | 菜单挪到新位置 ✅ |
| ⑥ 点「重命名…」（会弹对话框） | 对话框弹出 ✅；取消对话框后**高亮仍保留** ✅（点过功能就不算取消） |

**对照实验**（把 `modal` 改回 `false` 再跑同一套）：② 立刻变成
`行左键被触发 ❌` —— 即穿透复现，证明就是这个原因、也就是这两行在起作用。

**顺手修掉"取消后高亮不消失"**：右键会把那一行选中（蓝高亮 `(42,77,105)`）。
以前取消菜单时，是靠"穿透点中别的行"顺手把高亮冲掉的；穿透修掉之后高亮就留在那儿了。
现在 `rowMenu` 多了两个状态：
- `selBackup`：右键那一刻把该栏选中表 `Object.assign({}, root.selMap(panel))` 存一份
  （菜单开着时再右键别处只是挪菜单，不覆盖第一次的快照）
- `used`：每个 `MenuItem` 的 `onTriggered` 里置 true
- `onClosed`：`!used` 且 `selBackup !== null` → `root.setSelMap(panelName, selBackup)` 还原

即：**取消（点外面 / Esc）→ 高亮还原；点了菜单里的功能 → 高亮保留**（表示就在操作这一行）。
实测②③的 `(900,200)` 像素都回到初始的 `(28,27,31)` ✅

**踩坑（测试脚本层面，也记一下）**：
- "菜单外面"的坐标不能用 `(700,320)`：菜单从右键点向**右下**展开约 300px 高，
  那一点其实落在菜单里 → 点到"删除"之类的项弹出确认框，量到的全是那个对话框，
  一度误判成"穿透了"。正确选法：取菜单**左边**同一行的位置（如 `(600,190)`）。
- 判定要用"菜单盖不到的区域"：菜单自己占掉的那块，关掉时本来就会大变。
- **取帧前要把鼠标挪开**（本脚本用 `settle_grab()`）：鼠标停在某行上会有 hover 色 `(51,51,51)`，
  跟蓝色选中高亮 `(42,77,105)` 混在一起，会误判成"高亮没还原"。
- 真实 app 的 `console.log` 是能进日志的，但**前提是 QML 加载成功**：
  探针别和已有的 `Component.onCompleted` 撞（撞了会 `Property value set multiple times`
  整个 QML 不加载，日志里只剩 `failed to load component`，此时量到什么都是假的）。

#### 12. 右键菜单「运行」出现在 txt/json/zip/文件夹上 + 加执行确认（2026-09-20 凌晨）

**症状**：右键普通文件（txt / json / xml / zip / 7z）和文件夹，菜单里都有「运行」；
这东西本该只有 `.sh .rc .so` 这类才有。

**原因（两层）**：
1. 条件太宽：原来是 `visible: !rowMenu.isDir` —— 只要不是目录就给「运行」
2. **`MenuItem` 上的 `visible: false` 在 `Menu` 里根本不生效**！实测：
   - 把 `.xml`（判定为不该有运行）的菜单用键盘 Down×7 + Enter，**照样触发了「运行」**
     （日志里明确出现 `runDialog OPENED ad.xml`）
   - 这也解释了用户为什么在**文件夹**上也能看到「运行」（老代码对文件夹就是 `visible: false`）

**修复**：
1. 判定改成"像可执行文件"才算：
   ```qml
   readonly property var execExts: ["sh","rc","so","bash","zsh","ksh","run","bin","elf","py","pl","lua"]
   readonly property var coreExts: ["sh","rc","so","bash","zsh","ksh"]
   readonly property bool runnable: !isDir && (execExt || (ext === "" && hasExecBit))
   readonly property bool needConfirm: runnable && coreExts.indexOf(ext) < 0
   ```
   **不能只拿"带 x 位"当判据**：实测这台手机 `/sdcard/Download` 上的
   `c++液态玻璃.zip`、`LSPosed-….zip`、`nanosvg-master.zip` 的权限都是 `-rwxrwx---`（带 x），
   只按 x 位判就会让 zip 又冒出「运行」。所以以**后缀**为主，无后缀 + x 位才算（系统二进制那种）。
   行数据里的权限串从 `modelData.mode` 取（右键时一并塞给 `rowMenu.mode`）。
2. 「运行」不再用 `visible`，改成**动态增删**整项：
   ```qml
   runItem = runItemComp.createObject(null)
   rowMenu.insertItem(rowMenu.count, runItem)     // 追加到最后
   // 关闭/不满足条件时 removeItem + destroy
   ```
   试过但**不行的两种写法**（都实测过）：
   - `Instantiator { model: runnable ? 1 : 0; delegate: MenuItem {...} }` → 项挂在自己名下，
     不算 Menu 的直接子项，等于没加进去（`.py` 菜单项数还是 6、运行点不到）
   - `Repeater { model: ... }` → 能加进去，但项跑到**第 1 位**（顺序不对）
3. 不是脚本类型却点了「运行」→ 新加确认框：
   `「X」不是可执行文件（不是 .sh / .rc / .so 这类脚本）是否仍要执行？` 【取消】/【仍然执行】；
   「仍然执行」才进原来的运行框（带"使用 root 权限执行"勾选）。`.sh/.rc/.so`(+bash/zsh/ksh) 直接进运行框。
   （`runFile` 本身没动：仍然是先 `chmod +x` 再在新 cmd 窗口里执行。）

**实测（真实 app，`cache/repro/runtest.py`，只点不拖、不写手机；探针临时加、测完撤掉）**：

| 项 | 结果 |
|---|---|
| 逐行扫 `/sdcard/Download` 共 61 行 | 判定全对 ✅：`.py`/`.sh` 有「运行」；`.conf/.log/.zip/.json/.txt/.ini/.md/.wav` 和文件夹都没有 |
| `.py` 点「运行」 | 菜单项数 7、命中**第 7 项（最后）**→ **先弹确认框** ✅ |
| `.sh`（`爱弥斯启动.sh`） | `runnable=true / needConfirm=false` → 直接进运行框、不弹确认 ✅ |
| `.xml`（普通文件）点最后一项位置 | **弹了运行相关框=False** ✅（以前是 True —— 就是那个 hidden 项还能被触发） |
| 菜单项数 | 不该有的行 `count=6`，该有的行 `count=7` ✅ |
| 撤掉探针后冒烟 | QML 报错 0 行、右键菜单正常弹出 ✅ |

**踩坑**：
- **`MenuItem.visible: false` 不是"移除该项"**（见上）。以后要"条件性菜单项"就用
  `insertItem/removeItem` 动态来，别用 `visible`。
- 测试脚本读日志别用 `open().read()[byte_offset:]`：中文文件名是多字节，
  字节偏移当字符下标用会错位（本次因此只解析出前 3 行）。要 `open(..., "rb").seek(mark)` 再 decode。
- 点菜单项别再猜像素坐标（猜错过一次）：用键盘 Down×N + Enter，并让 N 从 7 递减试，
  顺便把"这一项排第几"测出来 —— 正是这样才发现 Repeater 把项插到了第 1 位。
- 差异判定要注意干扰项：选中高亮横跨整行、鼠标悬停色 `(51,51,51)`、
  以及"进目录后名字变了但布局没变"（差异只有几百像素）。取帧前先把鼠标挪开。

#### 13. 浏览页第一行「..」禁止右键菜单（2026-09-20 凌晨）

**需求**：`..` 是"返回上级"，右键它不该弹功能菜单。

**改法**：两个面板的行右键处理器里各加一行（`..` 直接 return，连选中都不动）：
```qml
    if (mouse.button === Qt.RightButton) {
        if (modelData.name === "..")
            return              // 「..」是返回上级，不给右键菜单
        ...
```
左键行为完全不变（仍然进上级目录）。

**实测（真实 app，`cache/repro/dotdot.py`，不需要 app 里的探针）**：

| 项 | 结果 |
|---|---|
| ① 右键「..」 | 菜单区域变化 **0** → 完全没弹菜单 ✅ |
| ② 右键普通一行（对照） | 变化 16561 → 菜单正常弹出 ✅ |
| ③ 左键点「..」 | 仍能返回上级 ✅（不受影响） |

**坑（这次差点又被带偏）**：直连真实 app 的脚本**必须先像 harness 那样把本机 DSH GUI(Edge) 窗口最小化**，
否则它可能压在 app 窗口上，截图像素里量到的是别的窗口 —— 第一次跑 ① 得到 9345，看着像"弹了菜单"，
实际是右下角那块"微亮区域"属于另一个窗口；最小化之后同样的测量是 0。

#### 14. 控制台刷 "Exception in callback ... ConnectionResetError(10054)"（2026-09-20 凌晨）

**现象**：跑着 app 时控制台突然打印
```
Exception in callback _ProactorBasePipeTransport._call_connection_lost()
...
ConnectionResetError: [WinError 10054] 远程主机强迫关闭了一个现有的连接。
```
看着像崩溃。

**是什么**：Windows 上 asyncio 的 ProactorEventLoop 在连接**收尾**时会对 socket 调
`shutdown(SHUT_RDWR)`（CPython `asyncio/proactor_events.py:166`）。如果这条连接已经被对端
RST 掉（MCP 客户端被强杀 / 直接断开 / 管道另一端先退出），这一行就抛 `ConnectionResetError(10054)`；
asyncio 把它交给**事件循环的默认异常处理器**打印出来 —— 只是噪音，**进程/事件循环/功能都正常**。

**来源**：本项目的 asyncio 只用在 MCP Server（app 内嵌那份跑在后台线程的 loop 里）。
也就是说这条横幅是"某个 MCP 客户端断开得不干净"引起的 —— 本次就是这样：我测 MCP 时
连着跑了几个客户端（包括被强杀的），你那个 app 实例的控制台就吃到了这几行。

**处理**：`mcp_server.quiet_disconnects(loop)`：只把 `ConnectionResetError` / `ConnectionAbortedError`
这一类收尾噪音吃掉（打印一行 `[mcp] 客户端连接已被对端重置（收尾噪音，已忽略）`），
其它异常照旧交给默认处理器。已接到两处：
- app 内嵌（`qml_model._start_mcp` 的 `run_mcp()` 里，建完 loop 立刻装）
- 单独跑 `mcp_server.py --transport http://…` 的 SSE 分支（自己建 loop 并装上）

**验证（`cache/repro/quiettest.py`）**：用 asyncio 自己的 `loop.call_exception_handler()`
复现那条横幅的形状：
| 项 | 结果 |
|---|---|
| ① 默认处理器 | 原样打印 `Exception in callback _ProactorBasePipeTransport._call_connection_lost()` ✅（复现） |
| ② 装 `quiet_disconnects` 后 | 只输出一行忽略提示，横幅消失 ✅ |
| ③ 换个 `ValueError` | 照旧上报（asyncio logger 收到 1 条）✅ 没把真错误吃掉 |

**没能做到的**：真实的"客户端 RST → app 内嵌 loop 打横幅"这条路径**没能稳定复现**
（uvicorn 自己的断开处理多数情况能兜住；试过 raw RST、SDK 客户端、硬杀客户端、关窗口都不出现）。
所以这是**降噪**处理，不是修复某个必现 bug；机制本身用 asyncio 的 API 验证过了。
回归：带修复启动 app + 跑完整 MCP 流程（连 `mcptest.py` 全部通过 ✅），app 输出干净、无残留。

#### 15. 启动时刷一屏 "TypeError: Cannot read property 'xxx' of null"（2026-09-23 记录）

**现象**：控制台在 `[莫奈] 色板加载` 之后刷几十上百条
`main.qml:NNN: TypeError: Cannot read property 'path'/'entries'/'theme'/'activePanel'/... of null`。
窗口可能还能出来，但整个界面是死的（没有目录、按钮无响应、MCP/内存/书签全是空）。

**含义**：`rootObj` / `leftPanel` / `rightPanel` 这三个**上下文属性**在那个进程里是 null。
它们只在 `qml_ui.py` 里注入（`ctx.setContextProperty(...)`），QML 里每个绑定 deref 一次就报一条，
所以是"一屏"而不是一条。

**排查**：逐行核对用户贴的行号（15/16=theme·monetColor、216/226=leftPanel.path·entries、
321/353=ctrlDown·folderColor、675/684/701/710=canGoBack/Forward/path/canGoUp、980=deviceInfo、
1461/1476/1505/1563=bookmarks、1778=activePanel、2192=bookmarkGroups …）**与本地文件完全一致**
→ 跑的是同一份 `main.qml`，不是版本差异。同一份文件本地连启三次（带/不带
`DSH_MCP_AUTOSTART=1`、隐藏/可见窗口）**都是 0 条 `of null`** → 属于"那个进程的 Python 侧"问题，
不是 QML 逻辑问题。两种可能：① 那些 QObject 被 Python GC 回收了
（PySide6 不会因为"挂进 QML 上下文"就替你持有引用，一旦回收 QML 侧就是 null）；
② 那一次根本没走到注入（`Bridge()`/引擎之前抛了异常但没打出来、或进程被半途处理掉）。

**已加固**：`qml_ui.py` 现在
1. 注入前检查三者非 None，是 None 就打印原因并 `exit(2)`（不再带着 null 去 load QML）；
2. `app._dsh_refs = (bridge, bridge.left, bridge.right)` 做**永久强引用**（防 GC）；
3. 注入后打一行自检：`[UI] 上下文属性注入: rootObj=ok leftPanel=ok rightPanel=ok (设备=…)`
   —— 以后再出现这个现象，看这行就知道是"没注入"还是"被回收"。

**还没做的（可选）**：QML 侧把几十处 `rootObj.xxx` 都写成 null 安全形式（`rootObj ? rootObj.x : 默认值`）。
属于兜底，改动面大，没做；先靠上面三条定位。

### 🐛 本次开发过程中踩过的坑（记录供避坑）

1. **WheelHandler 不能用 anchors** — PointerHandler 类组件不支持 anchors 属性，直接附加到父元素即可
2. **QML 事件传播是沿父链向上的** — 不是按 z 轴遍历兄弟元素，MouseArea 必须是需要接收事件的元素的祖先
3. **MouseArea 必须有高度** — 在布局里只设宽度不设高度，高度是 0，根本点不到
4. **QMimeData 在 QtCore 里，不在 QtGui 里** — PySide6 导入时要从 QtCore 导入
5. **QDrag.parent 不能随便传** — 传 Bridge QObject 不对，要传顶层窗口
6. **propagateComposedEvents + mouse.accepted = false 的矛盾** — 设 accepted = false 后 MouseArea 就收不到后续移动事件了
7. **delegate 里绑定方法调用不会自动更新** — 必须把状态放到 model 数据里
8. **修改 entries 列表会重载整个 ListView** — 每次 emit changed 都会重新加载所有 delegate
9. **Python list 传给 QML 每次都是新拷贝** — 不能用 indexOf 找对象索引，要用唯一 key（比如 path）来定位
10. **DragHandler 属性作用域问题** — DragHandler 里直接写变量名会写到全局，要通过 id.xxx 访问
11. **Dialog 的 implicitWidth 绑定循环** — 不要在 Dialog 上同时设 implicitWidth 和内部 ColumnLayout 的 width
12. **遮罩层 MouseArea 只拦截左键** — 右键会穿透到下面的页面，要显式设 acceptedButtons 包含 RightButton
13. **书签面板滚轮穿透** — 打开书签页时滚轮会滚到下面的浏览页，要在遮罩层加 WheelHandler 拦截
14. **QML 比较模型是"按内容"的** — 重新 emit 一个内容相同的 list（哪怕换了新的 list/dict 对象）
    不会让 ListView 重填 delegate，必须造出内容差异才会重建（拖放空白 bug 的修复就靠这一点）
15. **QDrag.exec() 是 OLE 嵌套消息循环** — 从 QML 指针处理器的信号里同步调用它，会弄丢被拖
    那一行的渲染节点，且只有重建 delegate 能恢复（详见"已修复"）
16. **QML 指针处理器不要放在承载按钮的工具条上** — ToolBar 上挂 DragHandler，一旦真的拖动过
    一次，Qt Quick 会把该指针点的事件一直投递给 ToolBar 自己（事件接收者日志 `who=ToolBar`
    而不是 `who=Button`），按钮从此收不到按下、且不会自恢复。要在这类区域做手势，改用
    Python 侧轮询物理鼠标状态（见"已修复"第 9 条）
17. **别用 `QGuiApplication.mouseButtons()` 判断物理按键** — 那是 Qt 缓存的，指针在别的窗口
    按下/松开它会过期；查真实按键用 `GetAsyncKeyState` / `GetCursorPos`
18. **给 QML 调用的 Python 方法必须加 `@Slot(...)`** — 只写 `def foo(self, ...)` 时 QML 报
    `Property 'foo' ... is not a function`（本次诊断卡了一轮）
19. **PowerShell 批量改代码很危险** — `-replace '\r?\n\s+xxx'` 之类会把缩进吃掉，
    本次因此两次弄坏 harness（`IndentationError` / `expected an indented block`）。
    改代码用 edit 工具逐块改，改完立刻 `ast.parse` 验语法
20. **测试脚本按序号盲拖会拖到大目录** — 曾拖到 `DCIM` 并因中途 kill App 在手机留下几十 GB
    副本。拖之前必须查体积（见"已修复"第 10 条），且不要在拷贝/拉取进行中 kill App

---

## 文件结构
```
N:\TooL\glq\
├── adb_bridge.py      # 核心层：AdbBridge 类，读写文件、列目录、执行 shell
├── qml_model.py        # QML 暴露的 Python 模型层：Panel + Bridge + 书签管理
├── qml_ui.py           # 入口（1KB，启动 QML）
├── main.qml            # QML 界面（~2100行）
├── mcp_server.py       # MCP server（SSE，端口 8744）
├── bookmarks.json      # 书签数据（自动生成）
├── ui.py               # 旧版 PySide6 widgets UI（已弃用）
├── svg/                # 图标（黑色原版 + *_white.svg 深色版）
├── cache/images/       # 图片/音频缓存（运行时自动创建）
├── cache/repro/        # 复现/回归沙箱（harness.py 模拟 Ctrl+拖动并逐行比对像素，
│                       # 以及带日志的 main.qml/qml_model.py 副本），见该目录 README.md
│                       # realcheck.py=直连真实 app 验证 dock/手势；dockpeek.py=读按钮状态
└── HANDOFF.md          # 本文档
```

## 关键路径
- Python：`C:\Users\Administrator\AppData\Local\Python\pythoncore-3.14-64\python.exe`（Python 3.14）
- adb：`N:\TooL\adb\platform-tools-latest-windows\platform-tools\adb.exe`（已在 PATH）
- 设备序列号：`e9142eeb`，root 可用（uid=0）
- MCP SSE：`http://127.0.0.1:8744/sse`

## 运行命令
```powershell
# UI
cd N:\TooL\glq
& "C:\Users\Administrator\AppData\Local\Python\pythoncore-3.14-64\python.exe" -u qml_ui.py

# MCP server（手动启动）
& "C:\Users\Administrator\AppData\Local\Python\pythoncore-3.14-64\python.exe" mcp_server.py --unsafe --transport http://127.0.0.1:8744
```

## 技术栈
- PySide6 6.11.2（QML + QtQuick.Controls.Material）
- MCP 2.2.0（MCPServer，SSE transport）
- adb su -c 通道访问 root 文件系统

---

## 下一步建议（优先级排序）

1. **书签跟手效果** — 现在是松手才打开，理想是拖动过程中面板跟着鼠标一起上浮
2. **视频缩略图** — 需 ffmpeg 抽帧
3. **图片列表缩略图** — 后台线程 pull 后用 QImageReader 缩小
4. **书签编辑名称** — 现在只能编辑备注，不能改书签名
5. **书签拖拽排序** — 手动调整书签顺序
6. **拖拽的进度提示 / 预取** — 现在只有"正在准备 xxx…"的跟手浮标 + toast，大文件要一直按着鼠标等，
   用户容易以为没反应就松手（松手=取消）。可以：浮标上加进度条；或者 Ctrl+点选/悬停时就**预取**到
   缓存，这样真正拖的时候基本是热的（预取要限制大小，别把大目录全拉下来）
