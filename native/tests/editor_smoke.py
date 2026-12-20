"""Exercise a packaged Lite XL with a disposable profile and no ADB access."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def main(bundle, binary=False):
    exe = bundle / {"win32": "lite-xl.exe", "darwin": "launcher"}.get(sys.platform, "lite-xl")
    with tempfile.TemporaryDirectory(prefix="Dny editor ") as tmp:
        root = Path(tmp).resolve()
        profile = root / "profile"
        plugins = profile / "plugins"
        plugins.mkdir(parents=True)
        work = root / "work"
        work.mkdir()
        doc = work / "document.txt"
        if binary:
            doc = work / "document.dnyhex"
            doc.write_bytes(b"00 01 FF")
            (profile / "hex").write_text("1")
        else:
            doc.write_bytes("中文\r\nline".encode())
        (profile / "appearance").write_text("en 1 110 80 172 32 29 38 210 210 210")
        (profile / "target").write_text("ci-phone /sdcard/test.txt")
        shutil.copyfile(bundle / "dny.lua", plugins / "dny.lua")
        with (plugins / "dny.lua").open("a", encoding="utf-8") as f:
            f.write("""
system.window_has_focus = function() return true end
core.add_thread(function()
  coroutine.yield(0.2)
  local doc = assert(core.active_view.doc)
  assert(bound(doc))
  assert(style.background[1] < 40)
  if hex then
    doc:remove(1,1,1,3)
    doc:insert(1,1,"AB")
  else
    doc:insert(1,1,"test ")
  end
  require("core.command").perform("doc:save")
  while acknowledged < 1 do coroutine.yield(0.1) end
  assert(state:find("Saved to phone"))
  write(dir.."passed","1")
  core.quit(true)
end)
""")
        env = dict(os.environ, LITE_USERDIR=str(profile))
        env.pop("LITE_XL_RUNTIME", None)
        args = [str(exe.resolve(strict=True)), str(doc)]
        with subprocess.Popen(args, cwd=work, env=env, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)) as proc:
            try:
                deadline = time.monotonic() + 25
                while not (root / "save-1").exists():
                    if proc.poll() is not None or time.monotonic() >= deadline:
                        raise RuntimeError("No Lite XL save request")
                    time.sleep(.1)
                expected = b"AB 01 FF" if binary else "test 中文\r\nline".encode()
                assert doc.read_bytes() == (root / "save-1").read_bytes() == expected
                (root / "response").write_bytes(b"ok")
                (root / "response").rename(root / "ack-1")
                assert proc.wait(timeout=10) == 0 and (root / "passed").exists()
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
    print("Packaged editor opened, saved and received confirmation")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
    main(Path(sys.argv[1]).resolve(),True)
