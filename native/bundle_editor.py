"""Stage a verified upstream Lite XL distribution for cmake --install."""
import argparse
import hashlib
import platform
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

VERSION = "2.1.8"
ASSETS = {
    "windows-x64": ("windows-x86_64.zip", "de4983f8f537e3876d0c326423537914b576b6970e35b9c9cc62eafe72719ec2"),
    "linux-x64": ("linux-x86_64-portable.tar.gz", "38fed20cd27057049f598dd80671d8aa04c1f74684d99bd246ed2676b758bfec"),
    "macos-arm64": ("macos-arm64.dmg", "1b8ad02ea575d08d6557daff035d4ac59c069254dd85d01f7bdac839cfdd66e3"),
    "macos-x64": ("macos-x86_64.dmg", "b2a4cbc42c633f428d3a7ea2a0d14296f553996cf36fb2af582a94683794c453"),
}


def stage_mac(archive, temp, root):
    mount = temp / "mount"
    subprocess.run(["hdiutil", "attach", archive, "-nobrowse", "-readonly", "-mountpoint", mount], check=True)
    try:
        app, = mount.glob("*.app")
        root.mkdir()
        dest = root / "Lite XL.app"
        subprocess.run(["ditto", app, dest], check=True)
        # Some upstream bundles use a plist syntax Python cannot parse.
        binaries = dest / "Contents/MacOS"
        candidates = [f for f in binaries.iterdir() if f.is_file() and f.stat().st_mode & 0o111]
        if len(candidates) == 1:
            binary = candidates[0]
        else:
            name = subprocess.check_output(["plutil", "-extract", "CFBundleExecutable", "raw",
                                            dest / "Contents/Info.plist"], text=True).strip()
            binary = binaries / name
            if binary not in candidates:
                raise RuntimeError("missing macOS executable")
        (root / "launcher").symlink_to(binary.relative_to(root))
    finally:
        subprocess.run(["hdiutil", "detach", mount], check=True)


def main():
    cpu = {"x86_64": "x64", "amd64": "x64", "arm64": "arm64"}.get(platform.machine().lower())
    system = {"win32": "windows", "darwin": "macos", "linux": "linux"}.get(sys.platform)
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--platform", choices=ASSETS, default=f"{system}-{cpu}")
    parser.add_argument("--archive", type=Path)
    args = parser.parse_args()
    if args.platform not in ASSETS:
        parser.error("unsupported Lite XL platform")
    suffix, digest = ASSETS[args.platform]
    name = f"lite-xl-v{VERSION}-{suffix}"
    url = f"https://github.com/lite-xl/lite-xl/releases/download/v{VERSION}/{name}"
    out = args.output.resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    stamp = out / "dny-version.txt"
    if not args.archive and stamp.is_file() and stamp.read_text() == digest:
        return
    with tempfile.TemporaryDirectory(dir=out.parent) as folder:
        temp = Path(folder)
        archive = args.archive or temp / name
        if not args.archive:
            urllib.request.urlretrieve(url, archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
            raise RuntimeError("unexpected Lite XL archive digest")
        root = temp / "lite-xl"
        if suffix.endswith(".dmg"):
            stage_mac(archive, temp, root)
        else:
            shutil.unpack_archive(archive, temp, "zip" if suffix.endswith(".zip") else "gztar")
            exe = root / ("lite-xl.exe" if args.platform.startswith("windows") else "lite-xl")
            if not exe.is_file() or not (root / "data/core/start.lua").is_file() or (root / "user").exists():
                raise RuntimeError("unexpected portable layout")
        (root / stamp.name).write_text(digest)
        if out.exists():
            if not stamp.is_file():
                raise RuntimeError("choose an empty staging path")
            out.rename(temp / "previous")
        root.rename(out)
    print(f"Lite XL {VERSION} {args.platform} verified")


if __name__ == "__main__":
    main()
