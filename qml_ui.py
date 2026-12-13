"""
qml_ui.py — 入口。跑：python qml_ui.py
"""
from __future__ import annotations

import os
import sys

import shiboken6
from PySide6.QtCore import QUrl, qInstallMessageHandler
from PySide6.QtGui import QGuiApplication, QIcon
from PySide6.QtQml import QQmlApplicationEngine

from qml_model import Bridge


def get_resource_path(relative_path):
    """获取资源文件路径，兼容开发环境和 PyInstaller 打包环境"""
    import sys
    if hasattr(sys, '_MEIPASS'):
        # PyInstaller 打包后，资源在 _MEIPASS 目录
        return os.path.join(sys._MEIPASS, relative_path)
    # 开发环境，在脚本所在目录
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), relative_path)


def main():
    def handler(mode, ctx, msg):
        print(f"[QML] {msg}", flush=True)

    qInstallMessageHandler(handler)
    from PySide6.QtQuickControls2 import QQuickStyle
    QQuickStyle.setStyle("Material")
    app = QGuiApplication(sys.argv)
    app.setApplicationVersion("2.0.0")

    # Windows 任务栏设置：设置 AppUserModelID，让任务栏显示自定义图标，而不是 Python 图标
    if sys.platform == "win32":
        import ctypes
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("DnyManager.RootBrowser")

    # 打包后把工作目录切到资源目录，让相对路径的 svg/图片都能找到
    if hasattr(sys, '_MEIPASS'):
        os.chdir(sys._MEIPASS)

    # 设置窗口图标
    icon_path = get_resource_path(os.path.join("img", "dfy.jpg"))
    if os.path.exists(icon_path):
        app.setWindowIcon(QIcon(icon_path))

    bridge = Bridge()
    app.aboutToQuit.connect(bridge.shutdown)

    # 想一启动就带 MCP Server：设 DSH_MCP_AUTOSTART=1（等价于点侧边栏那个"启动 MCP Server"）
    if os.environ.get("DSH_MCP_AUTOSTART") == "1":
        bridge.toggleMcp()

    engine = QQmlApplicationEngine()
    ctx = engine.rootContext()

    # 这三个上下文属性是 QML 里 rootObj / leftPanel / rightPanel 的唯一来源。
    # 一旦它们是 None，QML 会刷一屏 "TypeError: Cannot read property 'xxx' of null"
    # （每个绑定都报一次），窗口虽然能出来但整个界面是死的。
    if bridge is None or getattr(bridge, "left", None) is None or getattr(bridge, "right", None) is None:
        print("启动中止：Bridge/left/right 里有 None —— QML 会拿不到 rootObj/leftPanel/rightPanel",
              flush=True)
        sys.exit(2)

    ctx.setContextProperty("rootObj", bridge)
    ctx.setContextProperty("leftPanel", bridge.left)
    ctx.setContextProperty("rightPanel", bridge.right)

    # PySide6 **不会**替我们持有这些 Python 对象的引用：只挂到 QML 上下文上的对象
    # 有可能被 GC 回收，回收之后 QML 侧看到的就是 null。挂到 app 上做永久强引用。
    app._dsh_refs = (bridge, bridge.left, bridge.right)
    print(f"[UI] 上下文属性注入: rootObj=ok leftPanel=ok rightPanel=ok "
          f"(设备={'已连接' if bridge.deviceConnected else '未连接'})", flush=True)

    qml_path = get_resource_path("main.qml")
    try:
        engine.load(QUrl.fromLocalFile(qml_path))
        if not engine.rootObjects():
            print("FAILED to load QML", flush=True)
            sys.exit(-1)
        sys.exit(app.exec())
    finally:
        bridge.shutdown()
        # 先销毁 QML 绑定，此时上下文引用的三个 Python 对象仍然存活。
        shiboken6.delete(engine)
        del app._dsh_refs


if __name__ == "__main__":
    main()
