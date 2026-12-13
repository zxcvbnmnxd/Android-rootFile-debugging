"""
mcp_server.py — 把 adb_bridge 暴露给 AI 模型用的 MCP server。

用法：
    python mcp_server.py                  # stdio 模式，给 Claude Desktop / Cursor 用
    python mcp_server.py --unsafe        # 额外开启 exec_shell（危险，root shell）
    python mcp_server.py --config        # 打印要粘贴到客户端的 JSON 配置
    python mcp_server.py --transport http://127.0.0.1:8744   # Streamable HTTP 模式

stdio 是默认：客户端自己拉起本进程，通过 stdin/stdout 说话。
注意：stdio 模式下绝对不能往 stdout 打日志，否则会污染 JSON-RPC 通道。
"""

from __future__ import annotations

import argparse
import base64
import json
import os
import shutil
import sys
import tempfile
import time
import traceback
from urllib.parse import urlparse

from mcp.server.mcpserver import MCPServer

from adb_bridge import AdbBridge, AdbError

mcp = MCPServer("android-root-browser", log_level="ERROR")
bridge = AdbBridge()
UNSAFE_ENABLED = False


# ---------- 工具 ----------

@mcp.tool()
def device_info() -> str:
    """检查 adb 连接和 root 状态。任何操作前先调用一次确认设备在线。"""
    try:
        serial = bridge.check_device()
    except AdbError as e:
        return f"NO DEVICE: {e}"
    root = bridge.check_su()
    return f"device={serial}, root={'yes' if root else 'NO — 无法访问 /data 等受限目录'}"


@mcp.tool(annotations={"readOnlyHint": True})
def list_dir(path: str, limit: int = 200, offset: int = 0) -> str:
    """列出手机上某个目录的内容（root）。

    Args:
        path: 绝对路径，如 /data、/proc、/sdcard、/data/data/com.android.settings
        limit: 最多返回多少条，防止 /data/app 这种大目录爆 context
        offset: 跳过前多少条（配合 limit 翻页，大目录必备）

    返回一个 JSON 对象（单个文本块，方便客户端 json.loads）：
        {"path","total","offset","limit","entries":[{"name","type","size","owner","mode","mtime"}...]}
    """
    entries = bridge.list_dir(path)
    entries.sort(key=lambda e: (not e.is_dir, e.name))
    off, lim = max(0, int(offset)), max(1, int(limit))
    page = entries[off:off + lim]
    out = []
    for e in page:
        item = {
            "name": e.name,
            "type": "dir" if e.is_dir else ("symlink" if e.is_symlink else "file"),
            "size": e.size,
            "owner": f"{e.owner}:{e.group}",
            "mode": e.mode,
            "mtime": e.mtime,
        }
        if e.target:
            item["target"] = e.target
        out.append(item)
    return json.dumps({
        "path": path,
        "total": len(entries),
        "offset": off,
        "limit": lim,
        "returned": len(out),
        "has_more": off + len(out) < len(entries),
        "entries": out,
    }, ensure_ascii=False)


@mcp.tool()
def read_file(path: str, max_bytes: int = 500_000) -> str:
    """读取手机上的文本文件。

    Args:
        path: 绝对路径
        max_bytes: 最大读取字节数，默认 500KB，防止大文件撑爆 context

    注意：
        - /proc、/sys 下的文件是实时生成的伪文件，每次读内容可能不同
        - 二进制文件会返回占位提示，不会把二进制内容塞给你
    """
    try:
        return bridge.read_file(path, max_bytes=max_bytes)
    except Exception as e:
        return f"READ FAILED: {e}"


@mcp.tool()
def write_file(path: str, content: str) -> str:
    """把文本内容直接写到手机上的指定绝对路径。

    Args:
        path: 目标绝对路径，如 /data/local/tmp/test.txt
        content: 要写入的完整文本（覆盖写）

    本工具不在设备上留临时文件，写完自动按父目录的属主和 SELinux 上下文修正。
    你（调用方）必须自己决定写哪里——本函数不会替你选目录。
    """
    if not path.startswith("/"):
        return f"REFUSED: path 必须是绝对路径（以 / 开头），收到: {path}"
    try:
        return bridge.write_file(path, content)
    except Exception as e:
        return f"WRITE FAILED: {e}"


@mcp.tool()
def mkdir(path: str) -> str:
    """在手机上创建目录（递归 mkdir -p）。"""
    if not path.startswith("/"):
        return "REFUSED: path 必须是绝对路径"
    try:
        bridge.mkdir(path)
        return f"mkdir ok: {path}"
    except Exception as e:
        return f"MKDIR FAILED: {e}"


@mcp.tool()
def delete_path(path: str, recursive: bool = False) -> str:
    """删除手机上的文件或目录。

    Args:
        path: 绝对路径
        recursive: 是否递归删除目录。删 /data 这种大目录时务必确认。
    """
    if not path.startswith("/"):
        return "REFUSED: path 必须是绝对路径"
    if path in ("/", "/data", "/system", "/proc", "/dev", "/sdcard"):
        return f"REFUSED: 拒绝删除关键根目录 {path}"
    try:
        bridge.delete(path, recursive=recursive)
        return f"deleted: {path}"
    except Exception as e:
        return f"DELETE FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def find_files(root: str, name_glob: str, max_results: int = 200, offset: int = 0) -> str:
    """在手机上按文件名通配符查找文件。

    Args:
        root: 搜索起始目录
        name_glob: 如 "*.apk"、"*.db"、"*shared_prefs*"
        max_results: 最多返回多少条
        offset: 跳过前多少条（翻页）

    返回 JSON：{"root","pattern","total","offset","matches":[...]}
    """
    try:
        skip = max(0, int(offset))
        take = max(1, int(max_results))
        # 多取一条用来看还有没有更多
        out = bridge.exec_shell(
            f"find {_q(root)} -name {_q(name_glob)} 2>/dev/null | head -n {skip + take + 1}",
            timeout=60,
        )
        all_lines = [l for l in out.splitlines() if l.strip()]
        page = all_lines[skip:skip + take]
        return json.dumps({
            "root": root, "pattern": name_glob,
            "offset": skip, "returned": len(page),
            "has_more": len(all_lines) > skip + take,
            "matches": page,
        }, ensure_ascii=False)
    except Exception as e:
        return json.dumps({"error": f"FIND FAILED: {e}"}, ensure_ascii=False)


# ---------- 批次 1：文件管理补全 ----------

def _sh(cmd: str, timeout: int = 60) -> str:
    """跑 root shell 并把失败变成可读的返回值（工具里到处要用）。"""
    return bridge.exec_shell(cmd, timeout=timeout)


def _q(p: str) -> str:
    """把任意字符串（路径、通配符、正则…）安全塞进 shell 命令。

    **不能只做 json 转义**：Windows 上 adb.exe 收到的 argv 会被按本地编码转换，
    带中文的参数到手机就变成乱码 —— 实测 `stat` 中文路径直接失败、`adb push` 中文文件名失败。
    所以统一走 base64：命令行里只出现 ASCII，到手机上再 `base64 -d` 还原。
    """
    b = base64.b64encode(str(p).encode("utf-8")).decode("ascii")
    return f'"$(echo {b} | base64 -d)"'


def _stat_fields(path: str) -> dict:
    """stat 一次拿全：权限/属主/大小/时间/类型/软链目标/inode。"""
    out = _sh("stat -c '%A|%a|%U|%G|%s|%y|%F|%i|%n' " + _q(path), timeout=20).strip()
    if not out or "|" not in out:
        raise AdbError(f"stat 无输出（路径不存在？）: {path}")
    p = out.split("|")
    while len(p) < 9:
        p.append("")
    info = {
        "path": path,
        "mode": p[0], "mode_octal": p[1],
        "owner": p[2], "group": p[3],
        "size": int(p[4]) if p[4].isdigit() else p[4],
        "mtime": p[5], "type": p[6], "inode": p[7],
        "is_dir": p[6].strip() == "directory",
    }
    # 软链：再问一次目标
    if p[6].strip() == "symbolic link":
        tgt = _sh("readlink " + _q(path), timeout=10).strip()
        if tgt:
            info["target"] = tgt
    return info


