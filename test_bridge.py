"""
test_bridge.py — 命令行自测 adb_bridge。

插好手机、USB 调试打开后跑：
    python test_bridge.py
"""

from adb_bridge import AdbBridge, AdbError


def hr(title: str):
    print()
    print("=" * 8, title, "=" * 8)


def main():
    b = AdbBridge()

    hr("device check")
    try:
        serial = b.check_device()
        print("device:", serial)
    except AdbError as e:
        print("FAIL:", e)
        return

    hr("root check")
    if b.check_su():
        print("root OK (uid=0)")
    else:
        print("WARN: su 不可用，下面列 /data 可能失败")

    hr("list / (前 15 项)")
    try:
        for e in b.list_dir("/")[:15]:
            kind = "d" if e.is_dir else ("l" if e.is_symlink else "-")
            tgt = f" -> {e.target}" if e.target else ""
            print(f"  {kind} {e.name:<28} {e.owner}:{e.group:<10} {e.size:>10}{tgt}")
    except Exception as e:
        print("FAIL:", e)

    hr("list /data (前 15 项)")
    try:
        for e in b.list_dir("/data")[:15]:
            kind = "d" if e.is_dir else "-"
            print(f"  {kind} {e.name:<28} {e.owner}:{e.group}")
    except Exception as e:
        print("FAIL:", e)

    hr("read /proc/version")
    try:
        print(b.read_file("/proc/version").strip())
    except Exception as e:
        print("FAIL:", e)

    hr("write+read roundtrip (写到 /data/local/tmp)")
    test_path = "/data/local/tmp/.bridge_test.txt"
    content = "hello from adb_bridge\n中文写入测试\nline3\n"
    try:
        print(b.write_file(test_path, content))
        back = b.read_file(test_path)
        print("read back:", repr(back))
        ok = back == content
        print("MATCH" if ok else "MISMATCH")
        b.delete(test_path)
        print("cleanup done")
    except Exception as e:
        print("FAIL:", e)

    hr("exec_shell 测试")
    try:
        print("whoami ->", b.exec_shell("whoami").strip())
        print("uname -a ->", b.exec_shell("uname -a").strip())
    except Exception as e:
        print("FAIL:", e)


if __name__ == "__main__":
    main()
