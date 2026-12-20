"""Exercise native MCP lifecycle and Streamable HTTP with the CMake mock adb."""
import asyncio
import base64
import struct
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from mcp import ClientSession
from mcp.client.streamable_http import streamable_http_client


async def check(base):
    async with streamable_http_client("http://127.0.0.1:8744/mcp") as streams:
        async with ClientSession(*streams[:2]) as client:
            await client.initialize()
            names = {t.name for t in (await client.list_tools()).tools}
            assert {"device_info", "list_dir", "read_file", "write_file"} <= names
            assert {"ui_panels", "ui_select", "ui_navigate", "ui_refresh", "ui_memory"} <= names
            for options in ({"scale": 0.5, "max_width": 8}, {"max_width": 4}):
                result = await client.call_tool("screenshot", options)
                assert result.content[0].type == "image", result
                png = base64.b64decode(result.content[0].data)
                assert struct.unpack(">II", png[16:24]) == (4, 2)
            async def call(tool, args):
                result = await client.call_tool(tool, args)
                assert not result.model_dump(by_alias=True).get('isError'), result
                return result.content[0].text
            await call("ui_select", {"panel": "left", "names": ["notes.txt"]})
            assert json.loads(await call("ui_panels", {}))["left"]["selected"] == ["notes.txt"]
            await call("ui_bookmark_add", {"path": "/sdcard", "note": "test"})
            assert json.loads(await call("ui_bookmarks", {}))[0]["note"] == "test"
            assert await call("ui_theme", {"theme":"dark"}) == "dark"
            assert await call("read_file", {"path":"/sdcard/notes.txt"}) == "hello"
            assert (await client.call_tool("ui_navigate", {"panel":"invalid","path":"/"})).model_dump(by_alias=True)["isError"]
            await call("ui_navigate", {"panel":"right","path":"/data/local/tmp"})
            assert json.loads(await call("ui_panels", {}))["right"]["path"] == "/data/local/tmp"
            info = await client.call_tool("device_info", {})
            assert "ci-phone" in info.content[0].text and "root=yes" in info.content[0].text
            listing = await client.call_tool("list_dir", {"path": "/data/local/tmp"})
            assert json.loads(listing.content[0].text)["entries"][0]["name"] == "notes.txt"
            policy = base/"mcp-disabled.json"
            policy.write_text('["device_info","ui_panels"]')
            assert not {"device_info","ui_panels"} & {t.name for t in (await client.list_tools()).tools}
            for name in ("ui_panels", "device_info"):
                assert (await client.call_tool(name, {})).model_dump(by_alias=True)["isError"]
            policy.write_text('[]')
            assert "ci-phone" in await call("device_info", {})
            mode=base/"mcp-mode.json"
            mode.write_text("1")
            assert not {"ui_run_file","delete_path","write_file"} & {t.name for t in (await client.list_tools()).tools}
            assert (await client.call_tool("ui_theme",{"theme":"light"})).model_dump(by_alias=True)["isError"]
            mode.write_text("2")
            for decision in ["deny","allow"]:
                task=asyncio.create_task(client.call_tool("ui_theme",{"theme":"light"}))
                for _ in range(60):
                    pending=list((base/"approvals").glob("*.ask"))
                    if pending: break
                    await asyncio.sleep(0.05)
                assert pending and "ui_theme" in pending[0].read_text()
                pending[0].with_suffix(".reply").write_text(decision)
                assert bool((await task).model_dump(by_alias=True)["isError"])==(decision=="deny")
            mode.write_text("0")
            log = " ".join(f.read_text() for f in (base/"mcp-log").glob("*.log"))
            assert "HTTP  ui_panels  denied" in log and "notes.txt" not in log
            print(f"MCP passed: {len(names)} tools, device_info, list_dir")


if __name__ == "__main__":
    exe, mock = map(Path, sys.argv[1:])
    assert mock.is_file()
    os.environ["NO_PROXY"] = os.environ["no_proxy"] = "127.0.0.1,localhost"
    env = dict(os.environ, DNY_EXPECT_FIXTURE="1", PATH=str(mock.resolve().parent) + os.pathsep + os.environ["PATH"])
    temp = tempfile.TemporaryDirectory()
    env.update(LOCALAPPDATA=temp.name, HOME=temp.name, XDG_CONFIG_HOME=temp.name)
    base = Path(temp.name)/("Library/Application Support/DnyManager" if sys.platform=="darwin" else "DnyManager")
    with subprocess.Popen([exe, "--mcp-test"], env=env, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, text=True) as app:
        try:
            assert app.stdout.readline().strip() == "READY"
            asyncio.run(asyncio.wait_for(check(base), 15))
        finally:
            app.communicate("\n", timeout=12)
        assert app.returncode == 0
