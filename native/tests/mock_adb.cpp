#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif
#include <iostream>
#include <fstream>
#include <cstdlib>
#include <string_view>

int main(int argc, char **argv) {
    using namespace std::literals;
    if(argc==5 && argv[2]=="ci-phone"sv && argv[3]=="exec-out"sv &&
       std::string_view(argv[4]).find("Sample.avif")!=std::string_view::npos){
        if(auto path=std::getenv("DNY_PREVIEW_AVIF")){
#ifdef _WIN32
            _setmode(_fileno(stdout),_O_BINARY);
#endif
            std::ifstream data(path,std::ios::binary);std::cout<<data.rdbuf();return 0;
        }
    }
    if (argc==6 && argv[3]=="exec-out"sv && argv[4]=="screencap"sv && argv[5]=="-p"sv) {
#ifdef _WIN32
        _setmode(_fileno(stdout),_O_BINARY);
#endif
        static constexpr unsigned char png[]={137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,8,0,0,0,4,8,2,0,0,0,60,175,233,167,0,0,0,12,73,68,65,84,120,156,99,96,160,61,0,0,0,100,0,1,134,100,60,53,0,0,0,0,73,69,78,68,174,66,96,130};
        std::cout.write(reinterpret_cast<const char*>(png),sizeof png);
        return 0;
    }
    if (argc == 2 && argv[1] == "devices"sv) {
        std::cout << "List of devices attached\nci-phone\tdevice\n";
        if (std::getenv("DNY_MOCK_MULTI")) std::cout<<"second\tdevice\n";
        return 0;
    }
    if (argc == 5 && argv[2] == "ci-phone"sv && argv[3] == "exec-out"sv &&
        std::string_view(argv[4]).find("notes.txt") != std::string_view::npos) {
        std::cout << "hello\0OK"sv;
        return 0;
    }
    if (argc == 5 && argv[1] == "-s"sv && argv[2] == "ci-phone"sv && argv[3] == "shell"sv) {
        if (argv[4] == "getprop ro.build.version.sdk"sv) std::cout << "30\n";
        else if (std::string_view(argv[4]).find("id -u") != std::string_view::npos) std::cout << "0\n";
        else if (std::string_view(argv[4]).find("ls -la") != std::string_view::npos)
            std::cout << "-rw-r--r-- 1 shell shell 3 2026-01-01 12:00 notes.txt\n";
        else return 1;
        return 0;
    }
    if (argc==6 && argv[2]=="ci-phone"sv && argv[3]=="push"sv && argv[5]=="/data/local/tmp/dny.12345678/item"sv) return 0;
    if (argc==6 && argv[2]=="ci-phone"sv && argv[4]=="-T"sv) {
        std::string_view cmd(argv[5]);
        if(cmd.find("DnyBridge thumbs ")!=cmd.npos){
            if(auto path=std::getenv("DNY_PREVIEW_FIXTURE")){
                std::ifstream data(path);
                std::cout<<data.rdbuf();return 0;
            }
        }
        if (cmd.find("/fixture-source/first.test")!=cmd.npos && cmd.find("cp -RnP")!=cmd.npos) return 0;
        if(cmd.find("then printf y; fi")!=cmd.npos && cmd.find("/sdcard/sub")!=cmd.npos){std::cout<<"y";return 0;}
        if(cmd.find("mktemp -d .dny-trash.")!=cmd.npos){std::cout<<".dny-trash.12345678";return 0;}
        if(cmd.find("then cp -a")!=cmd.npos||cmd.find("mv -nT \\\"$new")!=cmd.npos||cmd.find("old=")!=cmd.npos)return 0;
        if(cmd.find("then printf y; fi")!=cmd.npos)return 0;
        if (cmd.starts_with("mktemp -d ")) { std::cout<<"/data/local/tmp/dny.12345678\n"; return 0; }
        if (cmd.starts_with("rm -rf ") || cmd.find("mkdir -p ")!=cmd.npos) return 0;
        if (cmd.find("mv -fT")!=cmd.npos && cmd.find("/sdcard/.dny-trash.12345678/new")!=cmd.npos && cmd.find("test.txt")==cmd.npos && cmd.find("item/test.txt")==cmd.npos && cmd.find("item")!=cmd.npos) {
            std::cout<<(cmd.find("item/test.txt")!=cmd.npos?"file\n":"directory\n"); return 0;
        }
        if (cmd.find("find -L")!=cmd.npos && cmd.find("12345678/item")!=cmd.npos) {
            std::cout<<".\0test.txt\0"sv; return 0;
        }
        if (cmd.find("mv -fT")!=cmd.npos && cmd.find("test.txt")!=cmd.npos) {
            std::cout<<"file\n"; return 0;
        }
    }
    if (argc == 6 && argv[1] == "-s"sv && argv[2] == "ci-phone"sv &&
        argv[3] == "shell"sv && argv[4] == "-T"sv && "su -c "sv == std::string_view(argv[5]).substr(0, 6)) {
        std::string_view command(argv[5]);
        if (command.find("pm list packages")!=command.npos) { std::cout<<"package:com.demo.camera\npackage:com.demo.notes\n"; return 0; }
        if (command.find("dumpsys package")!=command.npos) { std::cout<<"versionName=1.0"; return 0; }
        if (command.find("ps -A")!=command.npos) { std::cout<<"  91 system 1234 1.0 com.demo.notes\n"; return 0; }
        if (command.find("logcat -d")!=command.npos) { std::cout<<"I demo: ready\n"; return 0; }
        if (command.find("ip addr show")!=command.npos) { std::cout<<"1: lo: 127.0.0.1"; return 0; }
        if (command.find("/proc/partitions")!=command.npos) { std::cout<<"major minor blocks name"; return 0; }
        if (command.find("%a|%A")!=command.npos) {
            std::cout<<"755|-rwxr-xr-x|0|0|root|root|5|2026-01-01 12:00|regular file|1\n";
            return 0;
        }
        if (command.find("notes.txt") != command.npos && command.find("stat -c %s") != command.npos) {
            std::cout << "5\n";
            return 0;
        }
        if (command.find("wallpaper_info.xml") != command.npos) {
            std::cout << "<wp colorValue0=\"-3394765\"/>";
            return 0;
        }
        if (command.find("cd ") == command.npos) return 1;
        if (command.find("/scroll-demo") != command.npos) {
            for (int i=0; i<60; ++i) std::cout << "row-" << i << ".txt" << '\0';
        } else if (command.find("/sdcard") != command.npos && command.find("DNY4")!=command.npos)
            std::cout << "DNY4\0././Download\0././Music\0./notes.txt\0\0"
                         "4096|2026-01-02 03:04:00|drwxr-xr-x\n4096|2026-01-02 03:05:00|drwxr-xr-x\n"
                         "5|2026-01-02 03:06:00|-rw-r--r--\0"sv;
        else if (command.find("/sdcard") != command.npos) std::cout<<"Download/\0Music/\0notes.txt\0"sv;
        else if (command.find("/data") != command.npos)
            std::cout << "app/\0local/\0media/\0system/\0user/\0"sv;
        else std::cout << "data/\0sdcard/\0"sv;
        return 0;
    }
    return 1;
}
