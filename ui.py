"""
ui.py — 双栏 root 文件浏览器主窗口。

布局：
    顶栏: [≡] [路径栏]            [搜索] [刷新] [排序▼]
    中间: QSplitter 左右两栏
    下面: 编辑器 QTabWidget
    底栏: [后退][前进][+][同级][..]

所有 adb 调用走 adb_bridge.AdbBridge。
"""

from __future__ import annotations

import os
import sys
from collections import deque
from pathlib import PurePosixPath

from PySide6 import QtCore, QtGui, QtWidgets
from qfluentwidgets import PushButton as FluentButton, ToolButton as FluentToolButton

from adb_bridge import AdbBridge, Entry


# ---------- 单栏 ----------

class FilePanel(QtWidgets.QTableWidget):
    """一个文件面板：自己维护 current_path 和前进/后退历史。"""

    path_changed = QtCore.Signal(str)
    activated = QtCore.Signal(object)  # self，当本栏获得焦点/被点击时

    def __init__(self, bridge: AdbBridge, parent=None):
        super().__init__(parent)
        self.bridge = bridge
        self.current_path = "/"
        self._back: deque[str] = deque(maxlen=100)
        self._forward: deque[str] = deque(maxlen=100)
        self._scroll_pos: dict[str, int] = {}  # path -> scroll value
        self._scroll_pos: dict[str, int] = {}

        self.setColumnCount(4)
        self.setHorizontalHeaderLabels(["名称", "大小", "权限", "修改时间"])
        self.setSelectionBehavior(self.SelectionBehavior.SelectRows)
        # 单选，禁止长按拖出蓝框多选
        self.setSelectionMode(self.SelectionMode.SingleSelection)
        self.setEditTriggers(self.EditTrigger.NoEditTriggers)
        self.setShowGrid(False)
        self.verticalHeader().setVisible(False)
        header = self.horizontalHeader()
        header.setSectionResizeMode(0, header.ResizeMode.Stretch)
        header.setSectionResizeMode(1, header.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(2, header.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(3, header.ResizeMode.ResizeToContents)

        self.itemDoubleClicked.connect(self._on_double_click)
        self.setContextMenuPolicy(QtCore.Qt.CustomContextMenu)
        self.customContextMenuRequested.connect(self._on_context_menu)

        # 只接受从 Windows 资源管理器拖进来，禁止从本栏内部拖出（防误触）
        self.setAcceptDrops(True)
        self.setDragEnabled(False)
        self.setDragDropMode(self.DragDropMode.DropOnly)
        # 隐藏滚动条，靠鼠标滚轮滚动
        self.setVerticalScrollBarPolicy(QtCore.Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        self.setHorizontalScrollBarPolicy(QtCore.Qt.ScrollBarPolicy.ScrollBarAlwaysOff)

    # --- 导航 ---

    def navigate(self, path: str, push_history: bool = True):
        path = path or "/"
        path = os.path.normpath(path).replace("\\", "/")
        if not path.startswith("/"):
            path = "/" + path
        if path == self.current_path:
            return
        # 保存当前路径的滚动位置
        self._scroll_pos[self.current_path] = self.verticalScrollBar().value()
        if push_history and self.current_path != path:
            self._back.append(self.current_path)
            self._forward.clear()
        self.current_path = path
        self.reload()
        if path in self._scroll_pos:
            self.verticalScrollBar().setValue(self._scroll_pos[path])
        self.path_changed.emit(path)

    def reload(self):
        path = self.current_path
        self.setRowCount(0)
        try:
            entries = self.bridge.list_dir(path)
        except Exception as e:
            self.setRowCount(1)
            item = QtWidgets.QTableWidgetItem(f"[读取失败] {e}")
            item.setForeground(QtGui.QBrush(QtGui.QColor("#c0392b")))
            self.setItem(0, 0, item)
            return

        # .. 在最前
        rows = [Entry(name="..", mode="d", is_dir=True, is_symlink=False,
                      size=0, owner="", group="", mtime="")]
        rows += sorted(entries, key=lambda e: (not e.is_dir, e.name.lower()))

        self.setRowCount(len(rows))
        icon_dir = self.style().standardIcon(QtWidgets.QStyle.SP_DirIcon)
        icon_file = self.style().standardIcon(QtWidgets.QStyle.SP_FileIcon)
        for row, e in enumerate(rows):
            name_item = QtWidgets.QTableWidgetItem(e.name)
            name_item.setIcon(icon_dir if e.is_dir else icon_file)
            if e.is_symlink and e.target:
                name_item.setText(f"{e.name} -> {e.target}")
            size_text = "-" if e.is_dir else self._human_size(e.size)
            self.setItem(row, 0, name_item)
            self.setItem(row, 1, QtWidgets.QTableWidgetItem(size_text))
            self.setItem(row, 2, QtWidgets.QTableWidgetItem(e.mode))
            self.setItem(row, 3, QtWidgets.QTableWidgetItem(e.mtime))
            # 存数据
            name_item.setData(QtCore.Qt.UserRole, e)

    @staticmethod
    def _human_size(n: int) -> str:
        for unit in ["B", "K", "M", "G"]:
            if n < 1024:
                return f"{n:.0f}{unit}" if unit == "B" else f"{n:.1f}{unit}"
            n /= 1024
        return f"{n:.1f}T"

    def can_back(self) -> bool:
        return bool(self._back)

    def can_forward(self) -> bool:
        return bool(self._forward)

    def back(self):
        if not self._back:
            return
        self._forward.append(self.current_path)
        self.navigate(self._back.pop(), push_history=False)

    def forward(self):
        if not self._forward:
            return
        self._back.append(self.current_path)
        self.navigate(self._forward.pop(), push_history=False)

    def parent_path(self) -> str:
        p = PurePosixPath(self.current_path)
        return str(p.parent) if str(p.parent) != self.current_path else "/"

    # --- 事件 ---

    def _on_double_click(self, item: QtWidgets.QTableWidgetItem):
        e: Entry = item.data(QtCore.Qt.UserRole)
        if e is None:
            return
        if e.name == "..":
            self.navigate(self.parent_path())
            return
        full = self.current_path.rstrip("/") + "/" + e.name
        if e.is_dir or e.is_symlink and not self.bridge.read_file(full, max_bytes=1).startswith("[binary"):
            # symlink 目标未知，按目录尝试进；失败会报错
            self.navigate(full)

    def _on_context_menu(self, pos):
        item = self.itemAt(pos)
        menu = QtWidgets.QMenu(self)
        act_open = menu.addAction("打开/编辑")
        act_copy_path = menu.addAction("复制路径")
        act_new = menu.addMenu("新建")
        act_file = act_new.addAction("文件")
        act_dir = act_new.addAction("文件夹")
        act_del = menu.addAction("删除")
        chosen = menu.exec(self.viewport().mapToGlobal(pos))
        if chosen == act_copy_path:
            e = item.data(QtCore.Qt.UserRole) if item else None
            if e:
                QtWidgets.QApplication.clipboard().setText(
                    self.current_path.rstrip("/") + "/" + e.name)
        elif chosen == act_file:
            self._create_prompt(is_dir=False)
        elif chosen == act_dir:
            self._create_prompt(is_dir=True)
        elif chosen == act_del:
            self._delete_selected()
        elif chosen == act_open and item:
            e = item.data(QtCore.Qt.UserRole)
            if e and not e.is_dir:
                full = self.current_path.rstrip("/") + "/" + e.name
                self.activated.emit(("open_file", full))

    def _create_prompt(self, is_dir: bool):
        name, ok = QtWidgets.QInputDialog.getText(
            self, "新建" + ("文件夹" if is_dir else "文件"), "名称:")
        if not ok or not name:
            return
        target = self.current_path.rstrip("/") + "/" + name
        try:
            if is_dir:
                self.bridge.mkdir(target)
            else:
                self.bridge.write_file(target, "")
            self.reload()
        except Exception as e:
            QtWidgets.QMessageBox.critical(self, "失败", str(e))

    def _delete_selected(self):
        items = self.selectedItems()
        rows = {i.row() for i in items}
        if not rows:
            return
        paths = []
        for r in rows:
            it = self.item(r, 0)
            e = it.data(QtCore.Qt.UserRole)
            if e and e.name != "..":
                paths.append(self.current_path.rstrip("/") + "/" + e.name)
        if not paths:
            return
        ret = QtWidgets.QMessageBox.question(
            self, "确认删除",
            f"删除 {len(paths)} 项？\n" + "\n".join(paths[:10]),
            QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No)
        if ret != QtWidgets.QMessageBox.Yes:
            return
        for p in paths:
            try:
                self.bridge.delete(p, recursive=True)
            except Exception as e:
                QtWidgets.QMessageBox.warning(self, "删除失败", f"{p}: {e}")
        self.reload()

    def focusInEvent(self, e):
        super().focusInEvent(e)
        self.activated.emit(self)

    # --- 拖放 ---

    def dragEnterEvent(self, e: QtGui.QDragEnterEvent):
        if e.mimeData().hasUrls():
            e.acceptProposedAction()

    def dragMoveEvent(self, e):
        if e.mimeData().hasUrls():
            e.acceptProposedAction()

    def dropEvent(self, e: QtGui.QDropEvent):
        urls = e.mimeData().urls()
        local_files = [u.toLocalFile() for u in urls if u.isLocalFile()]
        if not local_files:
            return
        for f in local_files:
            remote = self.current_path.rstrip("/") + "/" + os.path.basename(f)
            try:
                self.bridge.push_file(f, remote)
            except Exception as err:
                QtWidgets.QMessageBox.critical(self, "上传失败", f"{f}: {err}")
        self.reload()


# ---------- 主窗口 ----------

class ClickOverlay(QtWidgets.QFrame):
    """半透明覆盖层：点击自身（非内部 panel）时发 close 信号。"""
    clicked_outside = QtCore.Signal()

    def __init__(self, inner: QtWidgets.QWidget, parent=None):
        super().__init__(parent)
        self._inner = inner
        self.setStyleSheet("background: rgba(0,0,0,120);")

    def mousePressEvent(self, e):
        # 点在内部 panel 上就不处理
        if not self._inner.geometry().contains(e.position().toPoint()):
            self.clicked_outside.emit()
        super().mousePressEvent(e)


class MainWindow(QtWidgets.QMainWindow):
    def __init__(self, bridge: AdbBridge):
        super().__init__()
        self.bridge = bridge
        self._theme = "dark"
        self.setWindowTitle("Android Root Browser")
        self.resize(1280, 800)

        self.left = FilePanel(bridge)
        self.right = FilePanel(bridge)
        self.active_panel: FilePanel = self.left

        for p in (self.left, self.right):
            p.path_changed.connect(self._on_path_changed)
            p.activated.connect(self._on_activated)

        # 顶栏
        self.top_bar = self._build_top_bar()

        # 中间 splitter
        self.mid = QtWidgets.QSplitter(QtCore.Qt.Horizontal)
        self.mid.addWidget(self.left)
        self.mid.addWidget(self.right)
        self.mid.setSizes([600, 600])

        self.dock = self._build_dock()

        # 浏览器页
        browser_page = QtWidgets.QWidget()
        bl = QtWidgets.QVBoxLayout(browser_page)
        bl.setContentsMargins(4, 4, 4, 4)
        bl.setSpacing(2)
        bl.addWidget(self.top_bar)
        bl.addWidget(self.mid, stretch=1)
        bl.addWidget(self.dock)

        # 编辑器页（全屏）
        self.editor_path_label = QtWidgets.QLabel("未打开文件")
        self.editor_path_label.setStyleSheet("padding:4px 8px; color:#888;")
        self.editor = QtWidgets.QPlainTextEdit()
        self.editor.setTabChangesFocus(True)
        editor_bottom = QtWidgets.QWidget()
        eb = QtWidgets.QHBoxLayout(editor_bottom)
        eb.setContentsMargins(4, 2, 4, 4)
        self.btn_back_to_browser = FluentButton("← 返回")
        self.btn_save = FluentButton("保存 (Ctrl+S)")
        self.btn_save_as = FluentButton("另存为…")
        self.btn_save.setDefault(True)
        eb.addWidget(self.btn_back_to_browser)
        eb.addStretch(1)
        eb.addWidget(self.btn_save)
        eb.addWidget(self.btn_save_as)

        editor_page = QtWidgets.QWidget()
        el = QtWidgets.QVBoxLayout(editor_page)
        el.setContentsMargins(4, 4, 4, 4)
        el.setSpacing(2)
        el.addWidget(self.editor_path_label)
        el.addWidget(self.editor, stretch=1)
        el.addWidget(editor_bottom)

        # 堆叠：浏览器 / 编辑器
        self.stack = QtWidgets.QStackedWidget()
        self.stack.addWidget(browser_page)   # index 0
        self.stack.addWidget(editor_page)     # index 1
        self.current_editor_path: str = ""

        self.left.activated.connect(self._handle_special)
        self.right.activated.connect(self._handle_special)

        self.setCentralWidget(self.stack)

        # 侧栏设置（QDockWidget）
        self._build_sidebar()
        self.btn_toggle_sidebar.clicked.connect(self._toggle_sidebar)

        # 编辑器按钮
        self.btn_back_to_browser.clicked.connect(self._close_editor)
        self.btn_save.clicked.connect(self._save_editor)
        self.btn_save_as.clicked.connect(self._save_editor_as)

        # 状态栏
        self.status = self.statusBar()
        self.status.hide()

        # 初始路径
        self.left.navigate("/data")
        self.right.navigate("/sdcard")

        # 设备检查
        try:
            serial = bridge.check_device()
            root = bridge.check_su()
            self.lbl_device.setText(f"● {serial}\nroot: {'yes' if root else 'NO'}")
        except Exception as e:
            self.lbl_device.setText("● 未连接")
            QtWidgets.QMessageBox.critical(self, "设备错误", str(e))

    def _build_top_bar(self):
        bar = QtWidgets.QWidget()
        h = QtWidgets.QHBoxLayout(bar)
        h.setContentsMargins(4, 2, 4, 2)

        self.btn_toggle_sidebar = FluentToolButton()
        self.btn_toggle_sidebar.setText("≡")
        self.btn_toggle_sidebar.setFixedWidth(32)

        self.path_edit = QtWidgets.QLineEdit()
        self.path_edit.setPlaceholderText("路径")
        self.path_edit.returnPressed.connect(self._on_path_enter)

        # 所有小工具收进一个按钮
        btn_tools = QtWidgets.QToolButton()
        btn_tools.setText("工具 ▾")
        btn_tools.setPopupMode(QtWidgets.QToolButton.ToolButtonPopupMode.InstantPopup)
        tools_menu = QtWidgets.QMenu(btn_tools)
        tools_menu.addAction("刷新", lambda: self.active_panel.reload())
        tools_menu.addAction("搜索…", self._on_search)
        tools_menu.addSeparator()
        sort_menu = tools_menu.addMenu("排序方式")
        sort_menu.addAction("名称", lambda: self._apply_sort(0))
        sort_menu.addAction("大小", lambda: self._apply_sort(1))
        sort_menu.addAction("时间", lambda: self._apply_sort(3))
        btn_tools.setMenu(tools_menu)

        h.addWidget(self.btn_toggle_sidebar)
        h.addWidget(self.path_edit, stretch=1)
        h.addWidget(btn_tools)
        return bar

    def _build_sidebar(self):
        panel = QtWidgets.QFrame()
        panel.setFixedWidth(240)
        panel.setStyleSheet("QFrame { border-right: 1px solid #555; }")
        v = QtWidgets.QVBoxLayout(panel)
        v.setContentsMargins(12, 12, 12, 12)
        v.setSpacing(8)

        self.lbl_device = QtWidgets.QLabel("连接中…")
        self.lbl_device.setStyleSheet("font-weight:bold; padding-bottom:8px;")
        v.addWidget(self.lbl_device)

        v.addWidget(QtWidgets.QLabel("外观"))
        self.btn_dark = FluentButton("🌙 深色")
        self.btn_light = FluentButton("☀️ 浅色")
        self.btn_dark.clicked.connect(lambda: self._apply_theme("dark"))
        self.btn_light.clicked.connect(lambda: self._apply_theme("light"))
        v.addWidget(self.btn_dark)
        v.addWidget(self.btn_light)

        v.addStretch(1)

        overlay = ClickOverlay(panel, self)
        ol = QtWidgets.QVBoxLayout(overlay)
        ol.setContentsMargins(0, 0, 0, 0)
        ol.addWidget(panel, alignment=QtCore.Qt.AlignLeft)
        overlay.clicked_outside.connect(overlay.hide)
        overlay.hide()
        self._sidebar_overlay = overlay

    def _toggle_sidebar(self):
        if self._sidebar_overlay.isVisible():
            self._sidebar_overlay.hide()
        else:
            self._sidebar_overlay.setGeometry(self.rect())
            self._sidebar_overlay.show()
            self._sidebar_overlay.raise_()

    def _apply_theme(self, theme: str):
        from qfluentwidgets import setTheme, Theme
        self._theme = theme
        setTheme(Theme.DARK if theme == "dark" else Theme.LIGHT)

    def _build_dock(self):
        dock = QtWidgets.QWidget()
        h = QtWidgets.QHBoxLayout(dock)
        h.setContentsMargins(0, 2, 0, 2)
        # 左右加弹簧，让 5 个按钮水平居中
        h.addStretch(1)

        self.btn_back = FluentButton("← 后退")
        self.btn_fwd = FluentButton("前进 →")
        self.btn_new = FluentButton("+ 新建")
        self.btn_sync = FluentButton("同级")
        self.btn_up = FluentButton("↑ 上级")

        for b in (self.btn_back, self.btn_fwd, self.btn_new, self.btn_sync, self.btn_up):
            h.addWidget(b)

        h.addStretch(1)

        self.btn_back.clicked.connect(self._on_back)
        self.btn_fwd.clicked.connect(self._on_forward)
        self.btn_up.clicked.connect(self._on_up)
        self.btn_sync.clicked.connect(self._on_sync)
        self.btn_new.clicked.connect(self._on_new_menu)
        return dock

    # --- 事件 ---

    def _on_activated(self, panel):
        if isinstance(panel, FilePanel):
            self.active_panel = panel
            self.path_edit.setText(panel.current_path)

    def _on_path_changed(self, path):
        # 只更新当前活动栏的路径框
        self.path_edit.setText(path)

    def _on_path_enter(self):
        p = self.path_edit.text().strip()
        if p:
            self.active_panel.navigate(p)

    def _handle_special(self, payload):
        # payload 可能是 FilePanel 或 ("open_file", path)
        if isinstance(payload, tuple) and payload[0] == "open_file":
            self._open_file(payload[1])

    def _open_file(self, path: str):
        try:
            content = self.bridge.read_file(path, max_bytes=2_000_000)
        except Exception as e:
            QtWidgets.QMessageBox.critical(self, "读取失败", str(e))
            return
        if content.startswith("[binary"):
            QtWidgets.QMessageBox.information(self, "二进制", content)
            return
        # 保存两栏的滚动位置和选中行，返回时还原
        self._saved_scroll = (
            self.left.verticalScrollBar().value(),
            self.right.verticalScrollBar().value(),
            self.left.currentRow(),
            self.right.currentRow(),
        )
        self.current_editor_path = path
        self.editor_path_label.setText(path)
        self.editor.setPlainText(content)
        self.editor.document().setModified(False)
        self.stack.setCurrentIndex(1)  # 切到编辑页

    def _close_editor(self):
        if self.editor.document().isModified():
            ret = QtWidgets.QMessageBox.question(
                self, "未保存",
                f"{self.current_editor_path}\n有未保存的修改，保存？",
                QtWidgets.QMessageBox.Save | QtWidgets.QMessageBox.Discard | QtWidgets.QMessageBox.Cancel)
            if ret == QtWidgets.QMessageBox.Cancel:
                return
            if ret == QtWidgets.QMessageBox.Save:
                self._save_editor()
        self.stack.setCurrentIndex(0)
        # 还原滚动位置
        if hasattr(self, "_saved_scroll"):
            lv, rv, lr, rr = self._saved_scroll
            self.left.verticalScrollBar().setValue(lv)
            self.right.verticalScrollBar().setValue(rv)
            if lr >= 0:
                self.left.selectRow(lr)
            if rr >= 0:
                self.right.selectRow(rr)

    def _save_editor(self):
        if not self.current_editor_path:
            return
        try:
            self.bridge.write_file(self.current_editor_path, self.editor.toPlainText())
            self.editor.document().setModified(False)
            self.status.showMessage(f"saved: {self.current_editor_path}", 2000)
        except Exception as e:
            QtWidgets.QMessageBox.critical(self, "保存失败", str(e))

    def _save_editor_as(self):
        path, ok = QtWidgets.QInputDialog.getText(
            self, "另存为", "新路径:", self.current_editor_path)
        if not ok or not path:
            return
        try:
            self.bridge.write_file(path, self.editor.toPlainText())
            self.current_editor_path = path
            self.editor_path_label.setText(path)
            self.editor.document().setModified(False)
            self.status.showMessage(f"saved: {path}", 2000)
        except Exception as e:
            QtWidgets.QMessageBox.critical(self, "保存失败", str(e))

    # --- dock 按钮 ---

    def _on_back(self):
        self.active_panel.back()

    def _on_forward(self):
        self.active_panel.forward()

    def _on_up(self):
        self.active_panel.navigate(self.active_panel.parent_path())

    def _on_sync(self):
        # 把另一栏切到当前活动栏的路径
        other = self.right if self.active_panel is self.left else self.left
        other.navigate(self.active_panel.current_path)

    def _on_new_menu(self):
        self._show_new_dialog()

    def _show_new_dialog(self):
        # 居中弹窗：输入框 + 取消/文件/文件夹
        box = QtWidgets.QFrame()
        box.setFixedWidth(360)
        box.setStyleSheet(
            "QFrame { border-radius: 8px; }"
            "QLineEdit { padding: 8px; border: 1px solid #888; border-radius: 4px; }")

        v = QtWidgets.QVBoxLayout(box)
        v.setContentsMargins(16, 16, 16, 16)
        v.setSpacing(10)
        v.addWidget(QtWidgets.QLabel("新建"))
        edit = QtWidgets.QLineEdit()
        edit.setPlaceholderText("名称")
        v.addWidget(edit)
        row = QtWidgets.QHBoxLayout()
        btn_cancel = FluentButton("取消")
        btn_file = FluentButton("文件")
        btn_dir = FluentButton("文件夹")
        row.addWidget(btn_cancel)
        row.addStretch(1)
        row.addWidget(btn_dir)
        row.addWidget(btn_file)
        v.addLayout(row)

        overlay = ClickOverlay(box, self)
        overlay.setGeometry(self.rect())
        ol = QtWidgets.QVBoxLayout(overlay)
        ol.setContentsMargins(0, 0, 0, 0)
        ol.addStretch(1)
        ol.addWidget(box, alignment=QtCore.Qt.AlignHCenter)
        ol.addStretch(1)

        def close():
            overlay.hide()
            overlay.deleteLater()

        def do_create(is_dir: bool):
            name = edit.text().strip()
            if not name:
                close()
                return
            target = self.active_panel.current_path.rstrip("/") + "/" + name
            try:
                if is_dir:
                    self.bridge.mkdir(target)
                else:
                    self.bridge.write_file(target, "")
                self.active_panel.reload()
            except Exception as e:
                QtWidgets.QMessageBox.critical(self, "失败", str(e))
            close()

        btn_cancel.clicked.connect(close)
        btn_file.clicked.connect(lambda: do_create(False))
        btn_dir.clicked.connect(lambda: do_create(True))
        edit.returnPressed.connect(lambda: do_create(False))
        overlay.clicked_outside.connect(close)

        overlay.show()
        overlay.raise_()
        edit.setFocus()
        self._new_overlay = overlay

    def _on_search(self):
        name, ok = QtWidgets.QInputDialog.getText(self, "搜索", "文件名通配符（如 *.log）:")
        if not ok or not name:
            return
        try:
            results = self.bridge.exec_shell(
                f"find {self.active_panel.current_path} -name {repr(name)} 2>/dev/null | head -n 50",
                timeout=30,
            )
        except Exception as e:
            QtWidgets.QMessageBox.critical(self, "搜索失败", str(e))
            return
        box = QtWidgets.QMessageBox(self)
        box.setWindowTitle("搜索结果")
        box.setText(results or "(无结果)")
        box.exec()

    def _apply_sort(self, col: int):
        panel = self.active_panel
        panel.setSortingEnabled(True)
        panel.sortItems(col)


def main():
    from qfluentwidgets import setTheme, Theme
    app = QtWidgets.QApplication(sys.argv)
    setTheme(Theme.DARK)
    bridge = AdbBridge()
    win = MainWindow(bridge)
    win.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
