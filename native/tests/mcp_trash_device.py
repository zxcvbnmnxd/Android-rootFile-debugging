"""Opt-in integration check scoped to a fresh, private test directory."""
from pathlib import Path
import tempfile, subprocess, sys, os, json,re
exe, device=sys.argv[1:]
def shell(command):
    return subprocess.check_output(["adb","-s",device,"shell","-T",command],text=True).strip()
root=shell("mktemp -d /data/local/tmp/dny.XXXXXXXX")
if not re.fullmatch(r"/data/local/tmp/dny\.[a-zA-Z0-9]{8}",root):raise RuntimeError("invalid temp path")
try:
    with tempfile.TemporaryDirectory() as tmp:
        env=dict(os.environ,LOCALAPPDATA=tmp,HOME=tmp,XDG_CONFIG_HOME=tmp)
        def invoke(tool,**args):
            rpc={"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":tool,"arguments":args}}
            p=subprocess.run([exe,"--serial",device],env=env,input=json.dumps(rpc)+"\n",capture_output=True,text=True,check=True,timeout=30)
            obj=json.loads(p.stdout)["result"]
            if obj["isError"]:raise RuntimeError(obj)
        path=root+"/file.txt"
        invoke("write_file",path=path,content="first")
        invoke("write_file",path=path,content="next")
        invoke("delete_path",path=path)
        inbox=list(Path(tmp).rglob("trash-inbox/*.json"))
        assert len(inbox)==2
        copies=[]
        for f in inbox:
            serial,item=json.loads(f.read_text())
            assert serial==device and re.fullmatch(re.escape(root)+r"/\.dny-trash\.[a-zA-Z0-9]{8}/file\.txt",item)
            copies.append(shell("su -c 'cat "+item+"'"))
        assert sorted(copies)==["first","next"]
        assert shell("test ! -e "+path+" && echo OK")=="OK"
        print("MCP backup and trash pass")
finally:
    shell("su -c 'rm -rf "+root+"'")