@mcp.tool(annotations={"readOnlyHint": True})
def file_info(path: str) -> dict:
    """查看文件/目录的详细属性（权限、属主、大小、时间、类型、软链目标、inode）。

    Args:
        path: 绝对路径，如 /data/local/tmp/x.txt
    """
    try:
        return _stat_fields(path)
    except Exception as e:
        return {"error": f"STAT FAILED: {e}", "path": path}


@mcp.tool(annotations={"readOnlyHint": True})
def exists(path: str) -> dict:
    """轻量预检：路径在不在、是文件还是目录、多大。比 list_dir 便宜得多。"""
    try:
        info = _stat_fields(path)
        return {"exists": True, "type": info["type"], "size": info["size"],
                "mode": info["mode"], "owner": f"{info['owner']}:{info['group']}",
                "mtime": info["mtime"]}
    except Exception:
        return {"exists": False, "path": path}


@mcp.tool(annotations={"destructiveHint": True, "idempotentHint": True})
def rename(path: str, new_name: str) -> str:
    """同目录改名（只改文件名，不能带 /）。

    Args:
        path: 原绝对路径
        new_name: 新文件名（纯文件名，如 "a.txt"）
    """
    if not path.startswith("/") or not new_name or "/" in new_name:
        return "REFUSED: path 要绝对路径，new_name 要纯文件名（不含 /）"
    parent = path.rsplit("/", 1)[0] or "/"
    dst = parent.rstrip("/") + "/" + new_name
    try:
        _sh("mv " + _q(path) + " " + _q(dst), timeout=60)
        return f"renamed: {path} -> {dst}"
    except Exception as e:
        return f"RENAME FAILED: {e}"


@mcp.tool(annotations={"destructiveHint": True})
def move(src: str, dst: str) -> str:
    """移动文件/目录（可跨目录；dst 是已存在目录时会移进去）。"""
    if not src.startswith("/") or not dst.startswith("/"):
        return "REFUSED: 都要绝对路径"
    if src in ("/", "/data", "/system", "/sdcard"):
        return f"REFUSED: 拒绝移动关键根目录 {src}"
    try:
        _sh("mv " + _q(src) + " " + _q(dst), timeout=120)
        return f"moved: {src} -> {dst}"
    except Exception as e:
        return f"MOVE FAILED: {e}"


@mcp.tool()
def copy(src: str, dst: str) -> str:
    """复制文件或目录（`cp -a`，保留权限/时间/SELinux 上下文）。

    Args:
        src: 源绝对路径
        dst: 目标路径（已存在目录则复制进去）
    """
    if not src.startswith("/") or not dst.startswith("/"):
        return "REFUSED: 都要绝对路径"
    try:
        # su -c 里再套一层 su，保证 root 身份下 cp（SELinux 上下文由 cp -a 带过去）
        _sh("cp -a " + _q(src) + " " + _q(dst), timeout=300)
        return f"copied: {src} -> {dst}"
    except Exception as e:
        return f"COPY FAILED: {e}"


@mcp.tool(annotations={"destructiveHint": True})
def chmod(path: str, mode: str) -> str:
    """修改权限。支持八进制（755）和符号式（u+x、go-w）。

    Args:
        path: 绝对路径
        mode: 如 "755"、"644"、"u+x"、"a+r"
    """
    if not path.startswith("/"):
        return "REFUSED: path 要绝对路径"
    m = mode.strip()
    ok = (m.isdigit() and len(m) in (3, 4)) or all(c in "rwxXstugo+-=" for c in m)
    if not ok:
        return f"REFUSED: 不认识的权限写法 {mode!r}（用 755 或 u+x 这类）"
    try:
        _sh("chmod " + m + " " + _q(path), timeout=30)
        return f"chmod {m} ok: {path} -> {_stat_fields(path)['mode']}"
    except Exception as e:
        return f"CHMOD FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True, "idempotentHint": True})
def hash_file(path: str, algo: str = "sha256") -> str:
    """算文件哈希（校验传输是否完整）。

    Args:
        path: 绝对路径
        algo: md5 / sha1 / sha256 / sha512
    """
    if algo not in ("md5", "sha1", "sha256", "sha512"):
        return f"REFUSED: 不支持的算法 {algo!r}"
    try:
        out = _sh(f"{algo}sum " + _q(path), timeout=120).strip()
        return out or f"HASH FAILED: 无输出 {path}"
    except Exception as e:
        return f"HASH FAILED: {e}"


@mcp.tool()
def symlink(target: str, link_path: str) -> str:
    """创建软链接（ln -s target link_path）。"""
    if not link_path.startswith("/"):
        return "REFUSED: link_path 要绝对路径"
    try:
        _sh("ln -sfn " + _q(target) + " " + _q(link_path), timeout=30)
        return f"symlink ok: {link_path} -> {target}"
    except Exception as e:
        return f"SYMLINK FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True, "idempotentHint": True})
def du(path: str) -> str:
    """目录/文件占用空间（du -sh，会递归统计）。"""
    try:
        return _sh("du -sh " + _q(path) + " 2>/dev/null", timeout=300).strip() or "no output"
    except Exception as e:
        return f"DU FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def tree(path: str, depth: int = 2, limit: int = 300, offset: int = 0) -> str:
    """浅层目录树，一次看清结构（比反复 list_dir 省事）。

    Args:
        path: 起始绝对路径
        depth: 展开层数（1~5）
        limit: 最多输出多少行
        offset: 跳过前多少行（翻页）
    """
    depth = max(1, min(5, int(depth)))
    skip, take = max(0, int(offset)), max(1, int(limit))
    try:
        out = _sh(
            "find " + _q(path) + f" -maxdepth {depth} -printf '%y %p\\n' 2>/dev/null"
            f" | tail -n +{skip + 1} | head -n {take}",
            timeout=120,
        )
        return out or "(无内容)"
    except Exception as e:
        return f"TREE FAILED: {e}"


@mcp.tool()
def archive(paths: list[str], out_path: str) -> str:
    """打包。按 out_path 扩展名选格式：.tar / .tar.gz|.tgz / .zip（需手机上有 zip）。

    Args:
        paths: 要打包的绝对路径列表
        out_path: 输出压缩包绝对路径
    """
    if not paths or not out_path.startswith("/"):
        return "REFUSED: 需要非空 paths 和绝对 out_path"
    low = out_path.lower()
    # 进 / 再用相对路径，避免 tar 报"从 / 开头"的警告
    srcs = " ".join(_q(p.lstrip("/")) for p in paths)
    try:
        if low.endswith((".tar.gz", ".tgz")):
            _sh("cd / && tar -czf " + _q(out_path) + " " + srcs, timeout=900)
        elif low.endswith(".tar"):
            _sh("cd / && tar -cf " + _q(out_path) + " " + srcs, timeout=900)
        elif low.endswith(".zip"):
            have = _sh("command -v zip || echo NO", timeout=10).strip()
            if have == "NO":
                return "ZIP FAILED: 手机上没装 zip（改用 .tar.gz）"
            _sh("cd / && zip -r " + _q(out_path) + " " + srcs, timeout=900)
        else:
            return "REFUSED: 只支持 .tar / .tar.gz / .tgz / .zip"
        size = _stat_fields(out_path)["size"]
        return f"archived -> {out_path} ({size} bytes)"
    except Exception as e:
        return f"ARCHIVE FAILED: {e}"


