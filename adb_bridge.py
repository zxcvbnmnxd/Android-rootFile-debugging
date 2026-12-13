"""
adb_bridge.py — 走 adb + root 通道访问 Android 文件系统的核心层。

设计原则：
- UI（PySide6）和 MCP server 都只调用本层，不要直接拼 adb 命令。
- 读用 exec-out（避免 CRLF 损坏二进制/文本）。
- 写小文件走 base64 stdin 直写目标路径，不碰 /data/local/tmp；
  写大文件走 push 到 /data/local/tmp 再 su mv。
- 写完自动按父目录的 uid:gid 和 SELinux context 修正。
"""

from __future__ import annotations

import base64
import os
import re
import shlex
import subprocess
import time
from dataclasses import dataclass
from typing import Optional

# Windows 下不创建控制台窗口
NO_WINDOW = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0


@dataclass
class Entry:
    name: str
    mode: str          # 例如 -rw-r--r--
    is_dir: bool
    is_symlink: bool
    size: int
    owner: str
    group: str
    mtime: str         # ls 输出里的原始时间串
    target: str = ""   # 软链目标


class AdbError(RuntimeError):
    pass


class AdbBridge:
    def __init__(self, adb_path: str = "adb", serial: Optional[str] = None):
        self.adb_path = adb_path
        self.serial = serial
        self.require_selection = False

    # ---------- 基础 ----------

    def _base(self) -> list[str]:
        if self.require_selection and not self.serial:
            raise AdbError("没有选中的设备")
        cmd = [self.adb_path]
        if self.serial:
            cmd += ["-s", self.serial]
        return cmd

    def check_device(self) -> str:
        """返回已授权设备 serial；没设备/未授权就抛错。"""
        r = subprocess.run([self.adb_path, "devices"], timeout=6, capture_output=True, text=True, creationflags=NO_WINDOW)
        devices = []
        for line in r.stdout.splitlines()[1:]:
            line = line.strip()
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) >= 2 and parts[1].strip() == "device":
                devices.append(parts[0])
        if not devices:
            raise AdbError(
                "没有已授权的 adb 设备。请：\n"
                "  1) USB 连接手机并打开 USB 调试\n"
                "  2) 手机上点「允许此电脑调试」\n"
                "  3) adb devices 看到 device 字样"
            )
        if self.serial:
            if self.serial not in devices:
                raise AdbError("选中的设备不在线")
            return self.serial
        if self.require_selection or len(devices) != 1:
            raise AdbError("请选择一个设备")
        return devices[0]

    def check_su(self) -> bool:
        """root 可用性。返回 True 表示 su 能拿到 uid=0。"""
        try:
            out = self.exec_shell("id -u", timeout=10)
            return out.strip() == "0"
        except Exception:
            return False

    # ---------- 命令执行 ----------

    def exec_shell(self, cmd: str, timeout: int = 30) -> str:
        """以 root 跑 shell 命令，返回 stdout+stderr（文本）。"""
        full = f"su -c {shlex.quote(cmd)}"
        r = subprocess.run(
            self._base() + ["shell", full],
            capture_output=True, timeout=timeout,
            creationflags=NO_WINDOW,
        )
        out = r.stdout.decode("utf-8", errors="replace")
        err = r.stderr.decode("utf-8", errors="replace")
        combined = out
        if err.strip():
            combined += ("\n[stderr]\n" + err)
        return combined

    def exec_out(self, cmd: str, timeout: int = 30) -> bytes:
        """以 root 跑命令，exec-out 模式返回原始字节（不做 CRLF 转换）。"""
        full = f"su -c {shlex.quote(cmd)}"
        r = subprocess.run(
            self._base() + ["exec-out", full],
            capture_output=True, timeout=timeout,
            creationflags=NO_WINDOW,
        )
        return r.stdout

    # ---------- 文件操作 ----------

    _LS_RE = re.compile(
        r"^([\-bcdlpsDw][rwxsStT-]{9})[ \t]+"
        r"(\d+)[ \t]+(\S+)[ \t]+(\S+)[ \t]+(\d+)[ \t]+"
        r"(\d{4}-\d{2}-\d{2}\s+[\d:]+|\w{3}\s+\d+\s+(?:[\d:]+|\d+))[ \t]+(.*)$"
    )

    def list_dir(self, path: str) -> list[Entry]:
        raw = self.exec_shell(f"ls -la {shlex.quote(path)}", timeout=15)
        entries: list[Entry] = []
        for line in raw.splitlines():
            line = line.rstrip("\r")
            if not line or line.startswith("total ") or line.startswith("[stderr]"):
                continue
            m = self._LS_RE.match(line)
            if not m:
                continue
            mode, _links, owner, group, size, mtime, name = m.groups()
            if name in (".", ".."):
                continue
            is_dir = mode.startswith("d")
            is_link = mode.startswith("l")
            target = ""
            if is_link and " -> " in name:
                name, target = name.split(" -> ", 1)
            entries.append(Entry(
                name=name, mode=mode,
                is_dir=is_dir, is_symlink=is_link,
                size=int(size), owner=owner, group=group,
                mtime=mtime, target=target,
            ))
        return entries

    def read_file(self, path: str, max_bytes: int = 5_000_000) -> str:
        data = self.exec_out(f"cat {shlex.quote(path)}", timeout=30)
        truncated = False
        if len(data) > max_bytes:
            data = data[:max_bytes]
            truncated = True
        if b"\x00" in data[:4096]:
            note = f"[binary file, {len(data)} bytes]"
            return note + (" (truncated)" if truncated else "")
        # adb on Windows + su -c 会把 \n 转成 \r\n，这里还原。
        # 只对文本（无 null 字节）做，避免损坏二进制。
        data = data.replace(b"\r\n", b"\n")
        text = data.decode("utf-8", errors="replace")
        if truncated:
            text += "\n...[truncated]..."
        return text

    def read_bytes(self, path: str, max_bytes: int = 20_000_000) -> bytes:
        """读原始字节（不做 CRLF 转换，用于图片等二进制）。"""
        data = self.exec_out(f"cat {shlex.quote(path)}", timeout=60)
        return data[:max_bytes]

    def _parent_meta(self, remote_path: str) -> tuple[str, str]:
        """返回父目录的 (uid:gid, se_context)。用于写完文件后修正。"""
        parent = os.path.dirname(remote_path.rstrip("/")) or "/"
        out = self.exec_shell(
            f"stat -c '%u:%g %C' {shlex.quote(parent)}", timeout=10
        ).strip()
        parts = out.split()
        uid_gid = parts[0] if parts else "0:0"
        ctx = parts[1] if len(parts) > 1 else ""
        return uid_gid, ctx

    def write_file(self, remote_path: str, content: str | bytes) -> str:
        """把内容直接写到 remote_path（绝对路径）。

        - 不走 /data/local/tmp，用 base64 + stdin 直写。
        - 写完自动 chown/chmod/chcon 继承父目录。
        """
        if isinstance(content, str):
            data = content.encode("utf-8")
        else:
            data = content
        b64 = base64.b64encode(data)
        uid_gid, ctx = self._parent_meta(remote_path)
        quoted = shlex.quote(remote_path)

        inner = f"base64 -d > {quoted}"
        full = f"su -c {shlex.quote(inner)}"
        proc = subprocess.run(
            self._base() + ["shell", full],
            input=b64, capture_output=True, timeout=60,
        )
        if proc.returncode != 0:
            raise AdbError(
                f"write failed rc={proc.returncode}: "
                f"{proc.stderr.decode('utf-8', errors='replace')}"
            )

        fixes = [f"chown {uid_gid} {quoted}", f"chmod 0644 {quoted}"]
        if ctx:
            fixes.append(f"chcon {shlex.quote(ctx)} {quoted}")
        self.exec_shell(" && ".join(fixes), timeout=10)
        return f"wrote {len(data)} bytes -> {remote_path} (owner={uid_gid}, ctx={ctx})"

    def push_file(self, local_path: str, remote_path: str) -> str:
        """大文件上传：adb push 到 /data/local/tmp，再 su mv 到目标。"""
        if not os.path.isfile(local_path):
            raise AdbError(f"local file not found: {local_path}")
        basename = os.path.basename(remote_path) or "upload"
        staging = f"/data/local/tmp/.stg_{int(time.time())}_{basename}"
        subprocess.run(
            self._base() + ["push", local_path, staging],
            capture_output=True, timeout=600, check=True,
            creationflags=NO_WINDOW,
        )
        uid_gid, ctx = self._parent_meta(remote_path)
        quoted = shlex.quote(remote_path)
        qstg = shlex.quote(staging)
        fixes = [f"mv {qstg} {quoted}", f"chown {uid_gid} {quoted}"]
        if ctx:
            fixes.append(f"chcon {shlex.quote(ctx)} {quoted}")
        self.exec_shell(" && ".join(fixes), timeout=30)
        return f"uploaded {local_path} -> {remote_path}"

    # ---------- 便捷 ----------

    def mkdir(self, path: str) -> str:
        return self.exec_shell(f"mkdir -p {shlex.quote(path)}", timeout=10)

    def delete(self, path: str, recursive: bool = False) -> str:
        flag = "-rf" if recursive else "-f"
        return self.exec_shell(f"rm {flag} {shlex.quote(path)}", timeout=30)
