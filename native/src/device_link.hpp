#pragma once
#include "adb.hpp"
#include <picosha2.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <thread>

namespace link_manager {
enum Action { Poll, ReadIP, Remember, Once, Direct, USB, Forget };
enum Notice { Idle, Ready, Connected, Restored, Forgotten, Invalid, NoUSB, NoWifi, Mismatch,
              Failed, RestoreFailed, Waiting, Changed, SaveFailed, NeedTrust, Multiple, OnlyUSB };
inline const char *message(int n,bool en) {
    static const char *labels[][2]={
        {"请先连接并授权 USB 手机。","Connect an authorized USB phone."},
        {"USB + 局域网已核验，可以拔线。","USB + LAN verified. Safe to unplug."},
        {"局域网已连接。","LAN connected."},
        {"已请求恢复仅 USB，请接回数据线。","USB requested. Reconnect the cable."},
        {"已取消自动切换，手机监听未关闭。","Auto switch forgotten. TCP may still be active."},
        {"请输入局域网 IPv4 和有效端口。","Enter a private IPv4 address and valid port."},
        {"请先选择已授权的 USB 真机。","Select an authorized USB phone."},
        {"无法识别 Wi-Fi，请检查网络或使用单次连接。","Wi-Fi unavailable. Try a one-time connection."},
        {"设备身份不符，已拒绝切换。","Device mismatch. Switch refused."},
        {"连接失败，请检查授权、端口和 VPN 局域网访问权限。","Check authorization, port and VPN access to LAN."},
        {"手机可能仍在监听，请接线恢复仅 USB。","TCP may still be active. Reconnect and restore USB."},
        {"等待已信任的手机，请检查连接。","Waiting for the trusted phone."},
        {"Wi-Fi 接入点已变化，已暂停自动切换。","Access point changed. Auto switch paused."},
        {"无法更新本机信任配置。","Cannot update saved trust settings."},
        {"请先确认信任当前局域网。","Confirm that you trust this LAN."},
        {"有多个设备，请先选择。","Select one of the connected devices."},
        {"当前仅 USB，请先启用并核验局域网。","USB only. Enable and verify LAN first."}
    };
    return labels[n][en];
}
struct Result {
    std::vector<std::string> devices;
    std::string selected, ip;
    int notice = Idle, port = 5555;
    bool remembered = false;
    bool has(const std::string &s) const { return std::find(devices.begin(),devices.end(),s)!=devices.end(); }
};
inline bool usb(const std::string &id) {
    return !id.empty() && id.find(':')==id.npos && !id.starts_with("emulator-") &&
           id.find("_adb-tls-connect.")==id.npos;
}
inline bool lan(const std::string &ip) {
    std::istringstream in(ip);
    std::string part;
    int a[4]{};
    for (auto &n : a) {
        if (!std::getline(in,part,'.') || part.empty() || part.size()>3 ||
            (part.size()>1 && part.front()=='0') || part.find_first_not_of("0123456789")!=part.npos) return false;
        n=std::stoi(part);
        if (n>255) return false;
    }
    return in.eof() && (a[0]==10 || (a[0]==172 && a[1]>=16 && a[1]<=31) || (a[0]==192 && a[1]==168));
}
inline std::string digest(const std::string &text) { return picosha2::hash256_hex_string(text); }

class Link {
    struct Profile {
        std::string cable, identity, wifi;
        int port=5555;
    } profile;
    std::filesystem::path file;
    std::string cable, peer, identity;
    std::string restoring, restoreFrom;
    std::chrono::steady_clock::time_point retry{};
    using Args = std::vector<std::string>;
    std::function<std::string(Args)> execute;
    std::string run(Args args) {
        auto s=execute(std::move(args));
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    }
    void scan(Result &r) {
        std::istringstream lines(run({"devices"}));
        r.devices.clear();
        std::string line, id, state;
        while (std::getline(lines,line)) {
            std::istringstream row(line);
            if (row>>id>>state && state=="device") r.devices.push_back(id);
        }
    }
    std::string shell(const std::string &id,const std::string &cmd) {
        return run({"-s",id,"shell",cmd});
    }
    std::string identify(const std::string &id) {
        auto s=shell(id,"getprop ro.serialno");
        if (s.empty() || s=="unknown") throw Mismatch;
        return digest(s);
    }
    std::string wifi(const std::string &id) {
        auto s=shell(id,"cmd wifi status");
        std::smatch m;
        static const std::regex re(R"(\bBSSID:\s*((?:[0-9a-f]{2}:){5}[0-9a-f]{2})\b)",std::regex::icase);
        if (!std::regex_search(s,m,re)) throw NoWifi;
        auto mac=m[1].str();
        if (mac=="02:00:00:00:00:00" || mac=="00:00:00:00:00:00") throw NoWifi;
        std::transform(mac.begin(),mac.end(),mac.begin(),[](unsigned char c){return char(std::tolower(c));});
        return digest(mac);
    }
    std::string address(const std::string &id) {
        auto s=shell(id,"ip -4 -o addr show");
        static const std::regex re(R"(\d+:\s+(?:wlan|wifi|eth)\d+\s+inet\s+([\d.]+)/)");
        for (std::sregex_iterator it(s.begin(),s.end(),re),end; it!=end; ++it)
            if (lan((*it)[1])) return (*it)[1];
        throw NoWifi;
    }
    void forget() {
        profile={};
        std::error_code ec;
        std::filesystem::remove(file,ec);
        if (ec) throw SaveFailed;
    }
    void connect(Result &r,const std::string &dest,const std::string &expected) {
        bool created=!r.has(dest);
        if (created) { run({"connect",dest}); scan(r); }
        if (!r.has(dest)) throw Failed;
        auto actual=identify(dest);
        if (!expected.empty() && actual!=expected) {
            if (created) {
                run({"disconnect",dest});
                std::erase(r.devices,dest);
            }
            throw Mismatch;
        }
        peer=dest;
        identity=actual;
    }
    void enable(Result &r,const std::string &id,std::string ip,int port,bool remember,bool automatic) {
        if (!usb(id) || !r.has(id)) throw NoUSB;
        auto expected=identify(id);
        auto network=remember?wifi(id):"";
        if (automatic && (expected!=profile.identity || network!=profile.wifi)) throw Changed;
        if (ip.empty() || remember) ip=address(id);
        if (!lan(ip)) throw Invalid;
        r.ip=ip;
        auto dest=ip+":"+std::to_string(port);
        bool restart=!r.has(dest) && shell(id,"getprop service.adb.tcp.port")!=std::to_string(port);
        if (!r.has(dest)) {
            if (automatic && std::chrono::steady_clock::now()<retry) throw Waiting;
            retry=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        }
        if (restart) run({"-s",id,"tcpip",std::to_string(port)});
        try {
            for (int i=0;;++i) {
                if (restart || i) std::this_thread::sleep_for(std::chrono::milliseconds(850));
                try { connect(r,dest,expected); break; }
                catch (Notice n) { if (n!=Failed || i>=2) throw; }
            }
            if (remember && wifi(peer)!=network) throw Changed;
        } catch (...) {
            peer.clear();
            if (restart) {
                try { run({"-s",id,"usb"}); } catch (...) { throw RestoreFailed; }
            }
            throw;
        }
        cable=id;
        r.selected=r.has(id)?id:peer;
        r.notice=r.has(id)?Ready:Connected;
        if (remember && !automatic) {
            profile={digest(id),expected,network,port};
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(),ec);
            if (ec || !(std::ofstream(file)<<profile.cable<<' '<<expected<<' '<<network<<' '<<port))
                r.notice=SaveFailed;
        }
    }
public:
    explicit Link(std::filesystem::path file_, std::function<std::string(Args)> exec=[](Args a){return adb::run(std::move(a),nullptr,nullptr,7);})
        :file(std::move(file_)),execute(std::move(exec)) {
        std::ifstream in(file);
        if (!(in>>profile.cable>>profile.identity>>profile.wifi>>profile.port) ||
            profile.port<1 || profile.port>65535 || profile.cable.size()!=64 ||
            profile.identity.size()!=64 || profile.wifi.size()!=64) profile={};
    }
    Result update(std::string current,int action=Poll,std::string ip="",std::string portText="5555",bool trusted=false,
                  bool allowRestart=true) {
        Result r;
        try {
            scan(r);
            if (!restoring.empty() && action==Poll && current==restoreFrom) {
                for (const auto &id:r.devices) if (usb(id) && identify(id)==restoring) {
                    cable=id;
                    r.selected=id;
                    r.notice=OnlyUSB;
                    restoring.clear();
                    return r;
                }
                throw Waiting;
            }
            restoring.clear();
            // Only choose on initial discovery, never redirect a running session.
            if (action==Poll && current.empty()) {
                for (const auto &id:r.devices) if (usb(id)) {
                    if (current.empty()) current=id;
                    if (!profile.cable.empty() && digest(id)==profile.cable) { current=id; break; }
                }
            }
            if (r.has(current) && (current!=peer || action!=Poll)) r.selected=current;
            if (!current.empty() && current!=peer && current!=cable) {
                peer.clear(); identity.clear(); cable=usb(current)?current:"";
            }
            if (action==ReadIP) {
                if (r.selected.empty()) throw NoUSB;
                r.ip=address(current);
            } else if (action==USB || action==Forget) {
                forget();
                if (action==USB) {
                    if (r.selected.empty()) throw NoUSB;
                    auto expected=identify(current);
                    try { run({"-s",current,"usb"}); } catch (...) { throw RestoreFailed; }
                    if (usb(current)) cable=current;
                    else { restoring=expected; restoreFrom=current; r.selected.clear(); }
                    r.notice=Restored;
                } else r.notice=Forgotten;
                peer.clear(); identity.clear();
            } else if (action!=Poll) {
                if (!trusted) throw NeedTrust;
                if (portText.empty() || portText.size()>5 || portText.find_first_not_of("0123456789")!=portText.npos) throw Invalid;
                auto port=std::stoi(portText);
                if (!port || port>65535) throw Invalid;
                if (action==Direct) {
                    if (!lan(ip)) throw Invalid;
                    connect(r,ip+":"+std::to_string(port),usb(current)&&r.has(current)?identify(current):"");
                    cable.clear();
                    r.selected=peer;
                    r.notice=Connected;
                } else enable(r,current,ip,port,action==Remember,false);
                if (action!=Remember) forget();
            } else {
                if (!profile.cable.empty() && (current.empty() || (current==peer && identity==profile.identity) || digest(current)==profile.cable)) {
                    for (auto &id : r.devices) if (usb(id) && digest(id)==profile.cable) { cable=id; break; }
                    if (r.has(cable)) {
                        r.selected.clear();
                        if (identify(cable)!=profile.identity) throw Mismatch;
                        r.selected=cable;
                        if (wifi(cable)!=profile.wifi) {
                            if (!peer.empty()) { run({"-s",cable,"usb"}); peer.clear(); }
                            throw Changed;
                        }
                        if (!allowRestart && !r.has(peer)) throw OnlyUSB;
                        enable(r,cable,"",profile.port,true,true);
                    } else if (peer.empty() || !r.has(peer)) {
                        for (auto &id : r.devices) if (id.ends_with(":"+std::to_string(profile.port)) &&
                            identify(id)==profile.identity && wifi(id)==profile.wifi) {
                            peer=id; identity=profile.identity; retry={}; break;
                        }
                        if (peer.empty() && r.devices.empty()) throw Waiting;
                    }
                }
                if (!peer.empty() && r.notice!=Ready) {
                    r.selected.clear();
                    if (!r.has(peer)) {
                        if (std::chrono::steady_clock::now()<retry) throw Waiting;
                        retry=std::chrono::steady_clock::now()+std::chrono::seconds(12);
                        connect(r,peer,identity);
                    }
                    if (identify(peer)!=identity) throw Mismatch;
                    if (identity==profile.identity && !profile.wifi.empty() && wifi(peer)!=profile.wifi) {
                        run({"-s",peer,"usb"}); throw Changed;
                    }
                    r.selected=peer;
                    r.notice=Connected;
                    if (r.has(cable) && identify(cable)==identity) { r.selected=cable; r.notice=Ready; }
                } else if (r.selected.empty() && current.empty()) {
                    auto network=std::find_if(r.devices.begin(),r.devices.end(),[](const auto &id){
                        return id.find(':')!=id.npos || id.find("_adb-tls-connect.")!=id.npos;
                    });
                    if (network!=r.devices.end()) r.selected=*network;
                    else if (r.devices.size()==1) r.selected=r.devices.front();
                    else if (r.devices.size()>1) r.notice=Multiple;
                }
                if (r.notice==Idle && !r.selected.empty()) {
                    if (r.selected.find(':')!=r.selected.npos && peer.empty()) {
                        auto id=r.selected;
                        r.selected.clear();
                        identity=identify(id);
                        peer=id;
                        r.selected=id;
                    }
                    r.notice=usb(r.selected)?OnlyUSB:Connected;
                }
            }
        } catch (Notice n) { r.notice=n; }
        catch (...) { r.notice=Failed; }
        r.remembered=!profile.cable.empty();
        if (r.remembered) r.port=profile.port;
        return r;
    }
};
}