@mcp.tool()
def extract(archive_path: str, dest_dir: str) -> str:
    """解包（.tar / .tar.gz / .tgz / .zip）到 dest_dir（自动创建）。"""
    if not archive_path.startswith("/") or not dest_dir.startswith("/"):
        return "REFUSED: 都要绝对路径"
    low = archive_path.lower()
    try:
        _sh("mkdir -p " + _q(dest_dir), timeout=30)
        if low.endswith((".tar.gz", ".tgz")):
            _sh(f"tar -xzf {_q(archive_path)} -C {_q(dest_dir)}", timeout=900)
        elif low.endswith(".tar"):
            _sh(f"tar -xf {_q(archive_path)} -C {_q(dest_dir)}", timeout=900)
        elif low.endswith(".zip"):
            _sh("unzip -o " + _q(archive_path) + " -d " + _q(dest_dir), timeout=900)
        else:
            return "REFUSED: 只支持 .tar / .tar.gz / .tgz / .zip"
        return f"extracted -> {dest_dir}"
    except Exception as e:
        return f"EXTRACT FAILED: {e}"


# ---------- 批次 2：传输 ----------

@mcp.tool()
def download(remote: str, local_path: str) -> str:
    """把手机上的文件/目录拉到电脑（走 adb pull，不经 JSON）。

    先写 `<local_path>.part`，成功后再原子改名 —— 中途失败不会留下半截文件冒充完整文件。

    Args:
        remote: 手机上的绝对路径
        local_path: 本机目标路径（文件或目录）
    """
    import shutil
    import subprocess
    import tempfile
    if not remote.startswith("/"):
        return "REFUSED: remote 要绝对路径（手机上）"
    part = local_path + ".part"
    try:
        if os.path.isdir(part):
            shutil.rmtree(part, ignore_errors=True)
        elif os.path.exists(part):
            os.remove(part)
        cmd = bridge._base() + ["pull", remote, part]
        r = subprocess.run(cmd, capture_output=True,
                           creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        if r.returncode != 0:
            err = r.stderr.decode("utf-8", "replace").strip()
            shutil.rmtree(part, ignore_errors=True) if os.path.isdir(part) else None
            if os.path.exists(part):
                os.remove(part)
            return f"PULL FAILED: {err or r.returncode}"
        if os.path.isdir(local_path):
            shutil.rmtree(local_path, ignore_errors=True)
        elif os.path.exists(local_path):
            os.remove(local_path)
        os.replace(part, local_path)
        size = os.path.getsize(local_path) if os.path.isfile(local_path) else "dir"
        return f"downloaded: {remote} -> {local_path} ({size})"
    except Exception as e:
        return f"DOWNLOAD FAILED: {e}"


@mcp.tool()
def upload(local_path: str, remote_dir: str) -> str:
    """把电脑上的**一个**文件/目录推到手机（多个请用 upload_files，能一次传一批）。

    Args:
        local_path: 本机完整路径
        remote_dir: 手机上目标目录（不存在会自动建）
    """
    r = json.loads(upload_files(remote_dir, [local_path]))
    if r.get("pushed"):
        it = r["pushed"][0]
        return f"uploaded: {it['local']} -> {remote_dir.rstrip('/')}/{it['name']} ({it['bytes']} bytes)"
    return "UPLOAD FAILED: " + json.dumps(r.get("skipped") or r.get("error"), ensure_ascii=False)


@mcp.tool(annotations={"readOnlyHint": True})
def read_bytes_b64(path: str, max_bytes: int = 2_000_000) -> str:
    """把文件按原始字节读出来（base64），二进制安全。

    Args:
        path: 绝对路径
        max_bytes: 上限，默认 2MB（base64 后约 2.7MB 文本）
    """
    import base64
    try:
        data = bridge.read_bytes(path, max_bytes=max_bytes)
        return base64.b64encode(data).decode("ascii")
    except Exception as e:
        return f"READ FAILED: {e}"


def _mv_as_unicode(src: str, target: str) -> str:
    """把 staging 里的东西搬成 `target`（路径里可能有中文等非 ASCII 字符）。

    做法：命令行**全程只用 ASCII** —— 目标路径和它的父目录都先 base64，
    到手机上 `base64 -d` 解出来再用。这样绕开"Windows → adb 的 argv 编码坑"
    （实测 `adb push` 传中文文件名会直接失败：failed to copy）。
    """
    tb = base64.b64encode(target.encode("utf-8")).decode("ascii")
    db = base64.b64encode(os.path.dirname(target).encode("utf-8")).decode("ascii")
    cmd = (f't=$(echo {tb} | base64 -d) && mkdir -p "$(echo {db} | base64 -d)" '
           f'&& rm -rf "$t" && mv {json.dumps(src)} "$t" && echo MOVED_OK')
    return bridge.exec_shell(cmd, timeout=1800)


@mcp.tool()
def upload_files(remote_dir: str, local_paths: list[str], overwrite: bool = True) -> str:
    """【批量】把电脑上的多个文件/目录一次推到手机同一个目录里。

    参数形态就是这个意思：
        remote_dir   = "/data/local/tmp"                手机上的目标目录（不存在会建）
        local_paths  = ["C:\\\\a\\\\1.txt", "D:\\\\b\\\\2.png"]   电脑文件**完整路径**列表

    Args:
        remote_dir: 手机上的目标目录（绝对路径）
        local_paths: 电脑上的完整路径列表（文件或目录都行，可来自不同盘/不同目录）
        overwrite: 目标已存在同名项时是否覆盖（False = 跳过并报告）

    做法：先在 /data/local/tmp 建一个 staging 目录（**shell 身份**建，否则 push 写不进去），
    用**一次** adb push 把所有东西推上去（快），再由 root `mv` 搬进目标目录
    （目标目录常是 root 属主，shell 直接 push 写不进去）。
    文件名含中文等非 ASCII 字符时：先在电脑上复制成 ASCII 别名再推，
    到手机上用 base64 解出真名再改名（Windows 版 adb push 传不了中文文件名）。

    返回 JSON：{"remote_dir","pushed":[{"name","local","bytes"}],"skipped":[{"local","reason"}],
                "total_bytes","staging_cleaned","ok"}
    """
    import subprocess
    no_win = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0

    if not remote_dir or not remote_dir.startswith("/"):
        return json.dumps({"ok": False, "error": "REFUSED: remote_dir 必须是绝对路径"}, ensure_ascii=False)
    if not local_paths:
        return json.dumps({"ok": False, "error": "REFUSED: local_paths 不能为空"}, ensure_ascii=False)

    dst_dir = remote_dir.rstrip("/") or "/"
    plan, skipped = [], []
    seen_names = {}
    tmpdir = None
    for i, lp in enumerate(local_paths):
        p = os.path.expanduser(str(lp))
        if not os.path.isabs(p):
            skipped.append({"local": str(lp), "reason": "不是完整路径"})
            continue
        if not os.path.exists(p):
            skipped.append({"local": p, "reason": "本机不存在"})
            continue
        name = os.path.basename(p.rstrip("\\/")) or "item"
        if name in seen_names:
            skipped.append({"local": p, "reason": f"与 {seen_names[name]} 重名（会互相覆盖，先改名）"})
            continue
        if not name.isascii():
            if os.path.isdir(p):
                skipped.append({"local": p,
                                "reason": "目录名含非 ASCII 字符 —— 请先在电脑上改成英文名，或打包成 zip 再推"})
                continue
            tmpdir = tmpdir or tempfile.mkdtemp(prefix="dsh_push_")
            alias = os.path.join(tmpdir, f"dsh_push_{i}")
            try:
                shutil.copy2(p, alias)
            except OSError as e:
                skipped.append({"local": p, "reason": f"做别名副本失败: {e}"})
                continue
            plan.append({"local": p, "name": name, "push": alias, "alias": True})
        else:
            plan.append({"local": p, "name": name, "push": p, "alias": False})
        seen_names[name] = p

    if not plan:
        return json.dumps({"ok": False, "error": "没有可推送的条目", "skipped": skipped},
                          ensure_ascii=False)

    staging = f"/data/local/tmp/.dsh_up_{int(time.time())}"
    result = {"remote_dir": dst_dir, "pushed": [], "skipped": skipped, "total_bytes": 0}
    try:
        bridge.mkdir(dst_dir)
        subprocess.run(bridge._base() + ["shell", "mkdir", "-p", staging],
                       capture_output=True, timeout=60, creationflags=no_win)
        r = subprocess.run(bridge._base() + ["push"] + [it["push"] for it in plan] + [staging],
                           capture_output=True, timeout=3600, creationflags=no_win)
        if r.returncode != 0:
            result["push_note"] = r.stderr.decode("utf-8", "replace").strip()[:160]
            for it in plan:                       # 老版 adb 不支持多源时退化逐个推
                rr = subprocess.run(bridge._base() + ["push", it["push"], staging],
                                    capture_output=True, timeout=1800, creationflags=no_win)
                if rr.returncode != 0:
                    it["failed"] = rr.stderr.decode("utf-8", "replace").strip()[:160]

        listed = bridge.exec_shell(f"ls -1 {json.dumps(staging)} 2>/dev/null", timeout=60)
        staged = {n.strip() for n in listed.splitlines() if n.strip()}
        for it in plan:
            alias_base = os.path.basename(it["push"])
            if it.get("failed") or alias_base not in staged:
                skipped.append({"local": it["local"],
                                "reason": it.get("failed") or "推送后没在 staging 里出现"})
                continue
            target = dst_dir + "/" + it["name"]
            if not overwrite and bridge.exec_shell(f"test -e {json.dumps(target)} && echo YES",
                                                   timeout=30).strip() == "YES":
                skipped.append({"local": it["local"], "reason": "目标已存在（overwrite=False）"})
                continue
            if it["alias"] or not target.isascii():
                _mv_as_unicode(staging + "/" + alias_base, target)
            else:
                bridge.exec_shell(f"rm -rf {json.dumps(target)} && mv "
                                  f"{json.dumps(staging + '/' + alias_base)} "
                                  f"{json.dumps(dst_dir + '/')}", timeout=1800)
            size = 0
            try:
                size = os.path.getsize(it["local"]) if os.path.isfile(it["local"]) else 0
            except OSError:
                pass
            result["pushed"].append({"name": it["name"], "local": it["local"], "bytes": size})
            result["total_bytes"] += size
    except Exception as e:
        result["error"] = f"UPLOAD FAILED: {e}"
    finally:
        try:
            bridge.exec_shell(f"rm -rf {json.dumps(staging)}", timeout=120)
            left = bridge.exec_shell(f"ls {json.dumps(staging)} 2>/dev/null | wc -l", timeout=30).strip()
            result["staging_cleaned"] = (left == "0")
        except Exception:
            result["staging_cleaned"] = False
        if tmpdir:
            shutil.rmtree(tmpdir, ignore_errors=True)
    result["ok"] = bool(result["pushed"]) and not result.get("error")
    return json.dumps(result, ensure_ascii=False)


# ---------- 批次 3：读取增强 ----------

@mcp.tool(annotations={"readOnlyHint": True})
def read_file_range(path: str, offset: int = 0, limit: int = 2000) -> str:
    """按**行**区间读文本（大文件/日志不用整段塞进 context）。

    Args:
        path: 绝对路径
        offset: 从第几行开始（0 起）
        limit: 最多读多少行（默认 2000）
    """
    try:
        out = _sh(f"sed -n '{int(offset)+1},{int(offset)+int(limit)}p' " + _q(path), timeout=60)
        lines = out.splitlines()
        head = f"# {path} 行 {offset}..{offset+len(lines)-1}（本段 {len(lines)} 行）"
        body = "\n".join(f"{offset+i+1}\t{l}" for i, l in enumerate(lines))
        return head + "\n" + body if body else head + "\n(空)"
    except Exception as e:
        return f"READ FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def tail_file(path: str, lines: int = 200) -> str:
    """看文件尾部若干行（日志排查用）。"""
    try:
        return _sh(f"tail -n {max(1, int(lines))} " + _q(path), timeout=60)
    except Exception as e:
        return f"TAIL FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def grep_content(pattern: str, root: str, name_glob: str = "", max_results: int = 200,
                 ignore_case: bool = False, fixed: bool = False) -> str:
    """按**文件内容**搜索（grep -rn），比只按文件名找强得多。

    Args:
        pattern: 要搜的文本/正则
        root: 起始目录
        name_glob: 只搜匹配的文件名，如 "*.xml"、"*.log"（可留空）
        max_results: 最多返回多少行
        ignore_case: 忽略大小写
        fixed: True 表示 pattern 当纯文本（不做正则）
    """
    if not root.startswith("/"):
        return "REFUSED: root 要绝对路径"
    flags = "-rnI"
    if ignore_case:
        flags += "i"
    if fixed:
        flags += "F"
    inc = f" --include={_q(name_glob)}" if name_glob else ""
    try:
        out = _sh(f"grep {flags}{inc} -e {_q(pattern)} {_q(root)} 2>/dev/null | head -n {int(max_results)}",
                  timeout=300)
        return out or "(无匹配)"
    except Exception as e:
        return f"GREP FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def count_lines(path: str) -> str:
    """统计行数/词数/字节数（wc）。"""
    try:
        return _sh("wc " + _q(path), timeout=60).strip()
    except Exception as e:
        return f"WC FAILED: {e}"


