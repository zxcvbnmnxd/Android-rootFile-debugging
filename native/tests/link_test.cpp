#include "device_link.hpp"
#include <iostream>
#include <random>
using namespace link_manager;
int main(int argc, char **argv) {
    namespace fs=std::filesystem;
    auto file=fs::temp_directory_path()/("dny-test-"+std::to_string(std::random_device{}()));
    if (argc==2 && std::string_view(argv[1])=="--live") {
        // Exercise both discovery paths without disconnecting a real USB device.
        for (bool networkOnly : {false,true}) {
            Link live(file,[&](std::vector<std::string> args) {
                auto output=adb::run(args);
                if (!networkOnly || args.front()!="devices") return output;
                std::istringstream rows(output);
                std::string filtered,line;
                while (std::getline(rows,line))
                    if (line.find(':')!=line.npos) filtered+=line+"\n";
                return filtered;
            });
            auto r=live.update("");
            if (r.selected.empty() || usb(r.selected)==networkOnly) return 20;
            for (auto path : {"/sdcard/", "/data/"}) {
                auto names=adb::run({"-s",r.selected,"shell","su -c 'ls -1 "+std::string(path)+"'"});
                if (names.empty() || names.find("denied")!=names.npos) return 21;
                std::cout<<(networkOnly?"LAN":"USB")<<" "<<path<<" entries "<<std::count(names.begin(),names.end(),'\n')<<"\n";
            }
        }
        return 0;
    }
    bool wired=true, online=false, same=true, match=true;
    int tcp=0, restored=0;
    const std::string dest="192.168.1.8:5555";
    auto mock=[&](std::vector<std::string> args)->std::string {
        if (args[0]=="devices") return (wired?std::string("usb123\tdevice\n"):"")+(online?dest+"\tdevice\n":"");
        if (args[0]=="connect") { online=true; return ""; }
        if (args[0]=="disconnect") { online=false; return ""; }
        if (args[2]=="tcpip") { ++tcp; return ""; }
        if (args[2]=="usb") { ++restored; online=false; return ""; }
        auto cmd=args.back();
        if (cmd=="cmd wifi status") return same?"BSSID: ab:cd:12:34:56:78":"BSSID: ab:cd:12:34:56:99";
        if (cmd=="ip -4 -o addr show") return "1: tun0 inet 10.0.0.1/24\n2: wlan0 inet 192.168.1.8/24";
        if (cmd=="getprop ro.serialno") return (args[1]==dest && !match)?"other":"serial";
        if (cmd=="getprop service.adb.tcp.port") return tcp?"5555":"-1";
        throw std::runtime_error(cmd);
    };
    {
        std::string list="offline1 offline\nunauthorized1 unauthorized\n";
        Link startup(file,[&](std::vector<std::string> args) {
            if (args.front()=="devices") return list;
            return mock(args);
        });
        if (!startup.update("").selected.empty()) return 14;
        list+=dest+" device\n192.168.1.9:5555 device\nusb123 device\n";
        if (startup.update("").selected!="usb123") return 15;
        if (startup.update(dest).selected!=dest || startup.update(dest).selected!=dest) return 16;
        list=dest+" device\n192.168.1.9:5555 device\n";
        if (startup.update("").selected!=dest || tcp || online) return 17;
    }
    Link link(file,mock);
    if (lan("8.8.8.8") || lan("10.0.0.1.") || lan("10.0.0.256") || !lan("172.31.2.1")) return 1;
    if (link.update("usb123",Remember).notice!=NeedTrust || tcp || online) return 2;
    if (link.update("usb123",ReadIP).ip!="192.168.1.8") return 3;
    auto r=link.update("usb123",Remember,"","5555",true);
    if (r.notice!=Ready || !r.remembered || !online || tcp!=1) return 4;
    Link next(file,mock);
    if (next.update("").notice!=Ready) return 5;
    wired=false;
    if (next.update("usb123").selected!=dest) return 6;
    wired=true;
    if (next.update(dest).selected!="usb123") return 7;
    same=false;
    if (next.update("usb123").notice!=Changed || !restored || online) return 8;
    same=true; match=false;
    if (next.update("usb123",Direct,"192.168.1.8","5555",true).notice!=Mismatch || online) return 9;
    if (next.update("usb123",USB).notice!=Restored || fs::exists(file)) return 10;
    match=true;
    if (next.update("usb123",Once,"","5555",true).notice!=Ready || fs::exists(file)) return 11;
    wired=false;
    if (next.update("usb123").selected!=dest || next.update(dest,USB).notice!=Restored) return 12;
    wired=true;
    if (next.update(dest).selected!="usb123") return 13;
    std::cout<<"USB, LAN, trusted network, identity mismatch, restore passed\n";
}
