// Opt-in only: run against a packaged editor and a specific rooted device.
// The automation code is appended to a disposable copy, never the installed plugin.
#include "lite.hpp"
#include "download.hpp"
#include <iostream>

int main(int argc,char **argv) {
    namespace fs=std::filesystem;
    if (argc!=3) return 2;
    std::string id=argv[1];
    auto dir=adb::run({"-s",id,"shell","-T","mktemp -d /data/local/tmp/dny.XXXXXXXX"});
    while (!dir.empty() && (dir.back()=='\n'||dir.back()=='\r')) dir.pop_back();
    if (dir.size()!=28 || !dir.starts_with("/data/local/tmp/dny.") ||
        dir.substr(20).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=dir.npos) return 3;
    auto tmp=files::temporary_folder(fs::temp_directory_path());
    int result=1;
    try {
        lite::Bridge bridge;
        bridge.bundle=tmp/"editor";
        bridge.drafts=tmp/"drafts";
        fs::copy(fs::absolute(argv[2]),bridge.bundle,fs::copy_options::recursive|fs::copy_options::copy_symlinks);
        std::ofstream(bridge.bundle/"dny.lua",std::ios::app)<<R"lua(
-- Run the scripted interaction even if another app has focus.
system.window_has_focus=function() return true end
core.add_thread(function()
  coroutine.yield(0.3)
  local d=assert(core.active_view.doc)
  assert(bound(d))
  d:insert(1,1,"first ")
  d:save()
  while not read(dir.."external-ready") do
    if read(dir.."closed") then core.quit(true) return end
    coroutine.yield(0.1)
  end
  d:insert(1,1,"second ")
  d:save()
  while not read(dir.."ack-2") and not read(dir.."closed") do coroutine.yield(0.1) end
  core.quit(true)
end)
)lua";
        files::Task t{files::Edit,id,dir,dir,{"中文 test.txt"}};
        auto target=files::child(dir,t.names.front());
        t.original="中文\r\nsecond line";
        auto put=[&](auto data) {
            adb::root(id,"printf %s "+adb::quote(data)+" > "+adb::quote(target));
        };
        put(t.original);
        if (!bridge.open(t,lite::identity(id),"zh 0 110 80 172 250 250 250 20 20 20"))
            throw std::runtime_error("launch failed");
        int n=0;
        for(int count=0;count<180;++count) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            for(auto &event:bridge.poll()) {
                auto now=files::read(id,target);
                if (++n==1) {
                    if (!event.saved || now!="first "+t.original) throw std::runtime_error("save failed");
                    put(std::string("external"));
                    for (auto &entry:fs::directory_iterator(bridge.drafts))
                        std::ofstream(entry.path()/"external-ready")<<"1";
                } else if (n==2) {
                    if (event.saved || now!="external") throw std::runtime_error("conflict");
                } else {
                    if (!event.saved && now=="external") result=0;
                }
            }
            if (!result) break;
        }
        if (!result) std::cout<<"Lite XL save, UTF-8, CRLF, no terminal newline and conflict protection passed\n";
    } catch (const std::exception &e) {std::cerr<<e.what()<<'\n';}
    adb::root(id,"rm -f "+adb::quote(dir+"/中文 test.txt")+" && rmdir "+adb::quote(dir));
    if (!result) fs::remove_all(tmp);
    else std::cerr<<"Inspect test staging: "<<tmp<<'\n';
    return result;
}