# ---------- 批次 4：设备与应用（安全类） ----------

@mcp.tool(annotations={"readOnlyHint": True})
def device_status() -> dict:
    """设备体检：电量/温度/内存/存储/运行时间/型号/Android 版本。只读，很便宜。"""
    out: dict = {}
    try:
        bat = _sh("dumpsys battery", timeout=20)
        for line in bat.splitlines():
            line = line.strip()
            for key, name in (("level:", "battery_percent"), ("temperature:", "battery_temp_c"),
                              ("status:", "battery_status"), ("health:", "battery_health")):
                if line.startswith(key):
                    v = line.split(":", 1)[1].strip()
                    if name == "battery_temp_c" and v.isdigit():
                        v = int(v) / 10
                    out[name] = v
        mem = _sh("cat /proc/meminfo | head -n 5", timeout=20)
        kv = {}
        for line in mem.splitlines():
            p = line.split(":")
            if len(p) == 2:
                kv[p[0].strip()] = p[1].strip()
        if "MemTotal" in kv:
            out["mem_total"] = kv["MemTotal"]
            out["mem_available"] = kv.get("MemAvailable", "?")
        out["storage"] = _sh("df -h /data /storage/emulated 2>/dev/null | tail -n +1", timeout=20).strip()
        out["uptime"] = _sh("cat /proc/uptime", timeout=10).strip().split(" ")[0] + " s"
        out["model"] = _sh("getprop ro.product.model", timeout=10).strip()
        out["android"] = _sh("getprop ro.build.version.release", timeout=10).strip()
        out["sdk"] = _sh("getprop ro.build.version.sdk", timeout=10).strip()
        out["cpu"] = _sh("getprop ro.soc.model 2>/dev/null || getprop ro.board.platform", timeout=10).strip()
    except Exception as e:
        out["error"] = f"STATUS FAILED: {e}"
    return out


