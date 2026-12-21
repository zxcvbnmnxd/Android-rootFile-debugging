"""Optional Android shell helper, built from source when the Android SDK is available."""
import os,subprocess,sys,shutil
from pathlib import Path
base=Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or Path.home()/"AppData/Local/Android/Sdk")
out=Path(sys.argv[1]).resolve()
if len(sys.argv)==3:
    dest=Path(sys.argv[2])
    if (out/"classes.dex").is_file():
        dest.mkdir(exist_ok=True,parents=True)
        target=dest/"dny-bridge.dex"
        if not target.exists() or target.read_bytes()!=(out/"classes.dex").read_bytes():
            shutil.copyfile(out/"classes.dex",target)
    sys.exit(0)
platforms=sorted(base.glob("platforms/android-*/android.jar"))
tools=sorted(base.glob("build-tools/*/lib/d8.jar"))
out.mkdir(exist_ok=True,parents=True)
if not platforms or not tools or not shutil.which("javac"):
    print("No Android SDK; clipboard and package icons unavailable")
    sys.exit(0)
out.mkdir(exist_ok=True,parents=True)
jar=platforms[-1]
subprocess.run(["javac","-encoding","UTF-8","--release","8","-classpath",jar,"-d",out,Path(__file__).with_name("DnyBridge.java")],check=True)
subprocess.run(["java","-cp",tools[-1],"com.android.tools.r8.D8","--min-api","26","--lib",jar,"--output",out,out/"DnyBridge.class"],check=True)
