#include "device_link.hpp"
#include <iostream>
#include <random>
using namespace link_manager;
int main() {
    namespace fs=std::filesystem;
    auto file=fs::temp_directory_path()/("dny-test-"+std::to_string(std::random_device{}()));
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