@mcp.tool(annotations={"readOnlyHint": True})
def blocks() -> str:
    """分区与挂载状态（df -h + mount 里的真实分区），排查空间/只读挂载用。"""
    try:
        return (_sh("df -h 2>/dev/null", timeout=30)
                + "\n--- mounts (/system,/vendor,/data 等) ---\n"
                + _sh("mount | grep -E ' /(system|vendor|product|data|metadata|sdcard)' ", timeout=30))
    except Exception as e:
        return f"BLOCKS FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def packages(filter: str = "", third_party_only: bool = False, show_path: bool = False) -> str:
    """列出已安装应用。

    Args:
        filter: 只保留包名里含该子串的（如 "tencent"、"browser"）
        third_party_only: 只看第三方（用户装的）
        show_path: 连 apk 路径一起给（pm list packages -f）
    """
    cmd = "pm list packages"
    if third_party_only:
        cmd += " -3"
    if show_path:
        cmd += " -f"
    try:
        out = _sh(cmd, timeout=60)
        lines = [l.strip() for l in out.splitlines() if l.strip()]
        if filter:
            lines = [l for l in lines if filter.lower() in l.lower()]
        lines.sort()
        head = f"# 共 {len(lines)} 个包"
        return head + "\n" + "\n".join(lines[:1000])
    except Exception as e:
        return f"PACKAGES FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def package_info(package: str) -> str:
    """单个应用的详情：版本、apk 路径、uid、安装/更新时间、权限数。"""
    try:
        path = _sh(f"pm path {json.dumps(package)}", timeout=20).strip()
        dump = _sh(f"dumpsys package {json.dumps(package)}", timeout=60)
        keep = []
        for line in dump.splitlines():
            s = line.strip()
            if s.startswith(("versionName=", "versionCode=", "userId=", "codePath=",
                             "firstInstallTime=", "lastUpdateTime=", "dataDir=", "targetSdk=")):
                keep.append(s)
            elif s.startswith("requested permissions:") or s == "granted=true":
                keep.append(s)
        return f"path: {path or '(未安装)'}\n" + "\n".join(keep[:80])
    except Exception as e:
        return f"PKGINFO FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def processes(filter: str = "", sort: str = "rss", top_n: int = 30) -> str:
    """进程列表。

    Args:
        filter: 进程名/包名子串过滤
        sort: rss（内存，默认）或 name
        top_n: 最多返回多少行
    """
    try:
        raw = _sh("ps -A -o PID,RSS,NAME 2>/dev/null || ps -A", timeout=30)
        lines = raw.splitlines()
        if not lines:
            return "(空)"
        header, body = lines[0], lines[1:]
        if filter:
            body = [l for l in body if filter.lower() in l.lower()]
        if sort == "rss":
            def key(l):
                p = l.split()
                return int(p[1]) if len(p) > 1 and p[1].isdigit() else -1
            body = sorted(body, key=key, reverse=True)
        else:
            body = sorted(body)
        body = body[:max(1, int(top_n))]
        return f"# {len(body)} 行（{sort} 排序）\n" + header + "\n" + "\n".join(body)
    except Exception as e:
        return f"PROCESSES FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def net_info() -> str:
    """网络信息：IP、路由、监听端口。"""
    try:
        return ("--- ip addr ---\n" + _sh("ip -o addr 2>/dev/null", timeout=20)
                + "\n--- ip route ---\n" + _sh("ip route 2>/dev/null", timeout=20)
                + "\n--- listen ---\n"
                + (_sh("ss -ltnp 2>/dev/null || netstat -ltnp 2>/dev/null", timeout=30)))
    except Exception as e:
        return f"NET FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def dumpsys(service: str, args: str = "") -> str:
    """直接跑 `dumpsys <service> [args]`，排查窗口/电池/包/网络等系统状态。

    Args:
        service: battery / window / activity / package / connectivity / meminfo ...
        args: 可选的额外参数（如包名）
    """
    try:
        out = _sh(f"dumpsys {json.dumps(service)} {args}".strip(), timeout=120)
        lines = out.splitlines()
        if len(lines) > 800:
            lines = lines[:800] + [f"... (截断，共 {len(out.splitlines())} 行)"]
        return "\n".join(lines)
    except Exception as e:
        return f"DUMPSYS FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def logcat(lines: int = 200, tag: str = "", level: str = "", package: str = "") -> str:
    """抓 logcat（-d 一次性 dump）。

    Args:
        lines: 最多多少行（从尾部取）
        tag: 只留该 tag（-s）
        level: 最低级别 V/D/I/W/E/F
        package: 只看这个应用的日志（自动查它的 pid）
    """
    try:
        cmd = f"logcat -d -t {max(1, int(lines))}"
        if level:
            cmd += f" *:{level.upper()}"
        if tag:
            cmd += f" -s {json.dumps(tag)}"
        if package:
            pid = _sh(f"pidof {json.dumps(package)}", timeout=10).strip()
            if not pid:
                return f"LOGCAT: {package} 没在跑（pidof 空）"
            cmd += f" --pid={pid.split()[0]}"
        return _sh(cmd, timeout=120)
    except Exception as e:
        return f"LOGCAT FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def screenshot(scale: float = 1.0, max_width: int = 1080) -> object:
    """截屏并**直接返回图片**（不是文字）。看界面/验证操作结果用。

    Args:
        scale: 0.1~1.0，等比缩小（省 token；1.0 = 原图）
        max_width: 宽度上限，超过就等比缩小到它
    """
    import base64
    import io
    import subprocess
    no_win = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    try:
        # 关键：**不要**用 su -c 包 screencap —— su 的 pty 会把 \n 变成 \r\n，
        # PNG 直接损坏（实测文件头变成 \x89PNG\r\r\n\x1a）。不带 su 的 exec-out 才是干净字节流。
        r = subprocess.run(bridge._base() + ["exec-out", "screencap -p"],
                           capture_output=True, timeout=60, creationflags=no_win)
        data = r.stdout
        if not data.startswith(b"\x89PNG"):
            # 没权限时才退回 su + base64（base64 里多几个换行无所谓，去掉再解）
            r = subprocess.run(bridge._base() + ["exec-out", "su -c 'screencap -p | base64'"],
                               capture_output=True, timeout=60, creationflags=no_win)
            data = base64.b64decode(b"".join(r.stdout.split()) or b"")
        if not data:
            return "SCREENSHOT FAILED: 无数据"
        try:
            from PIL import Image
            img = Image.open(io.BytesIO(data))
            w, h = img.size
            f = min(1.0, max_width / w) * max(0.1, min(1.0, scale))
            if f < 0.999:
                img = img.resize((max(1, int(w * f)), max(1, int(h * f))))
            buf = io.BytesIO()
            img.save(buf, format="PNG")
            data = buf.getvalue()
        except Exception:
            pass          # 没装 Pillow / 不是 PNG：原样返回
        from mcp.types import ImageContent
        return ImageContent(type="image", data=base64.b64encode(data).decode("ascii"),
                            mimeType="image/png")
    except Exception as e:
        return f"SCREENSHOT FAILED: {e}"


# ---------- 批次 5：与 app 界面联动 ----------
#
# 这些工具只有在 **app 内嵌的 MCP** 里才有意义：app 启动 MCP 时会把 `ui` 指向自己的 Bridge。
# 单独 `python mcp_server.py` 跑的时候没有 GUI，会返回一句说明。
# 注意：MCP 工具跑在另一个线程，**不能直接摸界面** —— 所有动作都通过 ui.uiCall 信号
# 排队到 GUI 线程执行（见 qml_model.Bridge._on_ui_call）。读属性是安全的，所以混着用。

ui = None            # app 内嵌时被赋值为 qml_model.Bridge 实例

_UI_OFF = "UI 工具只在 app 内嵌的 MCP 里可用（用侧边栏那个「启动 MCP Server」，别单独跑 mcp_server.py）"


def _ui_ready() -> bool:
    return ui is not None


def _panel_obj(name: str):
    return ui.left if str(name).lower().startswith("l") else ui.right


