"""Run with python -m unittest test_device_link. No phone or ADB required."""
import unittest
from unittest.mock import Mock, patch

from adb_bridge import AdbError
from device_link import DeviceLink, endpoint

DEST = "192.168.1.8:5555"


class ConnectionTests(unittest.TestCase):
    def setUp(self):
        self.link = DeviceLink()
        self.link.run = Mock(return_value="")

    def test_local_network_only(self):
        self.assertEqual(endpoint("192.168.1.8", 5555), DEST)
        for ip, port in [("127.0.0.1", 5555), ("8.8.8.8", 5555),
                         ("10.0.0.1", 0), ("10.0.0.1", 65536)]:
            with self.assertRaises(ValueError):
                endpoint(ip, port)

    def test_phone_address_ignores_vpn(self):
        self.link.run.return_value = "1: tun0 inet 10.1.1.3/32\n2: wlan0 inet 192.168.1.8/24"
        self.assertEqual(self.link.wifi_ip("usb"), "192.168.1.8")

    def trusted(self):
        self.link.profile = dict(usb=self.link.digest("usb"), network="wifi",
                                 identity=self.link.digest("phone"), port=5555)
        self.link.identify = Mock(return_value="phone")
        self.link.network = Mock(return_value="wifi")
        self.link.wifi_ip = Mock(return_value="192.168.1.8")

    def test_usb_lan_usb(self):
        self.trusted()
        both = {"usb": "device", DEST: "device"}
        self.link.devices = Mock(side_effect=[both, {DEST: "device"}, both])
        self.assertEqual(self.link.poll(None), "usb")
        self.assertTrue(self.link.dual)
        self.assertEqual(self.link.poll("usb"), DEST)
        self.assertFalse(self.link.dual)
        self.assertEqual(self.link.poll(DEST), "usb")
        self.assertTrue(self.link.dual)

    def test_new_network_never_enables_tcp(self):
        self.trusted()
        self.link.network.return_value = "different"
        self.link.devices = Mock(return_value={"usb": "device"})
        self.assertEqual(self.link.poll(None), "usb")
        self.assertFalse(self.link.dual)
        self.link.run.assert_not_called()

    def test_unrelated_lan_phone_not_ready(self):
        self.trusted()
        self.link.devices = Mock(return_value={"usb": "device", DEST: "device"})
        self.link.identify.side_effect = ["phone", "other"]
        self.assertEqual(self.link.poll(None), "usb")
        self.assertFalse(self.link.dual)
        self.assertIsNone(self.link.target)

    def test_auto_setup_and_forget(self):
        self.trusted()
        self.link.devices = Mock(side_effect=[{"usb": "device"}, {"usb": "device", DEST: "device"}])
        self.link.enable = Mock(return_value=DEST)
        self.assertEqual(self.link.poll(None), "usb")
        self.link.enable.assert_called_once_with("usb", "192.168.1.8", 5555)
        self.link.forget()
        self.assertFalse(self.link.profile)
        self.assertFalse(self.link.dual)

    def test_no_implicit_choice(self):
        self.link.run.return_value = f"usb device model:Phone\n{DEST} device\nother offline"
        with self.assertRaises(AdbError):
            self.link.poll(None)
        self.assertEqual(self.link.poll(DEST), DEST)

    @patch("device_link.time.sleep")
    def test_handover_and_restore(self, sleep):
        self.link.devices = Mock(return_value={"usb": "device", DEST: "device"})
        self.link.identify = Mock(return_value="same-phone")
        self.assertEqual(self.link.enable("usb", "192.168.1.8", 5555), DEST)
        self.link.run.assert_any_call("-s", "usb", "tcpip", "5555")
        self.assertEqual(self.link.poll("usb"), DEST)
        self.link.restore(DEST)
        self.link.run.assert_called_with("-s", DEST, "usb")
        self.assertIsNone(self.link.target)

    @patch("device_link.time.sleep")
    def test_wrong_phone_rolls_back(self, sleep):
        self.link.devices = Mock(return_value={DEST: "device"})
        self.link.identify = Mock(side_effect=["mine", "other"])
        with self.assertRaises(AdbError):
            self.link.enable("usb", "192.168.1.8", 5555)
        self.link.run.assert_any_call("disconnect", DEST)
        self.link.run.assert_called_with("-s", "usb", "usb")
        self.assertIsNone(self.link.target)

    def test_usb_disconnect_never_switches_to_another_phone(self):
        self.link.run.side_effect = ["usb device", "other device", "usb device"]
        self.assertEqual(self.link.poll(None), "usb")
        with self.assertRaises(AdbError):
            self.link.poll("usb")
        self.assertEqual(self.link.poll(None), "usb")

    def test_reconnect_only_to_selected_device(self):
        self.link.target, self.link.identity = DEST, "my-phone"
        self.link.devices = Mock(side_effect=[{"other": "device"}, {DEST: "device"}])
        self.link.identify = Mock(return_value="my-phone")
        self.assertEqual(self.link.poll(None), DEST)
        self.link.run.assert_called_once_with("connect", DEST)
