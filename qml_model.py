"""
qml_model.py — QML 暴露给前端的 Python 模型层。
"""
from __future__ import annotations

import os
import sys
import json
import re
import shlex
import shutil
import subprocess
import tempfile
import threading
import time
from pathlib import Path, PurePosixPath

import monet
from device_link import DeviceLink, endpoint

from PySide6.QtCore import QObject, QUrl, Property, Signal, Slot, Qt, QProcess

from adb_bridge import AdbBridge, NO_WINDOW
from PySide6.QtGui import QCursor, QDesktopServices, QGuiApplication

# 资源路径（兼容打包环境）
def get_resource_path(relative_path):
    if hasattr(sys, '_MEIPASS'):
        return os.path.join(sys._MEIPASS, relative_path)
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), relative_path)

# 用户数据目录（打包后放在 exe 旁边，方便用户找）
def get_user_data_dir():
    if hasattr(sys, '_MEIPASS'):
        # 打包后，用户数据放在 exe 同目录
        if sys.platform == "win32":
            return os.path.dirname(sys.executable)
        from PySide6.QtCore import QStandardPaths
        return os.path.join(QStandardPaths.writableLocation(
            QStandardPaths.StandardLocation.GenericDataLocation), "DnyManager")
    return os.path.dirname(os.path.abspath(__file__))

# 图片缓存目录
CACHE_DIR = os.path.join(get_user_data_dir(), "cache", "images")
os.makedirs(CACHE_DIR, exist_ok=True)

EDITOR_MAX_BYTES = 400_000   # 编辑器预览上限：再大 QML 自动换行会卡死界面

IMAGE_EXTS = {".jpg", ".jpeg", ".png", ".gif", ".webp", ".bmp"}
AUDIO_EXTS = {".mp3", ".wav", ".flac", ".ogg", ".m4a", ".aac"}
VIDEO_EXTS = {".mp4", ".mkv", ".avi", ".webm", ".mov"}


class Panel(QObject):
    """一个文件面板。"""

    changed = Signal()

    def __init__(self, bridge: AdbBridge, name: str, parent=None):
        super().__init__(parent)
        self.bridge = bridge
        self._name = name
        self._path = "/"
        self._entries: list[dict] = []
        self._back: list[str] = []
        self._forward: list[str] = []
        self._scroll_map: dict[str, float] = {}
        self.selected: list[str] = []  # 选中的文件名列表

    @Property(str, notify=changed)
    def name(self):
        return self._name

    @Property(str, notify=changed)
    def path(self):
        return self._path

    @Property(list, notify=changed)
    def entries(self):
        return self._entries

    @Property(str, notify=changed)
    def stats(self):
        dirs = sum(1 for e in self._entries if e["isDir"] and e["name"] != "..")
        files = sum(1 for e in self._entries if not e["isDir"])
        return f"文件夹 {dirs}  ·  文件 {files}"

    @Slot(int)
    def activateRow(self, idx: int):
        if idx < 0 or idx >= len(self._entries):
            return
        e = self._entries[idx]
        if e["isDir"]:
            self.navigate(self.fullPath(e["name"]))
        else:
            self._openFile(self.fullPath(e["name"]))

    def _openFile(self, path: str):
        pass

    @Slot(str)
    def navigate(self, p: str):
        p = os.path.normpath(p).replace("\\", "/")
        if not p.startswith("/"):
            p = "/" + p
        if p == self._path:
            return
        self._back.append(self._path)
        self._forward.clear()
        self.selected.clear()  # 切换目录清空选中
        self._load(p)

    def _load(self, p: str):
        self._path = p
        self.selected.clear()
        try:
            es = self.bridge.list_dir(p)
        except Exception as e:
            self._entries = [{"name": f"[错误] {e}", "isDir": False, "size": "-", "mode": "", "mtime": "", "selected": False}]
            self.changed.emit()
            return
        rows = [{"name": "..", "isDir": True, "size": "", "mode": "", "mtime": "", "selected": False}]
        rows += [
            {"name": e.name, "isDir": e.is_dir,
             "size": "" if e.is_dir else self._fmt_size(e.size),
             "mode": "" if e.is_dir else e.mode,
             "mtime": e.mtime,
             "selected": False}
            for e in sorted(es, key=lambda x: (not x.is_dir, x.name.lower()))
        ]
        self._entries = rows
        self.changed.emit()

    @staticmethod
    def _fmt_size(n: int) -> str:
        for unit in ("B", "K", "M", "G"):
            if n < 1024:
                return f"{n}{unit}"
            n //= 1024
        return f"{n}T"

    @Slot()
    def back(self):
        if self._back:
            self._forward.append(self._path)
            self._load(self._back.pop())

    @Slot()
    def forward(self):
        if self._forward:
            self._back.append(self._path)
            self._load(self._forward.pop())

    @Slot()
    def up(self):
        p = PurePosixPath(self._path)
        parent = str(p.parent) if str(p.parent) != self._path else "/"
        self.navigate(parent)

    @Slot(str)
    def toggleSelect(self, name: str):
        """Ctrl+点击切换选中状态"""
        for e in self._entries:
            if e["name"] == name:
                e["selected"] = not e.get("selected", False)
                break
        # 同步维护 selected 列表（给拖拽用）
        if name in self.selected:
            self.selected.remove(name)
        else:
            self.selected.append(name)
        self.changed.emit()

    @Slot()
    def clearSelection(self):
        # 高亮由 QML 侧选中表管理，这里只清 Python 内部状态，不重载列表
        self.selected.clear()

    @Slot(str, result=str)
    def fullPath(self, name: str) -> str:
        if name == "..":
            p = PurePosixPath(self._path)
            return str(p.parent) if str(p.parent) != self._path else "/"
        return self._path.rstrip("/") + "/" + name

    @Slot()
    def refresh(self):
        self._load(self._path)

    @Slot()
    def forceRebuild(self):
        """逼 ListView 真正重建 delegate（列表不闪空）。

        用途：原生拖放（QDrag.exec）跑的是 OLE 嵌套消息循环，期间被拖那一行的
        delegate 渲染节点会丢失：拖放结束后整行变空白（只剩窗口底色），而且窗口
        update()、delegate.update()、改属性、forceLayout()、refresh() 都救不回来
        （都实测过），只有真正重建 delegate 才能恢复。

        QML 比较模型是"按内容"的，所以必须造出一个内容差异：这里给第一行的 dict
        塞一个 delegate 用不到的键（只换 dict/list 对象、不动 name/size/mtime 等
        显示字段），ListView 看到模型变了就重建 delegate，界面不会闪空。
        """
        if self._entries:
            self._entries = list(self._entries)
            first = dict(self._entries[0])
            self._rebuild_tick = getattr(self, "_rebuild_tick", 0) + 1
            first["_rebuild_tick"] = self._rebuild_tick
            self._entries[0] = first
        self.changed.emit()

    @Slot(float)
    def saveScroll(self, y: float):
        self._scroll_map[self._path] = y

    @Slot(result=float)
    def restoreScroll(self) -> float:
        return self._scroll_map.get(self._path, 0.0)

    # ---- 给底部工具条按钮用：把"点了没反应"的情况变成按钮直接置灰 ----
    @Property(bool, notify=changed)
    def canGoBack(self) -> bool:
        return len(self._back) > 0

    @Property(bool, notify=changed)
    def canGoForward(self) -> bool:
        return len(self._forward) > 0

    @Property(bool, notify=changed)
    def canGoUp(self) -> bool:
        return self._path.rstrip("/") != ""