@mcp.tool(annotations={"readOnlyHint": True})
def ui_panels() -> object:
    """看界面两栏现在在哪、选中了什么、滚到哪了。可以做"带界面走"的第一手状态。"""
    if not _ui_ready():
        return _UI_OFF
    try:
        out = {"active": ui.activeName}
        for key, p in (("left", ui.left), ("right", ui.right)):
            try:
                entries = p.entries
            except Exception:
                entries = []
            out[key] = {
                "path": p.path,
                "items": len(entries),
                "selected": list(getattr(p, "selected", []) or []),
                "scroll": p.restoreScroll(),
                "stats": getattr(p, "stats", ""),
            }
        return out
    except Exception as e:
        return f"UI PANELS FAILED: {e}"


@mcp.tool(annotations={"destructiveHint": True})
def ui_navigate(panel: str, path: str) -> str:
    """让界面的某一栏跳到指定目录（left/right/active）。客户端可以"带着界面走"。

    Args:
        panel: left / right / active
        path: 目标绝对路径
    """
    if not _ui_ready():
        return _UI_OFF
    if not path.startswith("/"):
        return "REFUSED: path 要绝对路径"
    ui.uiCall.emit("navigate", [panel, path])
    return f"已请求 {panel} 栏跳到 {path}"


@mcp.tool()
def ui_set_active(panel: str) -> str:
    """把某一栏设为"活动栏"（顶部显示的目录/数量、dock 按钮都跟着它走）。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("setActive", [panel])
    return f"已请求活动栏 = {panel}"


@mcp.tool()
def ui_refresh(panel: str = "") -> str:
    """刷新界面（重列目录）。panel 留空 = 两栏都刷。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("refresh", [panel])
    return f"已请求刷新 {panel or '两栏'}"


@mcp.tool()
def ui_select(panel: str, names: list[str]) -> str:
    """在界面上选中若干项（高亮，拖拽/复制就是按这个选中集走的）。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("select", [panel, list(names)])
    return f"已请求选中 {names}"


@mcp.tool()
def ui_clear_selection(panel: str = "") -> str:
    """清空界面选中（高亮）。panel 留空 = 两栏都清。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("select", [panel or "left", []])
    if not panel:
        ui.uiCall.emit("select", ["right", []])
    return "已请求清空选中"


@mcp.tool()
def ui_open_file(path: str) -> str:
    """用 app 自带的编辑器打开文本文件（界面会切到编辑视图）。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("openFile", [path])
    return f"已请求打开 {path}"


@mcp.tool()
def ui_toast(message: str) -> str:
    """在界面上弹一条提示气泡（给用户看的反馈）。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("toast", [message])
    return "已请求提示"


@mcp.tool()
def ui_theme(theme: str = "") -> str:
    """读/切主题。theme 留空 = 只读当前；填 dark / light = 切换。"""
    if not _ui_ready():
        return _UI_OFF
    if not theme:
        return f"当前主题: {ui.theme}"
    if theme not in ("dark", "light"):
        return "REFUSED: theme 只能是 dark / light（留空则只读取）"
    ui.uiCall.emit("theme", [theme])
    return f"已请求切换到 {theme}"


@mcp.tool(annotations={"readOnlyHint": True})
def ui_memory() -> object:
    """界面顶部那几个数字：内存总量/已用/可用/百分比。"""
    if not _ui_ready():
        return _UI_OFF
    try:
        return {"total": ui.memTotal, "used": ui.memUsed,
                "available": ui.memAvailable, "percent": ui.memPercent}
    except Exception as e:
        return f"UI MEMORY FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def ui_bookmarks() -> object:
    """列出 app 的书签（含分组和备注）。"""
    if not _ui_ready():
        return _UI_OFF
    try:
        return {"groups": list(ui.bookmarkGroups or []), "items": list(ui.bookmarks or [])}
    except Exception as e:
        return f"UI BOOKMARKS FAILED: {e}"


@mcp.tool()
def ui_bookmark_add(path: str, name: str = "", note: str = "", group: str = "默认") -> str:
    """加书签。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("bookmarkAdd", [path, name, note, group])
    return f"已请求加书签 {path}"


@mcp.tool(annotations={"destructiveHint": True})
def ui_bookmark_remove(path: str) -> str:
    """按路径删书签。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("bookmarkRemove", [path])
    return f"已请求删书签 {path}"


@mcp.tool()
def ui_bookmark_goto(path: str) -> str:
    """跳到某个书签（会导航活动栏）。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("bookmarkGoto", [path])
    return f"已请求跳转 {path}"


@mcp.tool(annotations={"readOnlyHint": True})
def ui_history() -> object:
    """访问历史（最近去过的目录）。"""
    if not _ui_ready():
        return _UI_OFF
    try:
        return list(ui.history or [])
    except Exception as e:
        return f"UI HISTORY FAILED: {e}"


@mcp.tool(annotations={"readOnlyHint": True})
def ui_mcp_status() -> str:
    """看 app 里 MCP 服务自己的状态（是否在跑、端口、URL）。"""
    if not _ui_ready():
        return _UI_OFF
    return f"running={ui.mcpRunning}, port={ui.mcpPort}, url={ui.mcpUrl}"


@mcp.tool(annotations={"destructiveHint": True})
def ui_mcp_toggle() -> str:
    """开关 app 内嵌的 MCP 服务（自杀式操作：关掉之后这个连接就没了）。"""
    if not _ui_ready():
        return _UI_OFF
    ui.uiCall.emit("mcpToggle", [])
    return "已请求切换 MCP 服务状态"


@mcp.tool(annotations={"destructiveHint": True})
def ui_run_file(path: str, as_root: bool = True) -> str:
    """【危险】用 app 原本的方式执行文件（先 chmod +x，再在新窗口里跑）。

    路径必须落在左右两栏的当前目录里（app 是按"面板+文件名"执行的）。
    """
    if not _ui_ready():
        return _UI_OFF
    if not path.startswith("/"):
        return "REFUSED: path 要绝对路径"
    ui.uiCall.emit("runFile", [path, bool(as_root)])
    return f"已请求执行 {path}（root={as_root}）"


# ---------- 批次 6：Resources / Prompts ----------
#
# Resources：把手机上的文本文件当"资料"暴露出去，客户端可以直接当上下文读，
# 不用为了看一眼日志而调工具。URI 形如  phone:///data/local/tmp/x.txt

def _resolve_phone_uri(uri: str) -> str:
    """phone:///data/a.txt 或 phone://data/a.txt 都还原成 /data/a.txt。"""
    p = uri
    for prefix in ("phone://", "file://"):
        if p.startswith(prefix):
            p = p[len(prefix):]
            break
    if not p.startswith("/"):
        p = "/" + p
    return p


@mcp.resource("phone://{path}", description="读取手机上的文本文件（只读，上限 500KB）",
              mime_type="text/plain")
def phone_file(path: str) -> str:
    """把手机上的文本文件暴露成 resource。"""
    real = _resolve_phone_uri("phone://" + path)
    try:
        return bridge.read_file(real, max_bytes=500_000)
    except Exception as e:
        return f"READ FAILED: {e}"


@mcp.prompt(description="给一个目录做体检：结构、大文件、可疑权限、最近改动")
def inspect_dir(path: str = "/data/local/tmp") -> str:
    return (f"请用 MCP 工具体检手机上的目录 {path}：\n"
            "1) 先 device_info 确认设备与 root；\n"
            "2) list_dir/tree 看结构（大目录用 offset 翻页）；\n"
            "3) du 找出占空间最多的子项；\n"
            "4) file_info 抽查权限异常（777、属主错乱）的文件；\n"
            "5) 最后给我一份结论：能清什么、不能动什么，以及每一步的命令。")


