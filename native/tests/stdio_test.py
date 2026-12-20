"""Run the standalone server against the isolated CMake adb fixture."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

exe, mock = map(Path, sys.argv[1:])
assert mock.is_file() and mock.stem == "adb"
env = dict(os.environ, PATH=str(mock.resolve().parent) + os.pathsep + os.environ["PATH"])
env.pop("ANDROID_SERIAL", None)
env.pop("DNY_MOCK_MULTI", None)


def request(method, **params):
    return {"jsonrpc": "2.0", "id": 1, "method": method, "params": params}


def run(messages, *options):
    data = "".join(json.dumps(msg) + "\n" for msg in messages)
    proc = subprocess.run([exe, *options], env=env, input=data, encoding="utf8",
                          stdout=subprocess.PIPE, check=True, timeout=15)
    return [json.loads(line) for line in proc.stdout.splitlines()]


info = request("tools/call", name="device_info")
with tempfile.TemporaryDirectory() as tmp:
    env.update(LOCALAPPDATA=tmp, XDG_CONFIG_HOME=tmp, HOME=tmp)
    path = Path(tmp) / "test.txt"
    path.write_text("local")
    nested = Path(tmp) / "sub"
    nested.mkdir()
    (nested / "test.txt").write_text("nested")
    batch = dict(remote_dir="/sdcard", local_paths=[str(path), str(nested)])
    rows = run([request("initialize", protocolVersion="2025-06-18"),
                {"jsonrpc": "2.0", "method": "notifications/initialized"},
                request("tools/list"), info,
                request("tools/call", name="upload_files", arguments=batch),
                request("tools/call", name="upload_files", arguments=dict(batch, overwrite=True)),
                request("tools/call", name="ui_panels"), request("ping")])
    base = Path(tmp) / ("Library/Application Support/DnyManager" if sys.platform=="darwin" else "DnyManager")
    policy = base/"mcp-disabled.json"
    policy.write_text('["device_info"]')
    deny = run([request("tools/list"), info])
    assert not any(t["name"]=="device_info" for t in deny[0]["result"]["tools"])
    assert deny[1]["result"]["isError"]
    logs=" ".join(p.read_text() for p in (base/"mcp-log").glob("*.log"))
    assert "device_info  denied" in logs and "upload_files  ok" in logs and "test.txt" not in logs
    mode=base/"mcp-mode.json"
    mode.write_text("1")
    policy.write_text("[]")
    checks=run([request("tools/list"),request("tools/call", name="delete_path", arguments={"path":"/tmp/test"}),info])
    allowed={t["name"] for t in checks[0]["result"]["tools"]}
    assert "read_file" in allowed and not allowed & {"delete_path","write_file","upload","dumpsys","download"}
    assert checks[1]["result"]["isError"] and not checks[2]["result"]["isError"]
    mode.write_text("0")
    policy.write_text("broken")
    assert not run([request("tools/list")])[0]["result"]["tools"]
    policy.write_text("[]")
    assert len(rows) == 7
    assert rows[0]["result"]["protocolVersion"] == "2025-06-18"
    names = {t["name"] for t in rows[1]["result"]["tools"]}
    assert "screenshot" in names and not any(n.startswith("ui_") for n in names)
    assert "ci-phone" in rows[2]["result"]["content"][0]["text"]
    assert rows[3]["result"]["isError"] and not rows[4]["result"]["isError"], rows[3:5]
    assert rows[5]["result"]["isError"] and rows[6]["result"] == {}
    env["DNY_MOCK_MULTI"] = "1"
    assert run([info])[0]["result"]["isError"]
    assert not run([info], "--serial", "ci-phone")[0]["result"]["isError"]
print(f"stdio passed: {len(names)} device tools")
