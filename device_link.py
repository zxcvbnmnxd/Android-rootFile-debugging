"""USB and verified LAN handover for an already authorised Android device."""
from ipaddress import IPv4Address, IPv4Network
import hashlib
import json
import re
import subprocess
import time

from adb_bridge import AdbError, NO_WINDOW

LAN = tuple(map(IPv4Network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))


def endpoint(address, port):
    ip = IPv4Address(address.strip())
    if not any(ip in net for net in LAN) or not 1 <= port <= 65535:
        raise ValueError("请输入局域网 IPv4 地址及有效端口")
    return f"{ip}:{port}"


class IdentityError(AdbError):
    pass


class DeviceLink:
    def __init__(self, adb="adb", trust_path=None):
        self.adb = adb
        self.target = None
        self.identity = None
        self.retry = 0
        self.selected_usb = None

        self.trust_path = trust_path
        self.profile = {}
        self.dual = False
        self.warning = ""
        self.next_setup = 0
        if trust_path:
            try:
                data = json.loads(trust_path.read_text("utf8"))
                if (isinstance(data, dict) and type(data.get("port")) is int
                        and 1 <= data["port"] <= 65535 and data.get("network")
                        and data.get("usb") and data.get("identity")):
                    self.profile = data
            except (OSError, ValueError):
                pass

    @staticmethod
    def digest(value):
        return hashlib.sha256(value.encode()).hexdigest()

    def network(self, serial):
        status = self.run("-s", serial, "shell", "cmd wifi status")
        m = re.search(r"\bBSSID:\s*((?:[0-9a-f]{2}:){5}[0-9a-f]{2})\b", status, re.I)
        if not m or m[1].lower() in ("02:00:00:00:00:00", "00:00:00:00:00:00"):
            raise AdbError("无法确认 Wi-Fi 接入点，请用单次连接")
        return self.digest(m[1].lower())

    def forget(self):
        self.profile = {}
        self.dual = False
        self.warning = ""
        if self.trust_path:
            self.trust_path.unlink(missing_ok=True)

    def remember(self, usb, port):
        if not usb or ":" in usb or usb.startswith("emulator-"):
            raise AdbError("请先选择 USB 真机")
        profile = dict(usb=self.digest(usb), network=self.network(usb), port=port)
        address = self.wifi_ip(usb)
        dest = endpoint(address, port)
        self.enable(usb, address, port)
        self.selected_usb = usb
        profile["identity"] = self.digest(self.identity)
        self.profile = profile
        self.dual = self.devices().get(usb) == "device"
        if self.trust_path:
            try:
                self.trust_path.write_text(json.dumps(profile), encoding="utf8")
            except OSError:
                self.warning = "连接已建立，但无法保存信任记录"
        return usb if self.dual else dest

    def _automatic(self, devices, usb):
        # Keep USB usable even when Wi-Fi is unavailable or a VPN blocks LAN.
        self.selected_usb = usb
        self.dual = False
        try:
            if self.digest(self.identify(usb)) != self.profile["identity"]:
                self.warning = "手机身份已变化，请重新确认"
                return usb
            if self.network(usb) != self.profile["network"]:
                self.warning = "Wi-Fi 接入点已变化，未启用自动连接"
                if self.target:
                    self.restore(usb)
                return usb
            address = self.wifi_ip(usb)
            port = self.profile["port"]
            dest = endpoint(address, port)
            if devices.get(dest) == "device":
                identity = self.identify(dest)
                if self.digest(identity) != self.profile["identity"]:
                    raise IdentityError("局域网设备身份不符")
                self.target, self.identity = dest, identity
            elif time.monotonic() >= self.next_setup:
                self.next_setup = time.monotonic() + 15
                active = self.run("-s", usb, "shell", "getprop service.adb.tcp.port")
                if active == str(port):
                    self.connect(dest, self.identify(usb))
                else:
                    self.enable(usb, address, port)
                if self.devices().get(usb) != "device":
                    return dest
            else:
                return usb
            self.dual = True
            self.warning = ""
        except (AdbError, OSError, ValueError) as exc:
            self.warning = str(exc)
        return usb

    def run(self, *args):
        try:
            r = subprocess.run([self.adb, *args], capture_output=True, timeout=7,
                               encoding="utf-8", errors="replace", creationflags=NO_WINDOW)
        except FileNotFoundError:
            raise AdbError("找不到 adb，请安装 Platform-Tools 并检查 PATH") from None
        except subprocess.TimeoutExpired:
            raise AdbError("连接超时，请检查手机地址、VPN 局域网权限及防火墙") from None
        if r.returncode:
            raise AdbError((r.stderr or r.stdout).strip() or "ADB 操作失败")
        return r.stdout.strip()

    def devices(self):
        rows = [line.split() for line in self.run("devices", "-l").splitlines()]
        return {r[0]: r[1] for r in rows if len(r) >= 2 and r[1] in
                ("device", "offline", "unauthorized", "recovery", "bootloader")}

    def select(self, serial):
        if ":" in serial:
            identity = self.identify(serial)
            self.target, self.identity = serial, identity
            self.retry = 0
        else:
            self.selected_usb = serial
            self.target = self.identity = None
        return serial

    def wifi_ip(self, serial):
        raw = self.run("-s", serial, "shell", "ip -4 -o addr show")
        matches = re.findall(r"\d+:\s+(?:wlan|wifi|eth)\d+\s+inet\s+([\d.]+)/", raw)
        if not matches:
            raise AdbError("未找到手机 Wi-Fi 地址，请检查网络或手动填写")
        return matches[0]

    def identify(self, serial):
        value = self.run("-s", serial, "shell", "getprop ro.serialno")
        if not value or value.lower() == "unknown":
            raise AdbError("无法确认手机身份，请检查 ADB 授权")
        return value

    def connect(self, dest, expected=None):
        result = self.run("connect", dest)
        if self.devices().get(dest) != "device":
            raise AdbError(f"{result}。请检查授权、端口、Wi-Fi 和 VPN 局域网权限")
        actual = self.identify(dest)
        if expected and actual != expected:
            self.run("disconnect", dest)
            raise IdentityError("设备身份不符，已拒绝切换")
        if self.identity and actual != self.identity:
            self.selected_usb = None
        self.target, self.identity = dest, actual
        self.retry = time.monotonic() + 10
        return dest

    def enable(self, usb, address, port):
        if not usb or ":" in usb or usb.startswith("emulator-"):
            raise AdbError("请先选择已授权的 USB 真机")
        address = address.strip() or self.wifi_ip(usb)
        dest = endpoint(address, port)
        expected = self.identify(usb)
        self.run("-s", usb, "tcpip", str(port))
        for _ in range(3):
            time.sleep(1)
            try:
                return self.connect(dest, expected)
            except IdentityError as exc:
                error = str(exc)
                break
            except (AdbError, OSError) as exc:
                error = str(exc)
        try:
            self.restore(usb)
        except (AdbError, OSError):
            raise AdbError(f"连接 {dest} 失败，监听可能仍开启，请接回 USB 并恢复。{error}")
        raise AdbError(f"连接 {dest} 失败，已请求恢复 USB。{error}")

    def restore(self, serial):
        if not serial:
            raise AdbError("请先连接设备")
        self.run("-s", serial, "usb")
        if ":" not in serial:
            self.selected_usb = serial
        self.target = self.identity = None

    def poll(self, current, automatic=True):
        devices = self.devices()
        self.dual = False
        if self.profile:
            usb = next((k for k, state in devices.items() if state == "device"
                        and ":" not in k and self.digest(k) == self.profile["usb"]), None)
            if usb and (not self.selected_usb or self.selected_usb == usb):
                if automatic:
                    return self._automatic(devices, usb)
                self.selected_usb = usb
                return usb
            if not self.target and not self.selected_usb:
                for name, state in devices.items():
                    if (state == "device" and name.endswith(":" + str(self.profile["port"]))
                            and self.digest(self.identify(name)) == self.profile["identity"]
                            and self.network(name) == self.profile["network"]):
                        return self.select(name)
                if devices:
                    raise AdbError("未找到已信任手机，请手动选择设备")
                return None
        if self.target:
            if devices.get(self.target) == "device":
                if (current != self.target or self.profile) and self.identify(self.target) != self.identity:
                    raise AdbError("设备身份已变化，请重新选择")
                if self.profile and self.network(self.target) != self.profile["network"]:
                    self.restore(self.target)
                    raise AdbError("Wi-Fi 已变化，已请求恢复 USB")
                return self.target
            if time.monotonic() >= self.retry:
                self.retry = time.monotonic() + 10
                try:
                    dest = self.connect(self.target, self.identity)
                    if self.profile and self.network(dest) != self.profile["network"]:
                        self.restore(dest)
                        raise AdbError("Wi-Fi 已变化，已请求恢复 USB")
                    return dest
                except IdentityError:
                    self.retry = float("inf")
                    raise
            return None
        if devices.get(current) == "device":
            return current
        if self.selected_usb:
            if devices.get(self.selected_usb) == "device":
                return self.selected_usb
            raise AdbError("等待所选 USB 设备，请接回手机或手动选择其他设备")
        online = [k for k, state in devices.items() if state == "device"]
        if len(online) == 1:
            return self.select(online[0])
        if len(online) > 1:
            raise AdbError("检测到多个设备，请选择目标")
        if "unauthorized" in devices.values():
            raise AdbError("请在手机上允许 USB 调试")
        return None