@mcp.prompt(description="排查某个 App 的问题：崩溃、无响应、权限、网络")
def debug_app(package: str) -> str:
    return (f"帮我排查手机应用 {package} 的问题：\n"
            "1) package_info 看版本/路径/权限；\n"
            "2) processes 看它在不在跑、吃多少内存；\n"
            "3) logcat(lines=300, package=\"" + package + "\") 看它的日志；\n"
            "4) 需要时 dumpsys 看窗口/电池/网络；\n"
            "5) 给出可能原因与下一步（不要擅自卸载或清数据，先问我）。")


@mcp.prompt(description="找出占空间的大文件并给出清理建议")
def cleanup_space(root: str = "/sdcard") -> str:
    return (f"帮我清理 {root} 的空间：\n"
            "1) device_status + blocks 看剩余空间；\n"
            "2) du 逐层定位大目录；\n"
            "3) find_files 找常见垃圾（*.log、*.tmp、下载残留、缓存目录）；\n"
            "4) 列成清单（路径/大小/是否可删），**先给我确认**，我点头你再删。")


# ---------- Windows 收尾噪音 ----------

def quiet_disconnects(loop) -> None:
    """压掉 Windows 上"连接被对端 RST 之后收尾报 10054"的噪音。

    现象：控制台出现
        Exception in callback _ProactorBasePipeTransport._call_connection_lost()
        ...
        ConnectionResetError: [WinError 10054] 远程主机强迫关闭了一个现有的连接。

    原因：asyncio 的 ProactorEventLoop 在 `_call_connection_lost()` 里会对 socket 调
    `shutdown(SHUT_RDWR)`（CPython asyncio/proactor_events.py:166 那一行）。如果这条连接已经
    被对端 RST 掉（MCP 客户端被强杀 / 直接断开 / 管道另一端先退出），Windows 这行就抛
    ConnectionResetError(10054)；asyncio 把它交给**事件循环的默认异常处理器**打印出来 ——
    看着像崩溃，其实只是连接收尾时的噪音，进程和事件循环都正常，功能不受影响。

    只压这一类（ConnectionReset / ConnectionAborted），其它异常照旧抛给默认处理器。
    """
    def handler(lp, context):
        exc = context.get("exception")
        if isinstance(exc, (ConnectionResetError, ConnectionAbortedError)):
            print("[mcp] 客户端连接已被对端重置（收尾噪音，已忽略）", flush=True)
            return
        lp.default_exception_handler(context)

    loop.set_exception_handler(handler)


# ---------- 危险工具（--unsafe 才注册；支持分组） ----------

# 分组：shell=任意命令 / apk=装卸应用 / app=启停应用 / input=模拟操作 /
#       system=改系统属性·设置·省电等
# 另有 root=重启/重新挂载这类"动系统底层"的接口 —— **默认不暴露**，也不在 --unsafe 的全开里，
# 必须显式写 --unsafe=root 才注册（按用户要求先禁用）。
UNSAFE_GROUPS = ("shell", "apk", "app", "input", "system")
UNSAFE_EXTRA = ("root",)                 # 默认不暴露
UNSAFE_ON: set[str] = set()


