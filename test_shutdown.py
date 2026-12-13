"""Exercise real QML teardown in a separate process without touching a phone."""
import os
from pathlib import Path
import subprocess
import sys
import threading
import unittest
from unittest.mock import patch


class ShutdownTest(unittest.TestCase):
    def test_close_during_poll(self):
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
                   DSH_MCP_AUTOSTART="0", PYTHONUTF8="1")
        result = subprocess.run([sys.executable, str(Path(__file__).resolve())],
                                env=env, capture_output=True, encoding="utf8", timeout=20)
        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log)
        self.assertNotRegex(log, r"TypeError:|RuntimeError:|Traceback|读取动态配色失败")
        self.assertIn("late poll completed", log)


def exercise():
    import shiboken6
    import qml_ui
    from PySide6.QtCore import QTimer
    from device_link import DeviceLink
    from adb_bridge import AdbBridge

    started = threading.Event()
    release = threading.Event()
    workers = []

    def poll(link, current, automatic=True):
        if automatic:
            workers.append(threading.current_thread())
            started.set()
            release.wait(10)
        return "mock-usb"

    class TestEngine(qml_ui.QQmlApplicationEngine):
        def load(self, url):
            super().load(url)
            self.bridge = self.rootContext().contextProperty("rootObj")
            engines.append(self)
            window = self.rootObjects()[0]

            def close_when_busy():
                if started.is_set():
                    window.close()
                else:
                    QTimer.singleShot(20, close_when_busy)

            close_when_busy()

    engines = []
    with patch.object(DeviceLink, "poll", poll), patch.object(AdbBridge, "list_dir", return_value=[]), \
            patch.object(AdbBridge, "exec_shell", return_value=""), \
            patch("monet.subprocess.check_output", return_value="30"), \
            patch.object(qml_ui, "QQmlApplicationEngine", TestEngine):
        try:
            qml_ui.main()
        except SystemExit as exit_status:
            assert exit_status.code == 0
        engine = engines[0]
        assert not shiboken6.isValid(engine)
        shiboken6.delete(engine.bridge)
        release.set()
        workers[0].join(3)
        assert not workers[0].is_alive()
        print("late poll completed")


if __name__ == "__main__":
    exercise()