class Bridge(QObject):
    """root 暴露给 QML。"""

    programOutput = Signal(str, bool)
    fileOpened = Signal(str, str, bool)   # path, content, 是否被截断（只读预览）
    imageOpened = Signal(str)  # local path
    themeChanged = Signal(str)
    activeChanged = Signal()
    toastMessage = Signal(str)
    uploadFinished = Signal(str, bool, str)  # panelName, ok, message
    mcpStatusChanged = Signal(bool)
    _mcpEnded = Signal(str)
    memInfoChanged = Signal()
    dragReady = Signal(str)  # 拖拽准备完成，参数是本地文件路径
    ctrlDownChanged = Signal(bool)  # Ctrl 键按下/松开（QML 用它启用拖拽）
    dragActiveChanged = Signal(bool)
    dragInfoChanged = Signal()
    dragPrepDone = Signal(list, str)   # 载荷准备好了：[(文件名, 本地路径)], 浮标文字
    dragPrepFailed = Signal(str)       # 载荷准备失败
    dragAbortChanged = Signal()        # 取消拖拽时让 QML 先松掉手势（DragHandler 的 grab）
    dragNudge = Signal()               # 重建完 delegate 之后让 QML 滚 1px 逼列表重排
    dockSwipeUp = Signal()             # 在 dock 工具条上向上滑（Py 侧检测，见 _checkDockSwipe）
    # MCP 工具跑在**另一个线程**里，不能直接摸界面 —— 统一发这个信号，排队到 GUI 线程执行
    # （见 _on_ui_call；__init__ 里用 QueuedConnection 接上）
    uiCall = Signal(str, list)
    selectRequested = Signal(str, list)   # 请求 QML 设置选中表（界面高亮）

    MCP_PORT = 8744
    BOOKMARKS_FILE = os.path.join(get_user_data_dir(), "bookmarks.json")

    deviceChanged = Signal()
    schemesChanged = Signal()
    syncingChanged = Signal()
    _schemeReady = Signal(str, object, bool)
    _cache_path = Path(CACHE_DIR).parent / "monet.json"

    def __init__(self):
        super().__init__()
        self._shutdown_lock = threading.RLock()
        self._closing = False
        self.bridge = AdbBridge()
        self._device_connected = False
        self.bridge.require_selection = True
        self.link = DeviceLink(self.bridge.adb_path, self._cache_path.with_name("trusted_link.json"))
        self._program = None
        self._polling = False
        self._pending_link = None
        self._link_busy = False
        self._link_message = ""
        self._device_list = []
        self._linkDone.connect(self._apply_link)
        try:
            self.bridge.serial = self.link.poll(None, automatic=False)
            self._device_connected = bool(self.bridge.serial)
        except Exception as exc:
            self._link_message = str(exc)
        self.left = Panel(self.bridge, "left")
        self.right = Panel(self.bridge, "right")
        self._panels = {"left": self.left, "right": self.right}
        self._active = "left"
        self._theme = "dark"
        self._mcpEnded.connect(self._on_mcp_end)
        self._mcp_running = False
        self._mcp_thread = None
        self._mcp_server = None
        self._mem_total = 0
        self._mem_available = 0
        self._schemes = monet.load_cache(self._cache_path)
        self._syncing = False
        self._schemeReady.connect(self._apply_scheme)
        self.deviceChanged.connect(self._sync_device_colors)
        self._sync_device_colors()
        self._history = []  # 历史记录
        self._ctrl_down = False
        self._drag_active = False
        # 拖拽载荷后台准备的状态
        self._drag_prep_running = False
        self._drag_panel = None
        self._drag_cancel = False
        self._pull_proc = None      # 正在跑的 adb pull（用户取消时掐掉它）
        self._drag_aborting = False
        self._gesture_active = False
        from PySide6.QtCore import QTimer
        # 手势看门狗：DragHandler 还活着但左键已经松开 → 强制释放（否则界面卡住点不动）
        self._gesture_watchdog = QTimer(self)
        self._gesture_watchdog.setInterval(600)
        self._gesture_watchdog.timeout.connect(self._checkStuckGesture)
        self.dragPrepDone.connect(self._launchDrag)
        self.dragPrepFailed.connect(self._onDragPrepFailed)
        # 准备载荷期间盯着鼠标：用户松手了就立刻取消（原生拖放本来也必须按住才能启动）
        from PySide6.QtCore import QTimer
        self._drag_watchdog = QTimer(self)
        self._drag_watchdog.setInterval(200)
        self._drag_watchdog.timeout.connect(self._checkDragButton)
        # 启动后加载书签和历史
        self.loadBookmarks()
        self._drag_label = ""
        # 全局监听 Ctrl 键状态，供 QML 决定是否启用拖拽
        from PySide6.QtGui import QGuiApplication
        QGuiApplication.instance().installEventFilter(self)
        # MCP 界面动作：用 QueuedConnection 保证 _on_ui_call 一定在 GUI 线程里跑
        from PySide6.QtCore import Qt as _Qt
        self.uiCall.connect(self._on_ui_call, _Qt.ConnectionType.QueuedConnection)
        # 加载书签
        self._bookmarks = []
        self.loadBookmarks()
        self.left._openFile = self._openFile
        self.right._openFile = self._openFile
        # 定时检测设备连接
        self._device_timer = QTimer(self)
        self._device_timer.timeout.connect(lambda: self.linkAction("poll", "", 0))
        self._device_timer.start(1500)
        QTimer.singleShot(300, lambda: self.linkAction("poll", "", 0))
        # 定时刷新内存信息
        self._mem_timer = threading.Timer(5.0, self._refresh_mem)
        self._mem_timer.daemon = True
        self._mem_timer.start()
        # dock 工具条上滑手势：Py 侧轮询物理鼠标状态（40ms 一次，开销极小）
        self._dock_rect = None
        self._dock_swipe_armed = False
        self._dock_swipe_fired = False
        self._dock_swipe_y0 = 0
        from PySide6.QtCore import QTimer
        self._dock_timer = QTimer(self)
        self._dock_timer.setInterval(40)
        self._dock_timer.timeout.connect(self._checkDockSwipe)
        self._dock_timer.start()
        # 启动 4 秒后清扫手机上可能残留的 .tmp_drag_*.tmp（上次被强杀留下的副本会占满存储）
        self._sweep_timer = threading.Timer(4.0, self.sweepStalePhoneTemps)
        self._sweep_timer.daemon = True
        self._sweep_timer.start()

    def _notify(self, name, *args):
        # 与 shutdown 串行化，避免检查对象之后、emit 之前 Qt 已销毁信号源。
        with self._shutdown_lock:
            if not self._closing:
                getattr(self, name).emit(*args)

    @Slot()
    def shutdown(self):
        with self._shutdown_lock:
            if self._closing:
                return
            self._closing = True
            self._mem_timer.cancel()
            self._sweep_timer.cancel()
        for timer in (self._device_timer, self._dock_timer,
                      self._gesture_watchdog, self._drag_watchdog):
            timer.stop()
        QGuiApplication.instance().removeEventFilter(self)
        self._drag_cancel = True
        pull = self._pull_proc
        if pull and pull.poll() is None:
            pull.terminate()
        self._stop_mcp()
        if self._mcp_thread and self._mcp_thread.is_alive():
            self._mcp_thread.join(timeout=1)

    # ---- Ctrl 键全局跟踪 ----

    def eventFilter(self, obj, event):
        from PySide6.QtCore import QEvent, Qt
        t = event.type()
        if t in (QEvent.Type.KeyPress, QEvent.Type.KeyRelease) and event.key() == Qt.Key.Key_Control:
            down = t == QEvent.Type.KeyPress
            if down != self._ctrl_down:
                self._ctrl_down = down
                self.ctrlDownChanged.emit(down)
        elif t == QEvent.Type.ApplicationDeactivate and self._ctrl_down:
            self._ctrl_down = False  # 切走窗口时防止状态卡住
            self.ctrlDownChanged.emit(False)
        return super().eventFilter(obj, event)

    @Property(bool, notify=ctrlDownChanged)
    def ctrlDown(self):
        return self._ctrl_down

    @Property(bool, notify=dragActiveChanged)
    def dragActive(self):
        return self._drag_active

    @Property(str, notify=dragInfoChanged)
    def dragLabel(self):
        return self._drag_label

    def _openFile(self, path: str):
        self.openFile(path)

    @Property(str, notify=activeChanged)
    def activeName(self):
        return self._active

    @Slot(str)
    def setActive(self, name: str):
        if name == self._active:
            return                      # 已经在这一栏了，不必再发信号（滚轮会频繁调用）
        self._active = name
        self.activeChanged.emit()

    # ---- 给 MCP 用的"界面动作"入口（跑在 GUI 线程） ----

    @Slot(str, list)
    def _on_ui_call(self, action: str, args: list):
        """MCP 工具请求的界面动作在这里执行（已排队到 GUI 线程，见 __init__）。"""
        a = list(args or [])
        try:
            def _panel(name):
                return self.left if str(name).lower().startswith("l") else self.right

            if action == "navigate":
                _panel(a[0]).navigate(a[1])
            elif action == "setActive":
                self.setActive("left" if str(a[0]).lower().startswith("l") else "right")
            elif action == "refresh":
                if a and a[0]:
                    _panel(a[0]).refresh()
                else:
                    self.left.refresh()
                    self.right.refresh()
            elif action == "select":
                self.selectRequested.emit(a[0], list(a[1] or []))
            elif action == "openFile":
                self.openFile(a[0])
            elif action == "toast":
                self.toastMessage.emit(str(a[0]))
            elif action == "theme":
                self.setTheme(str(a[0]))
            elif action == "bookmarkAdd":
                self.addBookmark(a[0], a[1] if len(a) > 1 else "",
                                 a[2] if len(a) > 2 else "", a[3] if len(a) > 3 else "默认")
            elif action == "bookmarkRemove":
                self.removeBookmarkByPath(a[0])
            elif action == "bookmarkGoto":
                self.gotoBookmarkByPath(a[0])
            elif action == "mcpToggle":
                self.toggleMcp()
            elif action == "runFile":
                # 传进来的是绝对路径：找出它在哪一栏，再按 app 原本的"面板+文件名"方式执行
                target = a[0]
                for p in (self.left, self.right):
                    root = p.path.rstrip("/")
                    if target.startswith(root + "/"):
                        self.runFile(p.name, target[len(root) + 1:],
                                     bool(a[1]) if len(a) > 1 else True)
                        return
                self.toastMessage.emit(f"运行失败：{target} 不在左右两栏的当前目录里")
            else:
                self.toastMessage.emit(f"未知的界面动作: {action}")
        except Exception as e:
            self.toastMessage.emit(f"界面动作 {action} 失败: {e}")

    @Slot(bool)
    def setGestureActive(self, active: bool):
        """QML 的 DragHandler 进入/离开 active 时通知一声。

        松手如果发生在别的窗口上，本窗口收不到 release，DragHandler 会一直占着指针 grab，
        整个界面就点不动了（顶部"当前目录/数量"也跟着不更新）。这里开看门狗，发现
        "手势还活着但左键早就松了"就强制把它放掉。
        """
        self._gesture_active = active
        if active:
            self._gesture_watchdog.start()
        else:
            self._gesture_watchdog.stop()

    def _checkStuckGesture(self):
        if not self._gesture_active:
            self._gesture_watchdog.stop()
            return
        if self._leftButtonDown():
            return                      # 用户还按着，属于正常拖拽
        # 只处理一次：处理完立刻收手，等 QML 下次再报 activeChanged 才重新武装
        self._gesture_active = False
        self._gesture_watchdog.stop()
        print("[drag] 手势卡住（左键已松但 DragHandler 还活着）→ 强制释放")
        if self._drag_prep_running or self._drag_panel is not None:
            self._abortDrag("已松开鼠标，拖拽取消", self._drag_panel)
        else:
            from PySide6.QtCore import QTimer
            panel = self._panel(self._active)
            self._drag_aborting = True
            self.dragAbortChanged.emit()
            QTimer.singleShot(250, lambda p=panel: self._finishDragAbort(p))

    @Property(QObject, notify=activeChanged)
    def activePanel(self):
        return self.left if self._active == "left" else self.right

    @Slot()
    def syncOther(self):
        other = self.right if self._active == "left" else self.left
        other.navigate(self.activePanel.path)

    @Slot(str)
    def openFile(self, path: str):
        ext = os.path.splitext(path)[1].lower()
        if ext in IMAGE_EXTS:
            try:
                import subprocess, shlex
                local = os.path.join(CACHE_DIR, path.replace("/", "_").replace(":", "_"))
                if not os.path.exists(local):
                    # 先 su cp 到 /sdcard 临时位置，再 adb pull（避免 pty CRLF 损坏二进制）
                    tmp = f"/sdcard/.tmp_thumb_{abs(hash(path))}.tmp"
                    self.bridge.exec_shell(f"su -c {shlex.quote(f'cp {shlex.quote(path)} {tmp} && chmod 644 {tmp}')}", timeout=15)
                    cmd = self.bridge._base() + ["pull", tmp, local]
                    subprocess.run(cmd, capture_output=True, timeout=60, check=True, creationflags=NO_WINDOW)
                    self.bridge.exec_shell(f"rm -f {tmp}", timeout=5)
                self.imageOpened.emit(QUrl.fromLocalFile(local).toString())
                return
            except Exception as e:
                print("image pull error:", e)
        if ext in AUDIO_EXTS or ext in VIDEO_EXTS:
            try:
                import subprocess, shlex
                local = os.path.join(CACHE_DIR, path.replace("/", "_").replace(":", "_"))
                if not os.path.exists(local):
                    # 先 su cp 到 /sdcard 临时位置，再 adb pull
                    tmp = f"/sdcard/.tmp_media_{abs(hash(path))}.tmp"
                    self.bridge.exec_shell(f"su -c {shlex.quote(f'cp {shlex.quote(path)} {tmp} && chmod 644 {tmp}')}", timeout=15)
                    cmd = self.bridge._base() + ["pull", tmp, local]
                    subprocess.run(cmd, capture_output=True, timeout=120, check=True, creationflags=NO_WINDOW)
                    self.bridge.exec_shell(f"rm -f {tmp}", timeout=5)
                # 用系统默认播放器打开
                if not QDesktopServices.openUrl(QUrl.fromLocalFile(local)):
                    raise OSError("系统找不到可用的播放器")
                self.toastMessage.emit(f"已打开: {os.path.basename(path)}")
                return
            except Exception as e:
                print("media pull error:", e)
                self.toastMessage.emit(f"打开失败: {e}")
                return
        # 编辑器预览上限：文本太大时 QML 的 TextArea 自动换行会算很久，
        # 界面就"点返回没反应"（实测 1.5MB 要等 3.8 秒才响应）。所以大文件只读预览前 400KB。
        try:
            data = self.bridge.read_file(path, max_bytes=EDITOR_MAX_BYTES)
            if isinstance(data, bytes):
                data = data.decode("utf-8", errors="replace")
        except Exception as e:
            data = f"[读取失败] {e}"
        truncated = isinstance(data, str) and len(data) >= EDITOR_MAX_BYTES - 1
        self.fileOpened.emit(path, data, truncated)

    @Slot(str, str)
    def saveFile(self, path: str, content: str):
        try:
            self.bridge.write_file(path, content)
            self.toastMessage.emit(f"已保存: {path}")
        except Exception as e:
            self.toastMessage.emit(f"保存失败: {e}")

    # ---------- 右键菜单 ----------

    def _panel(self, name: str):
        return self._panels.get(name)

    @Slot(str, list)
    def syncSelection(self, panelName: str, names):
        """QML 侧选中表变化时同步到 Panel.selected（供拖拽用）"""
        panel = self._panel(panelName)
        if panel:
            panel.selected = [n for n in names if n != ".."]

    @Slot(str, str, bool)
    def deleteEntry(self, panelName: str, name: str, isDir: bool):
        panel = self._panel(panelName)
        if not panel or not name or name == "..":
            return
        target = panel.fullPath(name)
        try:
            self.bridge.delete(target, recursive=isDir)
            self.toastMessage.emit(f"已删除: {target}")
            panel.refresh()
        except Exception as e:
            self.toastMessage.emit(f"删除失败: {e}")

    @Slot(str, str, bool)
    def runFile(self, panelName: str, name: str, useRoot: bool = True):
        """通过 Qt 子进程显示输出，避免由本机命令解释器解析文件名。"""
        if self._program is not None:
            self.toastMessage.emit("已有程序正在运行")
            return
        panel = self._panel(panelName)
        if not panel or not name or name == "..":
            return
        target = panel.fullPath(name)
        try:
            # 先加执行权限
            self.bridge.exec_shell(f"chmod +x {shlex.quote(target)}", timeout=10)

            import codecs
            cmd = shlex.quote(target)
            if useRoot:
                cmd = "su -c " + shlex.quote(cmd)
            adb, *args = self.bridge._base()
            proc = QProcess(self)
            proc.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
            decoder = codecs.getincrementaldecoder("utf-8")("replace")

            def output():
                self.programOutput.emit(decoder.decode(bytes(proc.readAllStandardOutput())), False)

            def finish(message):
                if self._program is proc:
                    output()
                    self.programOutput.emit(decoder.decode(b"", final=True) + "\n" + message, False)
                    self._program = None
                    proc.deleteLater()

            proc.readyReadStandardOutput.connect(output)
            proc.finished.connect(lambda code, status: finish(f"进程已退出，返回码 {code}"))
            proc.errorOccurred.connect(lambda err: finish(proc.errorString())
                                       if err == QProcess.ProcessError.FailedToStart else None)
            self._program = proc
            self.programOutput.emit(name + "\n", True)
            proc.start(adb, args + ["shell", cmd])
            proc.closeWriteChannel()
        except Exception as e:
            self.toastMessage.emit(f"执行失败: {e}")

    @Slot(str, str, result=dict)
    def getFileInfo(self, panelName: str, name: str) -> dict:
        """获取文件详细属性"""
        panel = self._panel(panelName)
        if not panel or not name or name == "..":
            return {}
        target = panel.fullPath(name)
        try:
            # 用 stat 获取详细信息
            out = self.bridge.exec_shell(
                f"stat -c '%A|%a|%U|%G|%s|%y|%F' {shlex.quote(target)}",
                timeout=10
            ).strip()
            parts = out.split("|")
            if len(parts) >= 7:
                mode_str, mode_num, owner, group, size, mtime, ftype = parts[:7]
                # 解析权限字符串
                perm = {
                    "user_r": mode_str[1] == "r",
                    "user_w": mode_str[2] == "w",
                    "user_x": mode_str[3] in ("x", "s", "S"),
                    "group_r": mode_str[4] == "r",
                    "group_w": mode_str[5] == "w",
                    "group_x": mode_str[6] in ("x", "s", "S"),
                    "other_r": mode_str[7] == "r",
                    "other_w": mode_str[8] == "w",
                    "other_x": mode_str[9] in ("x", "s", "S"),
                }
                return {
                    "name": name,
                    "path": target,
                    "type": ftype,
                    "size": int(size),
                    "size_str": Panel._fmt_size(int(size)),
                    "mtime": mtime[:19],
                    "owner": owner,
                    "group": group,
                    "mode_str": mode_str,
                    "mode_num": mode_num,
                    **perm,
                }
        except Exception as e:
            self.toastMessage.emit(f"获取属性失败: {e}")
        return {}

    @Slot(str, str, dict)
    def chmodFile(self, panelName: str, name: str, perms: dict):
        """修改文件权限"""
        panel = self._panel(panelName)
        if not panel or not name or name == "..":
            return
        target = panel.fullPath(name)
        try:
            # 计算权限数字
            user = (4 if perms.get("user_r") else 0) + (2 if perms.get("user_w") else 0) + (1 if perms.get("user_x") else 0)
            group = (4 if perms.get("group_r") else 0) + (2 if perms.get("group_w") else 0) + (1 if perms.get("group_x") else 0)
            other = (4 if perms.get("other_r") else 0) + (2 if perms.get("other_w") else 0) + (1 if perms.get("other_x") else 0)
            mode = f"{user}{group}{other}"
            self.bridge.exec_shell(f"chmod {mode} {shlex.quote(target)}", timeout=10)
            self.toastMessage.emit(f"权限已修改: {name} -> {mode}")
            panel.refresh()
        except Exception as e:
            self.toastMessage.emit(f"修改权限失败: {e}")

    @Slot(str, str, str)
    def renameEntry(self, panelName: str, oldName: str, newName: str):
        panel = self._panel(panelName)
        if not panel or not oldName or oldName == ".." or not newName:
            return
        if "/" in newName:
            self.toastMessage.emit("名称不能包含 /")
            return
        src = panel.fullPath(oldName)
        dst = panel.fullPath(newName)
        try:
            self.bridge.exec_shell(f"mv {shlex.quote(src)} {shlex.quote(dst)}", timeout=15)
            self.toastMessage.emit(f"已重命名: {oldName} -> {newName}")
            panel.refresh()
        except Exception as e:
            self.toastMessage.emit(f"重命名失败: {e}")

    @Slot(str, str)
    def copyToOther(self, panelName: str, name: str):
        panel = self._panel(panelName)
        if not panel or not name or name == "..":
            return
        other = self.right if panel is self.left else self.left
        src = panel.fullPath(name)
        dst = other.path.rstrip("/") + "/" + name
        self.toastMessage.emit(f"复制中: {name} -> {other.path}")
        try:
            self.bridge.exec_shell(f"cp -r {shlex.quote(src)} {shlex.quote(dst)}", timeout=120)
            self.toastMessage.emit(f"已复制到 {other.path}")
            other.refresh()
        except Exception as e:
            self.toastMessage.emit(f"复制失败: {e}")

    # ---------- 拖拽上传 ----------

    @Slot(str, list, str)
    def uploadDrop(self, panelName: str, urls, subdir: str = ""):
        """把从电脑拖进来的文件上传到手机上。

        subdir 为空 → 传进该面板当前目录；否则传进 `当前目录/子目录`
        （QML 那边：拖到文件夹那一行就把该文件夹名传进来）。
        """
        panel = self._panel(panelName)
        if not panel:
            return
        paths = []
        for u in urls:
            if isinstance(u, QUrl):
                lp = u.toLocalFile()
            else:
                lp = str(u)
                if lp.startswith("file:"):
                    lp = QUrl(lp).toLocalFile()
                elif not os.path.isabs(lp):
                    continue
            if lp:
                # 忽略"本程序自己拖出去"的暂存载荷（那是 app→PC 方向的东西，
                # 万一松手又落回自己窗口，不该再往手机传一份）
                stage_root = os.path.join(os.path.dirname(CACHE_DIR), "drag_stage")
                if lp.startswith(stage_root):
                    continue
                paths.append(lp)
        if not paths:
            return
        threading.Thread(target=self._upload_worker, args=(panelName, paths, subdir or ""),
                         daemon=True).start()

    def _upload_worker(self, panel_name: str, paths: list, subdir: str = ""):
        err = None
        try:
            for lp in paths:
                self._upload_any(panel_name, lp, subdir)
        except Exception as e:
            err = str(e)
        # 由 QML 的 onUploadFinished 在主线程刷新面板。
        if err:
            self._notify("uploadFinished", panel_name, False, f"上传失败: {err}")
        else:
            self._notify("uploadFinished", panel_name, True, f"上传完成（{len(paths)} 项）")

    def _upload_any(self, panel_name: str, local_path: str, subdir: str = ""):
        panel = self._panel(panel_name)
        # 目标目录：本栏当前目录，或它在拖放时高亮的那一行（子目录名；".." 也能被 normpath 处理）
        base = panel.path.rstrip("/")
        if subdir:
            base = os.path.normpath(base + "/" + subdir)
        if os.path.isdir(local_path):
            base_name = os.path.basename(local_path.rstrip("\\/")) or local_path
            for dirpath, _dirnames, filenames in os.walk(local_path):
                rel = os.path.relpath(dirpath, local_path)
                if rel == ".":
                    remote_dir = base
                else:
                    remote_dir = base + "/" + base_name + "/" + rel.replace("\\", "/")
                self.bridge.mkdir(remote_dir)
                for fn in filenames:
                    self._upload_file(panel, os.path.join(dirpath, fn), remote_dir)
        else:
            self._upload_file(panel, local_path, base)

    def _upload_file(self, panel, local_path: str, remote_dir: str):
        name = os.path.basename(local_path)
        remote = remote_dir.rstrip("/") + "/" + name
        size = os.path.getsize(local_path)
        # 提示里带上真实落点，方便确认"到底传哪去了"
        self._notify("toastMessage", f"上传中: {name} → {remote_dir} ({Panel._fmt_size(size)})")
        if size <= 512 * 1024:
            with open(local_path, "rb") as f:
                self.bridge.write_file(remote, f.read())
        else:
            self.bridge.push_file(local_path, remote)

    # ---------- 拖拽到电脑（手机文件 -> 本地） ----------

    @Slot(str, str)
    def startDrag(self, panel_name: str, name: str):
        """Ctrl 拖拽入口：立刻返回，载荷在后台线程准备，准备好了再回 GUI 线程开原生拖放。

        为什么必须后台准备：准备载荷要 `su cp -r` + `adb pull`，大文件要好几秒；同步做会把
        GUI 线程卡住（而且会弄丢被拖那一行的渲染节点，见 Panel.forceRebuild）。
        为什么不能"准备好再开始拖"：Windows 上原生拖放必须在鼠标左键按住时启动，所以这里是
        「按住并拖动 → 后台准备 → 准备好时你还按着就开拖」，准备期间松手则提示取消。
        """
        from PySide6.QtCore import Qt
        from PySide6.QtGui import QGuiApplication

        panel = self._panel(panel_name)
        handed_off = False
        try:
            if not (QGuiApplication.queryKeyboardModifiers() & Qt.KeyboardModifier.ControlModifier):
                return  # 必须按住 Ctrl 才能拖拽
            if self._drag_prep_running:
                return  # 已经有一次在准备了
            if panel is None:
                return

            # 要拖哪些：当前行在选中集合里且选中了多个 → 整组拖
            if name in panel.selected and len(panel.selected) > 1:
                targets = list(panel.selected)
            else:
                targets = [name]

            self._drag_panel = panel
            self._drag_prep_running = True
            self._drag_cancel = False
            self._drag_watchdog.start()
            # 立刻显示跟手浮标（"正在准备…"），让用户知道拖拽已经开始了
            if len(targets) > 1:
                self._drag_label = f"正在准备 {targets[0]} 等 {len(targets)} 个文件…"
            else:
                self._drag_label = f"正在准备 {targets[0]}…"
            self.dragInfoChanged.emit()
            self._drag_active = True
            self.dragActiveChanged.emit(True)

            handed_off = True
            threading.Thread(target=self._prepareDragPayloads, args=(panel, targets),
                             daemon=True).start()
        finally:
            # 这条路径没交给后台/拖放流程（比如提前 return 或这里抛异常），自己把 delegate
            # 修回来：见 Panel.forceRebuild —— 拖拽手势本身就可能弄丢被拖那一行的渲染节点
            if not handed_off and panel is not None:
                panel.clearSelection()
                panel.forceRebuild()

    # ---- 载荷准备（后台线程，不碰任何 Qt 界面对象）----

    @Property(bool, notify=dragAbortChanged)
    def dragAborting(self):
        """取消拖拽期间为 true：QML 用它把 DragHandler 临时禁用，逼 Qt 释放指针 grab"""
        return self._drag_aborting

    @staticmethod
    def _leftButtonDown() -> bool:
        if sys.platform == "win32":
            # Qt 在指针离开窗口后可能保留上次的按键状态。
            import ctypes
            return bool(ctypes.windll.user32.GetAsyncKeyState(0x01) & 0x8000)
        return bool(QGuiApplication.mouseButtons() & Qt.MouseButton.LeftButton)

    @staticmethod
    def _cursorPos():
        point = QCursor.pos()
        return point.x(), point.y()

    # ---- dock 工具条上滑手势：Py 侧检测 ----
    #
    # 为什么不放在 QML：原来在 ToolBar 上用 DragHandler，实测一旦真的拖动过一次，Qt Quick 就把
    # 这个指针点的事件一直投递给 ToolBar item 自己（Qt 事件日志 who=ToolBar，不再是 who=Button），
    # 工具条上的按钮从此收不到按下事件，且不会自恢复 —— 就是"点了没反应、得重启 App"。
    # 改成 Python 轮询物理鼠标状态后，QML 里一个指针处理器都不放，按钮永远走正常命中测试。

    @Slot(float, float, float, float)
    def setDockRect(self, x, y, w, h):
        """QML 用 mapToGlobal 把 dock 工具条的屏幕矩形报过来"""
        self._dock_rect = (float(x), float(y), float(w), float(h))

    @Slot()
    def _checkDockSwipe(self):
        r = self._dock_rect
        if not r:
            return
        x, y, w, h = r
        if not self._leftButtonDown():
            self._dock_swipe_armed = False
            self._dock_swipe_fired = False
            return
        if self._dock_swipe_fired:
            return
        cx, cy = self._cursorPos()
        if not self._dock_swipe_armed:
            # 只在按下的那一刻判定落点是不是在 dock 上
            if x <= cx <= x + w and y <= cy <= y + h:
                self._dock_swipe_armed = True
                self._dock_swipe_y0 = cy
            return
        if self._dock_swipe_y0 - cy >= 55:      # 向上滑够 55px 才算手势
            self._dock_swipe_fired = True
            self.dockSwipeUp.emit()

    def _checkDragButton(self):
        """GUI 线程定时器：准备载荷期间用户松手 → 立刻取消，并马上把那一行修回来"""
        if not self._drag_prep_running:
            self._drag_watchdog.stop()
            return
        if not self._leftButtonDown():
            self._abortDragPrep("已松开鼠标，拖拽取消")

    def _abortDragPrep(self, msg: str):
        """看门狗发现用户松手了"""
        print("[drag] 看门狗取消（用户提前松手）")
        self._abortDrag(msg, self._drag_panel)

    def _abortDrag(self, msg: str, panel):
        """取消拖拽：掐掉 pull → 先让 QML 放掉手势 → 再重建 delegate 把那一行修回来。

        为什么不能立刻重建：松手常常发生在别的窗口上，本窗口的 DragHandler 收不到松手事件、
        指针 grab 还握着；带着 grab 重建反而会把那一行弄丢（实测：立刻重建 → 那一行空白；
        先禁用 handler 放掉 grab、隔一拍再重建 → 正常）。所以统一走这里。
        """
        self._drag_cancel = True
        self._drag_watchdog.stop()
        proc = self._pull_proc
        if proc is not None and proc.poll() is None:
            try:
                proc.terminate()        # 不再白拉已经不要的文件
            except Exception:
                pass
        self._drag_active = False
        self.dragActiveChanged.emit(False)
        if msg:
            self.toastMessage.emit(msg)
        self._drag_panel = None
        if panel:
            panel.clearSelection()
        from PySide6.QtCore import QTimer
        self._drag_aborting = True
        self.dragAbortChanged.emit()        # QML: DragHandler enabled=false → Qt 释放 grab
        QTimer.singleShot(250, lambda p=panel: self._finishDragAbort(p))

    def _finishDragAbort(self, panel):
        """顺序很关键：先重建 delegate，再让 QML 滚 1px 重排，最后才恢复 handler。

        - 重建要在 handler 还禁用着（grab 已释放）的时候做；
        - 滚动要在重建之后（实测：顺序反了、或只做其中一件，那一行都还是空白）；
        - 恢复 handler 放最后，免得它又把 grab 抢回去。
        """
        print("[drag] 取消收尾：重建 delegate + 让列表滚一下")
        if panel:
            panel.clearSelection()
            panel.forceRebuild()
        self.dragNudge.emit()
        from PySide6.QtCore import QTimer
        QTimer.singleShot(300, self._endDragAbort)

    def _endDragAbort(self):
        self._drag_aborting = False
        self.dragAbortChanged.emit()

    def _prepareDragPayloads(self, panel, targets):
        drag_dir = self._newDragDir()
        files = []
        error = None
        total = len(targets)
        for i, nm in enumerate(targets, 1):
            if self._drag_cancel:
                # 用户已经松手了：别再继续 pull 后面那些（当前这个 pull 会被 terminate 掐掉）
                print(f"drag prep cancelled before {nm}")
                break
            try:
                self._drag_label = (f"正在准备 {nm}（{i}/{total}）…" if total > 1
                                    else f"正在准备 {nm}…")
                self._notify("dragInfoChanged")
                rp = panel.fullPath(nm)
                local = os.path.join(CACHE_DIR, rp.replace("/", "_").replace(":", "_"))
                if not os.path.exists(local):
                    self._notify("toastMessage", f"正在从手机取 {nm} …")
                    self._pullToCache(rp, local)
                dest = os.path.join(drag_dir, nm)
                self._copy_payload(local, dest)
                files.append((nm, dest))
            except Exception as e:
                print(f"drag prep error [{nm}]: {e}")
                error = f"{nm}: {e}"
                if total == 1:
                    break
        self._drag_prep_running = False
        if self._drag_cancel:
            print("drag prep cancelled")
            return
        if files:
            label = files[0][0] if len(files) == 1 else f"{files[0][0]} 等 {len(files)} 个文件"
            self._notify("dragPrepDone", files, label)
        else:
            self._notify("dragPrepFailed", error or "没有可拖拽的文件")

    def _pullToCache(self, remote: str, local: str):
        """把手机上的东西拉到本地缓存。

        先拉到 `<local>.part`，成功了再原子改名：中途失败或被取消不会留下半个文件，
        否则下次会把它当成"已缓存"直接拖出去（老代码直接 pull 到 local 就有这个隐患）。

        用户可见存储（/storage、/sdcard）直接 adb pull，**不再往手机 /sdcard 拷副本**：
        以前是 `su cp -r <源> /sdcard/.tmp_drag_xxx.tmp` 再 pull，一旦 App 被强杀，
        finally 里的 rm -rf 就不会执行 —— 实测这样在手机上留下过几十 GB 的 DCIM 副本、
        把手机存储撑满。只有 adb 读不到的系统路径（需要 root）才退回 su 拷贝，且用完必删。
        """
        direct = remote.startswith("/storage/") or remote.startswith("/sdcard/")
        tmp = "" if direct else f"/sdcard/.tmp_drag_{abs(hash(remote))}.tmp"
        src = remote if direct else tmp
        part = local + ".part"
        ok = False
        try:
            if not direct:
                self.bridge.exec_shell(
                    f"su -c {shlex.quote(f'cp -r {shlex.quote(remote)} {tmp} && chmod 644 {tmp}')}",
                    timeout=60)
            if os.path.isdir(part):
                shutil.rmtree(part, ignore_errors=True)
            elif os.path.exists(part):
                os.remove(part)
            cmd = self.bridge._base() + ["pull", src, part]
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self._pull_proc = proc      # 用户松手取消时把它掐掉，不白拉
            try:
                _, err = proc.communicate(timeout=300)
            except subprocess.TimeoutExpired:
                proc.kill()
                raise RuntimeError("adb pull 超时")
            finally:
                self._pull_proc = None
            if proc.returncode != 0:
                raise RuntimeError(err.decode("utf-8", "replace").strip()
                                   or f"adb pull 退出码 {proc.returncode}")
            if os.path.isdir(local):
                shutil.rmtree(local, ignore_errors=True)
            elif os.path.exists(local):
                os.remove(local)
            os.replace(part, local)
            ok = True
        finally:
            if not ok:                  # 失败/取消：清理半成品
                if os.path.isdir(part):
                    shutil.rmtree(part, ignore_errors=True)
                elif os.path.exists(part):
                    try:
                        os.remove(part)
                    except OSError:
                        pass
            if tmp:                     # 只有走了 su 拷贝才需要删手机上的临时副本
                self.bridge.exec_shell(f"rm -rf {tmp}", timeout=10)

    def sweepStalePhoneTemps(self):
        """启动时清掉手机上遗留的 /sdcard/.tmp_drag_*.tmp（App 被强杀时会留下）。

        只删这个前缀的目录；失败就算了，绝不打断启动。
        """
        try:
            out = self.bridge.exec_shell(
                "ls -d /sdcard/.tmp_drag_*.tmp 2>/dev/null", timeout=15)
            for line in (out or "").splitlines():
                p = line.strip()
                if p.startswith("/sdcard/.tmp_drag_") and p.endswith(".tmp"):
                    self.bridge.exec_shell(f"rm -rf {shlex.quote(p)}", timeout=30)
        except Exception:               # noqa: BLE001
            pass



    @staticmethod
    def _newDragDir() -> str:
        """每次拖拽一个独立的临时目录（避免同名覆盖），顺手清掉一小时前的旧目录。

        放在缓存目录旁边（同一个盘），这样文件载荷可以直接硬链接过去、零拷贝；
        放 %TEMP% 时常常跨盘，就只能整份复制了。
        """
        root = os.path.join(os.path.dirname(CACHE_DIR), "drag_stage")
        os.makedirs(root, exist_ok=True)
        now = time.time()
        for d in os.listdir(root):
            p = os.path.join(root, d)
            try:
                if os.path.isdir(p) and now - os.path.getmtime(p) > 3600:
                    shutil.rmtree(p, ignore_errors=True)
            except OSError:
                pass
        return tempfile.mkdtemp(prefix="drag_", dir=root)

    @Slot(list, str)
    def _launchDrag(self, files, label):
        """GUI 线程：载荷已就绪，开原生拖放"""
        from PySide6.QtCore import Qt, QUrl, QMimeData, QRectF
        from PySide6.QtGui import QGuiApplication, QDrag, QPixmap, QPainter, QColor, QFont

        panel = self._drag_panel
        aborted = False
        try:
            if self._drag_cancel:
                return  # 已经被看门狗取消（那条路已经安排了修复）
            if not files or not self._leftButtonDown():
                aborted = True
                print(f"[drag] 载荷就绪但鼠标已松开，取消（files={len(files)}）")
                self._abortDrag("没有可拖拽的文件" if not files else "已松开鼠标，拖拽取消", panel)
                return
            urls = [QUrl.fromLocalFile(p) for _, p in files]

            windows = QGuiApplication.topLevelWindows()
            parent = windows[0] if windows else None

            colors = self._schemes[self._theme]
            pm = QPixmap(300, 56)
            pm.fill(Qt.transparent)
            pt = QPainter(pm)
            pt.setRenderHint(QPainter.RenderHint.Antialiasing)
            pt.setPen(QColor(colors["outline_variant"]))
            pt.setBrush(QColor(colors["surface_container_high"]))
            pt.drawRoundedRect(QRectF(1, 1, 298, 54), 10, 10)
            pt.setPen(QColor(colors["on_surface"]))
            pt.setFont(QFont("Microsoft YaHei", 10))
            pt.drawText(QRectF(14, 0, 272, 56), Qt.AlignmentFlag.AlignVCenter, label)
            pt.end()

            self._drag_label = label
            self.dragInfoChanged.emit()

            drag = QDrag(parent)
            mime_data = QMimeData()
            mime_data.setUrls(urls)
            drag.setMimeData(mime_data)
            drag.setPixmap(pm)
            drag.exec(Qt.CopyAction)
        finally:
            # 见 Panel.forceRebuild：原生拖放循环（QDrag.exec 的 OLE 嵌套消息循环）会弄丢
            # 被拖那一行的渲染节点，不重建 delegate 的话那一行会一直空白
            self._drag_watchdog.stop()
            if not aborted:                 # 取消的情况由 _abortDrag/_finishDragAbort 负责
                self._drag_panel = None
                if self._drag_active:
                    self._drag_active = False
                    self.dragActiveChanged.emit(False)
                if panel:
                    panel.clearSelection()
                    panel.forceRebuild()

    @Slot(str)
    def _onDragPrepFailed(self, msg):
        self._drag_active = False
        self.dragActiveChanged.emit(False)
        self._drag_watchdog.stop()
        self.toastMessage.emit(f"拖拽准备失败: {msg}")
        panel = self._drag_panel
        self._drag_panel = None
        if panel:
            panel.clearSelection()
            panel.forceRebuild()

    @staticmethod
    def _copy_payload(local: str, dest: str):
        """把拖拽载荷放到临时目录、用原始文件名。

        文件：同盘优先硬链接（零拷贝，秒开），跨盘/不支持时退回复制
        目录：pull 下来本身就是目录，只能 copytree（copy2 拷目录会抛 PermissionError）
        """
        if os.path.isdir(local):
            shutil.copytree(local, dest, dirs_exist_ok=True)
            return
        try:
            if os.path.exists(dest):
                os.remove(dest)
            os.link(local, dest)
        except OSError:
            shutil.copy2(local, dest)

    @Slot(str, bool)
    def createEntry(self, name: str, isDir: bool):
        if not name:
            return
        target = self.activePanel.path.rstrip("/") + "/" + name
        try:
            if isDir:
                self.bridge.mkdir(target)
            else:
                self.bridge.write_file(target, "")
            self.activePanel.refresh()
        except Exception as e:
            print("create error:", e)

    @Slot(str)
    def setTheme(self, t: str):
        self._theme = t
        self.themeChanged.emit(t)

    @Property(str, notify=themeChanged)
    def theme(self):
        return self._theme

    @Slot(result=str)
    def deviceInfo(self):
        try:
            serial = self.bridge.check_device()
            root = self.bridge.check_su()
            return f"{serial}  root:{'yes' if root else 'NO'}"
        except Exception as e:
            return f"未连接: {e}"

    # ---------- MCP Server 控制 ----------

    @Property(bool, notify=mcpStatusChanged)
    def mcpRunning(self):
        return self._mcp_running

    @Property(str, constant=True)
    def mcpUrl(self):
        return f"http://127.0.0.1:{self.MCP_PORT}/mcp"

    @Property(int, constant=True)
    def mcpPort(self):
        return self.MCP_PORT

    @Property("QVariantMap", notify=schemesChanged)
    def schemes(self):
        return self._schemes

    @Property(bool, notify=syncingChanged)
    def syncing(self):
        return self._syncing

    @Slot()
    def _sync_device_colors(self):
        if self._device_connected:
            self._start_sync(False)

    @Slot()
    def refreshColors(self):
        self._start_sync(True)

    def _start_sync(self, manual):
        serial = self.bridge.serial
        if self._closing or self._syncing or not serial:
            return
        self._syncing = True
        self.syncingChanged.emit()

        def fetch():
            try:
                data = monet.read_scheme(self.bridge.adb_path, serial)
            except (ValueError, OSError, subprocess.SubprocessError) as exc:
                print("读取动态配色失败:", exc)
                data = None
            self._notify("_schemeReady", serial, data, manual)

        threading.Thread(target=fetch, daemon=True).start()

    @Slot(str, object, bool)
    def _apply_scheme(self, serial, data, manual):
        self._syncing = False
        self.syncingChanged.emit()
        if serial != self.bridge.serial:
            self._sync_device_colors()
            return
        if data:
            self._schemes = data
            self.schemesChanged.emit()
            try:
                tmp = self._cache_path.with_suffix(".tmp")
                tmp.write_text(json.dumps(data), encoding="utf-8")
                tmp.replace(self._cache_path)
            except OSError as exc:
                print("缓存动态配色失败:", exc)
        if manual:
            self.toastMessage.emit("已同步手机配色" if data else "无法获取系统配色，已保留当前颜色")

    @Slot()
    def toggleMcp(self):
        if self.mcpRunning:
            self._stop_mcp()
        else:
            self._start_mcp()

    def _start_mcp(self):
        if self._mcp_server:
            return
        try:
            import mcp_server
            # 把 mcp_server 里的 bridge 换成主程序的 bridge，直接用同一个
            mcp_server.bridge = self.bridge
            # 界面桥：让 MCP 的 ui_* 工具能操作这个窗口（单独跑 server 时它是 None）
            mcp_server.ui = self
            mcp_server.UNSAFE_ENABLED = True
            # app 里的 MCP 也把危险工具组全开（reboot/卸载/模拟操作…）。
            # 只绑 127.0.0.1，外部连不进来；_register_unsafe 是幂等的，反复启停没关系。
            mcp_server._register_unsafe(set(mcp_server.UNSAFE_GROUPS))

            from PySide6.QtCore import QTimer
            server = mcp_server.local_http_server(self.MCP_PORT)
            self._mcp_server = server

            def run_mcp():
                error = ""
                try:
                    server.run()
                except (Exception, SystemExit) as exc:
                    error = f"MCP 服务启动失败，请检查端口 {self.MCP_PORT} 是否被占用 ({exc})"
                self._notify("_mcpEnded", error)

            def wait_ready():
                if self._closing or self._mcp_server is not server:
                    return
                if not server.started:
                    QTimer.singleShot(100, wait_ready)
                    return
                self._mcp_running = True
                self.mcpStatusChanged.emit(True)
                self.toastMessage.emit(f"MCP Server 已启动 (端口 {self.MCP_PORT})")

            self._mcp_thread = threading.Thread(target=run_mcp, daemon=True)
            self._mcp_thread.start()
            wait_ready()
        except Exception as exc:
            self._on_mcp_end(f"MCP 启动失败: {exc}")

    @Slot(str)
    def _on_mcp_end(self, error):
        self._mcp_server = None
        self._mcp_running = False
        self.mcpStatusChanged.emit(False)
        self.toastMessage.emit(error or "MCP Server 已停止")

    def _stop_mcp(self):
        if self._mcp_server:
            self._mcp_server.should_exit = True

    # ---------- 手机存储信息 ----------

    def _refresh_mem(self):
        try:
            out = self.bridge.exec_shell("df /data 2>/dev/null | tail -1", timeout=5)
            parts = out.strip().split()
            if len(parts) >= 4:
                self._mem_total = int(parts[1]) * 1024  # 1K blocks -> bytes
                self._mem_available = int(parts[3]) * 1024
                self._notify("memInfoChanged")
        except Exception:
            pass
        with self._shutdown_lock:
            if not self._closing:
                self._mem_timer = threading.Timer(10.0, self._refresh_mem)
                self._mem_timer.daemon = True
                self._mem_timer.start()

    @Property(float, notify=memInfoChanged)
    def memTotal(self):
        return self._mem_total

    @Property(float, notify=memInfoChanged)
    def memUsed(self):
        return self._mem_total - self._mem_available

    @Property(float, notify=memInfoChanged)
    def memAvailable(self):
        return self._mem_available

    @Property(float, notify=memInfoChanged)
    def memPercent(self):
        if self._mem_total == 0:
            return 0.0
        return (self._mem_total - self._mem_available) / self._mem_total * 100

    @Slot(str)
    def copyToClipboard(self, text: str):
        from PySide6.QtGui import QGuiApplication
        QGuiApplication.clipboard().setText(text)

    @Property(bool, notify=deviceChanged)
    def deviceConnected(self):
        return self._device_connected

    linkChanged = Signal()
    addressFound = Signal(str)
    _linkDone = Signal(str, object, str, list, str)

    @Property("QVariantMap", notify=linkChanged)
    def connection(self):
        return dict(serial=self.bridge.serial or "", devices=self._device_list,
                    message=self.link.warning or self._link_message, busy=self._link_busy,
                    automatic=bool(self.link.profile), dual=self.link.dual,
                    address=self.link.target or "")

    @Slot(str, str, int)
    def linkAction(self, action, value, port):
        if self._closing:
            return
        if self._link_busy:
            if action != "poll":
                if self._polling and self._pending_link is None:
                    self._pending_link = (action, value, port, self.bridge.serial)
                else:
                    self.toastMessage.emit("连接检查中，请稍后重试")
            return
        self._link_busy = True
        self._polling = action == "poll"
        current = self.bridge.serial
        if action != "poll":
            self._device_timer.stop()
            self._link_message = "处理中…"
            self.linkChanged.emit()

        def task():
            serial, message, ip, online = current, "", "", self._device_list
            try:
                if action == "poll":
                    serial = self.link.poll(current)
                else:
                    if action == "select":
                        online = [k for k, v in self.link.devices().items() if v == "device"]
                        if value not in online:
                            raise ValueError("所选设备不在线")
                        if value != current:
                            self.link.forget()
                        serial = self.link.select(value)
                        message = "已选择 " + value
                    elif action == "address":
                        if not current:
                            raise ValueError("请先连接 USB")
                        ip = self.link.wifi_ip(current)
                    elif action == "auto":
                        serial = self.link.remember(current, port)
                        ip = self.link.target.split(":")[0]
                        message = "已记住此手机和 Wi-Fi，局域网已验证"
                    elif action in ("enable", "connect"):
                        self.link.forget()
                        if action == "enable":
                            serial = self.link.enable(current, value, port)
                        else:
                            serial = self.link.connect(endpoint(value, port))
                            self.link.selected_usb = None
                        ip = serial.split(":")[0]
                        message = "已连接 " + serial + "，可以拔下 USB"
                    elif action == "restore":
                        self.link.forget()
                        self.link.restore(current)
                        serial = None
                        message = "已请求关闭手机 TCP 监听，请接回 USB"
                    elif action == "cancel":
                        self.link.forget()
                        self.link.target = self.link.identity = None
                        message = "已取消自动重连，手机监听状态不变"
                    online = [k for k, v in self.link.devices().items() if v == "device"]
            except Exception as exc:
                message = str(exc)
                if action == "poll":
                    serial = None
            self._notify("_linkDone", action, serial, message, online, ip)

        threading.Thread(target=task, daemon=True).start()

    @Slot(str, object, str, list, str)
    def _apply_link(self, action, serial, message, online, ip):
        if self._closing:
            return
        self._link_busy = False
        if action != "poll":
            self._device_timer.start()
        self._device_list = online
        if action == "poll" and self.link.profile:
            message = self.link.warning
        if action != "poll" or message or serial != self.bridge.serial or self.link.dual:
            self._link_message = message
        if serial != self.bridge.serial:
            self.bridge.serial = serial
            self._device_connected = bool(serial)
            self.deviceChanged.emit()
            if serial:
                self.left.refresh()
                self.right.refresh()
                self.toastMessage.emit("已连接 " + serial)
            else:
                self.toastMessage.emit("设备已断开")
        self.linkChanged.emit()
        if ip:
            self.addressFound.emit(ip)
        if self._pending_link:
            args, self._pending_link = self._pending_link, None
            if args[-1] == serial or args[0] == "list":
                self.linkAction(*args[:3])
            else:
                self.toastMessage.emit("设备已变化，请重新确认")

    # ---------- 书签管理 ----------

    bookmarksChanged = Signal()
    historyChanged = Signal()
    closeBookmarksRequested = Signal()  # 关闭书签面板

    def loadBookmarks(self):
        """从 json 文件加载书签和历史，兼容老格式（纯数组）"""
        try:
            if os.path.exists(self.BOOKMARKS_FILE):
                with open(self.BOOKMARKS_FILE, "r", encoding="utf-8") as f:
                    data = json.load(f)
                    # 兼容老格式：直接是书签数组
                    if isinstance(data, list):
                        self._bookmarks = data
                        self._history = []
                    else:
                        self._bookmarks = data.get("bookmarks", [])
                        self._history = data.get("history", [])
            else:
                self._bookmarks = []
                self._history = []
        except Exception as e:
            print("加载书签失败:", e)
            self._bookmarks = []
            self._history = []
        self.bookmarksChanged.emit()
        self.historyChanged.emit()

    def saveBookmarks(self):
        """保存书签到 json 文件"""
        try:
            with open(self.BOOKMARKS_FILE, "w", encoding="utf-8") as f:
                json.dump({
                    "bookmarks": self._bookmarks,
                    "history": self._history
                }, f, ensure_ascii=False, indent=2)
        except Exception as e:
            print("保存书签失败:", e)

    @Property(list, notify=bookmarksChanged)
    def bookmarks(self):
        return self._bookmarks

    @Property(list, notify=historyChanged)
    def history(self):
        return self._history

    @Slot(str)
    def addHistory(self, path: str):
        """添加历史记录，最新的在最前面，去重，最多50条"""
        if not path or path == "/" or path == "..":
            return
        # 去掉已存在的同路径
        self._history = [h for h in self._history if h["path"] != path]
        name = path.split("/")[-1] or "/"
        # 加到最前面
        self._history.insert(0, {
            "name": name,
            "path": path,
            "group": "历史"
        })
        # 最多保留50条
        if len(self._history) > 50:
            self._history = self._history[:50]
        self.saveBookmarks()
        self.historyChanged.emit()

    @Slot(str, str, str, str)
    def addBookmark(self, path: str, name: str, note: str = "", group: str = "默认"):
        """添加书签"""
        self._bookmarks.append({
            "name": name,
            "path": path,
            "note": note,
            "group": group
        })
        self.saveBookmarks()
        self.bookmarksChanged.emit()
        self.toastMessage.emit(f"已添加书签: {name}")

    @Slot(int)
    def removeBookmark(self, index: int):
        """删除书签"""
        if 0 <= index < len(self._bookmarks):
            name = self._bookmarks[index]["name"]
            del self._bookmarks[index]
            self.saveBookmarks()
            self.bookmarksChanged.emit()
            self.toastMessage.emit(f"已删除书签: {name}")

    @Slot(int, str)
    def updateBookmarkNote(self, index: int, note: str):
        """更新书签备注"""
        if 0 <= index < len(self._bookmarks):
            self._bookmarks[index]["note"] = note
            self.saveBookmarks()
            self.bookmarksChanged.emit()

    @Slot(int, str)
    def moveBookmarkToGroup(self, index: int, group: str):
        """移动书签到指定分组"""
        if 0 <= index < len(self._bookmarks):
            self._bookmarks[index]["group"] = group
            self.saveBookmarks()
            self.bookmarksChanged.emit()
            self.toastMessage.emit(f"已移动到分组: {group}")

    @Slot(str)
    def removeBookmarkByPath(self, path: str):
        """根据路径删除书签"""
        for i, bm in enumerate(self._bookmarks):
            if bm["path"] == path:
                del self._bookmarks[i]
                self.saveBookmarks()
                self.bookmarksChanged.emit()
                self.toastMessage.emit(f"已删除书签: {bm['name']}")
                return

    @Slot(str, str)
    def updateBookmarkNoteByPath(self, path: str, note: str):
        """根据路径更新书签备注"""
        for bm in self._bookmarks:
            if bm["path"] == path:
                bm["note"] = note
                self.saveBookmarks()
                self.bookmarksChanged.emit()
                return

    @Slot(str, str)
    def moveBookmarkToGroupByPath(self, path: str, group: str):
        """根据路径移动书签到指定分组"""
        for bm in self._bookmarks:
            if bm["path"] == path:
                bm["group"] = group
                self.saveBookmarks()
                self.bookmarksChanged.emit()
                self.toastMessage.emit(f"已移动到分组: {group}")
                return

    @Slot(str)
    def gotoBookmarkByPath(self, path: str):
        """根据路径跳转到书签"""
        if path:
            self.activePanel.navigate(path)
            self.toastMessage.emit(f"跳转到: {path}")
            self.closeBookmarksRequested.emit()  # 跳转后关闭书签面板

    @Property(list, notify=bookmarksChanged)
    def bookmarkGroups(self):
        """获取所有分组名列表"""
        groups = set()
        for bm in self._bookmarks:
            groups.add(bm.get("group", "默认"))
        return sorted(list(groups))

    @Slot(int)
    def gotoBookmark(self, index: int):
        """跳转到书签路径"""
        if 0 <= index < len(self._bookmarks):
            path = self._bookmarks[index]["path"]
            self.activePanel.navigate(path)
            self.toastMessage.emit(f"跳转到: {path}")