def _register_unsafe(groups: set[str]):
    """按分组注册危险工具。幂等：已经注册过的分组会跳过（app 里反复启停 MCP 也安全）。"""
    groups = {g for g in groups
              if (g in UNSAFE_GROUPS or g in UNSAFE_EXTRA) and g not in UNSAFE_ON}
    if not groups:
        return
    UNSAFE_ON.update(groups)

    if "shell" in groups:
        @mcp.tool(annotations={"destructiveHint": True, "openWorldHint": True})
        def exec_shell(cmd: str, timeout: int = 30) -> str:
            """【危险】在手机上以 root 执行任意 shell 命令。

            可以读任意文件、装包、改系统设置、删东西。默认不注册，加了 --unsafe 才有。
            """
            try:
                return bridge.exec_shell(cmd, timeout=timeout)
            except Exception as e:
                return f"SHELL FAILED: {e}"

    if "input" in groups:
        @mcp.tool(annotations={"destructiveHint": True})
        def input_tap(x: int, y: int) -> str:
            """【危险】在屏幕上点一下（坐标是手机分辨率下的像素）。"""
            try:
                _sh(f"input tap {int(x)} {int(y)}", timeout=30)
                return f"tapped ({x}, {y})"
            except Exception as e:
                return f"TAP FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def input_swipe(x1: int, y1: int, x2: int, y2: int, duration_ms: int = 300) -> str:
            """【危险】滑动（从 (x1,y1) 到 (x2,y2)，毫秒）。解锁图案、翻页、下拉通知栏都靠它。"""
            try:
                _sh(f"input swipe {int(x1)} {int(y1)} {int(x2)} {int(y2)} {int(duration_ms)}", timeout=60)
                return f"swiped ({x1},{y1}) -> ({x2},{y2})"
            except Exception as e:
                return f"SWIPE FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def input_text(text: str) -> str:
            """【危险】往当前焦点输入框打字（空格用 %s，中文可能不支持）。"""
            try:
                _sh("input text " + json.dumps(text.replace(" ", "%s")), timeout=60)
                return "text sent"
            except Exception as e:
                return f"TEXT FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def input_key(key: str) -> str:
            """【危险】按键：HOME / BACK / MENU / POWER / ENTER / 或键码 26(电源) 82(解锁)。

            Args:
                key: 名称或数字键码
            """
            names = {"HOME": "KEYCODE_HOME", "BACK": "KEYCODE_BACK", "MENU": "KEYCODE_MENU",
                     "POWER": "KEYCODE_POWER", "ENTER": "KEYCODE_ENTER", "WAKEUP": "KEYCODE_WAKEUP",
                     "SLEEP": "KEYCODE_SLEEP", "APP_SWITCH": "KEYCODE_APP_SWITCH",
                     "VOLUME_UP": "KEYCODE_VOLUME_UP", "VOLUME_DOWN": "KEYCODE_VOLUME_DOWN"}
            k = names.get(key.upper(), key)
            try:
                _sh(f"input keyevent {json.dumps(k)}", timeout=30)
                return f"keyevent {k}"
            except Exception as e:
                return f"KEY FAILED: {e}"

    if "apk" in groups:
        @mcp.tool(annotations={"destructiveHint": True})
        def install_apk(local_path: str, reinstall: bool = True, grant: bool = False) -> str:
            """【危险】安装电脑上的 apk（走 adb install）。

            Args:
                local_path: 本机 apk 路径
                reinstall: 已装则覆盖安装（-r）
                grant: 自动授予全部运行时权限（-g）
            """
            import subprocess
            if not os.path.exists(local_path):
                return f"REFUSED: 本机没有 {local_path}"
            cmd = bridge._base() + ["install"] + (["-r"] if reinstall else []) + \
                  (["-g"] if grant else []) + [local_path]
            try:
                r = subprocess.run(cmd, capture_output=True, timeout=600,
                                   creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
                out = (r.stdout + r.stderr).decode("utf-8", "replace").strip()
                return out or f"install 退出码 {r.returncode}"
            except Exception as e:
                return f"INSTALL FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def uninstall_package(package: str, keep_data: bool = False) -> str:
            """【危险】卸载应用（keep_data=True 时保留数据，-k）。"""
            cmd = "pm uninstall" + (" -k" if keep_data else "") + " " + json.dumps(package)
            try:
                return _sh(cmd, timeout=300) or f"uninstalled {package}"
            except Exception as e:
                return f"UNINSTALL FAILED: {e}"

    if "app" in groups:
        @mcp.tool(annotations={"destructiveHint": True})
        def app_start(package: str, activity: str = "") -> str:
            """【危险】启动应用（不填 activity 就让系统自己挑主界面）。"""
            try:
                if activity:
                    return _sh(f"am start -n {json.dumps(package + '/' + activity)}", timeout=60)
                return _sh(f"monkey -p {json.dumps(package)} -c android.intent.category.LAUNCHER 1", timeout=60)
            except Exception as e:
                return f"START FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def app_force_stop(package: str) -> str:
            """【危险】强停应用（等于后台清理里"强行停止"）。"""
            try:
                return _sh(f"am force-stop {json.dumps(package)}", timeout=60) or f"stopped {package}"
            except Exception as e:
                return f"STOP FAILED: {e}"

    if "system" in groups:
        @mcp.tool(annotations={"readOnlyHint": True})
        def prop_get(name: str = "") -> str:
            """读系统属性（不填 name 就全列出来，注意很长）。"""
            try:
                return _sh("getprop " + (json.dumps(name) if name else ""), timeout=30)
            except Exception as e:
                return f"GETPROP FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def prop_set(name: str, value: str) -> str:
            """【危险】设置系统属性（setprop）。改错会影响系统行为。"""
            try:
                return _sh(f"setprop {json.dumps(name)} {json.dumps(value)}", timeout=30) \
                       or f"setprop {name}={value}"
            except Exception as e:
                return f"SETPROP FAILED: {e}"

        @mcp.tool(annotations={"readOnlyHint": True})
        def settings_get(namespace: str, key: str = "") -> str:
            """读 Settings（namespace: system/secure/global；key 不填就全列）。"""
            if namespace not in ("system", "secure", "global"):
                return "REFUSED: namespace 只能是 system/secure/global"
            try:
                return _sh(f"settings list {namespace}" + (f" | grep {json.dumps(key)}" if key else ""),
                           timeout=60)
            except Exception as e:
                return f"SETTINGS FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def settings_put(namespace: str, key: str, value: str) -> str:
            """【危险】改 Settings（如 global low_power 1、system screen_brightness 120）。"""
            if namespace not in ("system", "secure", "global"):
                return "REFUSED: namespace 只能是 system/secure/global"
            try:
                _sh(f"settings put {namespace} {json.dumps(key)} {json.dumps(value)}", timeout=30)
                return f"settings put {namespace} {key} = {value}"
            except Exception as e:
                return f"SETTINGS PUT FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def battery_saver(on: bool = True) -> str:
            """【危险】开关省电模式。"""
            try:
                _sh(f"settings put global low_power {1 if on else 0}", timeout=30)
                return f"battery saver {'on' if on else 'off'}"
            except Exception as e:
                return f"FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def stay_awake(on: bool = True) -> str:
            """【危险】插电时保持屏幕常亮。"""
            try:
                _sh(f"svc power stayon {'true' if on else 'false'}", timeout=30)
                return f"stay awake {'on' if on else 'off'}"
            except Exception as e:
                return f"FAILED: {e}"

    if "root" in groups:
        # 【默认不暴露】按用户要求先禁用这两类"动系统底层"的接口：
        # 重启会打断一切，重新挂载有把系统改坏的风险，而且都没法像文件类工具那样
        # "在 /data/local/tmp 里跑一遍再清理"。要用必须显式 --unsafe=root。
        @mcp.tool(annotations={"destructiveHint": True})
        def remount_rw(mount_point: str = "/system") -> str:
            """【高危·默认关闭】把分区重新挂成可写（remount,rw）。改系统文件才需要。"""
            if mount_point not in ("/system", "/vendor", "/product", "/system_ext", "/odm"):
                return f"REFUSED: 只允许 /system /vendor /product /system_ext /odm，收到 {mount_point}"
            try:
                return _sh(f"mount -o remount,rw {json.dumps(mount_point)}", timeout=60) \
                       or f"remounted rw: {mount_point}"
            except Exception as e:
                return f"REMOUNT FAILED: {e}"

        @mcp.tool(annotations={"destructiveHint": True})
        def reboot(mode: str = "") -> str:
            """【高危·默认关闭】重启手机（留空=正常重启；recovery/bootloader/fastboot/sideload）。"""
            if mode and mode not in ("recovery", "bootloader", "fastboot", "sideload"):
                return f"REFUSED: 不支持的 mode {mode!r}"
            try:
                _sh("reboot " + mode, timeout=30)
                return f"rebooting{' to ' + mode if mode else ''}…"
            except Exception as e:
                return f"reboot 已发出（连接断开属正常）: {e}"


# ---------- 入口 ----------

def _print_config():
    """打印给 Claude Desktop / Cursor 用的 JSON 配置。"""
    py = sys.executable
    script = os.path.abspath(__file__)
    cfg = {
        "mcpServers": {
            "android-root": {
                "command": py,
                "args": [script] + (["--serial", bridge.serial] if bridge.serial else []),
            }
        }
    }
    if UNSAFE_ON:
        cfg["mcpServers"]["android-root"]["args"].append("--unsafe=" + ",".join(sorted(UNSAFE_ON)))
    print(json.dumps(cfg, indent=2, ensure_ascii=False))


def local_http_server(port):
    """Serve Streamable HTTP on the loopback interface."""
    import uvicorn
    app = mcp.streamable_http_app(host="127.0.0.1")

    class LocalServer(uvicorn.Server):
        async def serve(self, sockets=None):
            import asyncio
            quiet_disconnects(asyncio.get_running_loop())
            await super().serve(sockets=sockets)

    return LocalServer(uvicorn.Config(
        app, host="127.0.0.1", port=port, log_level="error", log_config=None,
        access_log=False, timeout_keep_alive=1, timeout_graceful_shutdown=5))


def main():
    global UNSAFE_ENABLED
    parser = argparse.ArgumentParser(description="Android root file browser MCP server")
    parser.add_argument("--unsafe", nargs="?", const="all", default="",
                        help="启用危险工具。裸写 --unsafe = 全部；也可细粒度："
                             "--unsafe=shell,apk,input,app,system")
    parser.add_argument("--config", action="store_true",
                        help="打印 MCP 客户端配置 JSON 后退出")
    parser.add_argument("--transport", type=str, default="stdio",
                        help="stdio（默认，给客户端拉起）或 http://127.0.0.1:8744/mcp（Streamable HTTP 模式）")
    parser.add_argument("--serial", help="指定 adb devices 中的 USB 序列号或已连接的 IP:端口")
    args = parser.parse_args()
    if args.serial:
        bridge.serial = args.serial

    spec = (args.unsafe or "").strip()
    if spec:
        # --unsafe = 全开【但不含 root 组】；要动系统底层必须显式 --unsafe=root
        want = set(UNSAFE_GROUPS) if spec == "all" else {g.strip() for g in spec.split(",") if g.strip()}
        bad = want - set(UNSAFE_GROUPS) - set(UNSAFE_EXTRA)
        if bad:
            print(f"未知的危险工具分组: {sorted(bad)}；可用: {list(UNSAFE_GROUPS + UNSAFE_EXTRA)}",
                  file=sys.stderr)
            sys.exit(2)
        UNSAFE_ENABLED = True
        _register_unsafe(want)
        print(f"[android-root-browser] 已启用危险工具分组: {sorted(UNSAFE_ON)}", file=sys.stderr)

    if args.config:
        _print_config()
        return

    try:
        if args.transport == "stdio":
            mcp.run(transport="stdio")
        else:
            url = urlparse(args.transport)
            if url.scheme != "http" or url.hostname not in ("127.0.0.1", "localhost"):
                parser.error("HTTP 服务仅监听本机。跨电脑访问请使用 SSH 隧道。")
            if url.path not in ("", "/", "/mcp"):
                parser.error("HTTP 服务路径只支持 /mcp")
            port = url.port or 8744
            print(f"MCP http://127.0.0.1:{port}/mcp", file=sys.stderr)
            local_http_server(port).run()
    except KeyboardInterrupt:
        pass
    except Exception:
        traceback.print_exc(file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
