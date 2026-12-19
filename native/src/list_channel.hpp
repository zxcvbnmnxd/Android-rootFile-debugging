#pragma once
#include "adb.hpp"
#include <random>
#ifdef _WIN32
#include <winsock2.h>
#pragma comment(lib,"ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#endif

namespace adb {
// One read-only listing session per pane. The ADB server stays on loopback.
class ListChannel {
#ifdef _WIN32
    using Socket=SOCKET;
    static constexpr auto invalid=INVALID_SOCKET;
#else
    using Socket=int;
    static constexpr auto invalid=-1;
#endif
    Socket fd=invalid;
    std::string device;
    void reset() {
        if (fd==invalid) return;
#ifdef _WIN32
        closesocket(fd);
#else
        close(fd);
#endif
        fd=invalid;
    }
    void write_all(std::string_view v) {
        while (!v.empty()) {
#ifdef __linux__
            int flags=MSG_NOSIGNAL;
#else
            int flags=0;
#endif
            auto n=send(fd,v.data(),int(v.size()),flags);
            if (n<=0) throw std::runtime_error("adb send");
            v.remove_prefix(n);
        }
    }
    std::string receive(size_t count) {
        std::string s(count,0);
        for (size_t i=0;i<count;) {
            auto n=recv(fd,s.data()+i,int(count-i),0);
            if (n<=0) throw std::runtime_error("adb read");
            i+=n;
        }
        return s;
    }
    void service(std::string name) {
        if (name.size()>65535) throw std::runtime_error("invalid service");
        char size[5];
        snprintf(size,sizeof size,"%04x",unsigned(name.size()));
        write_all(size+name);
        if (receive(4)!="OKAY") throw std::runtime_error("adb service");
    }
    void open(const std::string &id) {
        reset();
#ifdef _WIN32
        static bool ready=[] { WSADATA data{}; return WSAStartup(MAKEWORD(2,2),&data)==0; }();
        if (!ready) throw std::runtime_error("winsock");
        DWORD timeout=6000;
#else
        timeval timeout{6,0};
#endif
        fd=socket(AF_INET,SOCK_STREAM,0);
#ifdef __APPLE__
        int yes=1; setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof yes);
#endif
        for (int opt:{SO_RCVTIMEO,SO_SNDTIMEO})
            setsockopt(fd,SOL_SOCKET,opt,reinterpret_cast<const char*>(&timeout),sizeof timeout);
        sockaddr_in addr{};
        addr.sin_family=AF_INET; addr.sin_port=htons(5037); addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if (connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)) throw std::runtime_error("adb connect");
        service("host:transport:"+id);
        service("shell,v2,raw:su -c sh");
        device=id;
    }
public:
    ~ListChannel(){ reset(); }
    std::string list(const std::string &id,const std::string &path,bool enabled=true) {
        if (enabled && !std::getenv("ADB_SERVER_SOCKET") && !std::getenv("ANDROID_ADB_SERVER_PORT")) try {
            if (device!=id || fd==invalid) open(id);
            auto marker="DNY"+std::to_string(std::random_device{}())+std::to_string(std::random_device{}());
            auto cmd="(\n"+listing_script(path)+"\n) </dev/null && printf '"+marker+"Y' || printf '"+marker+"N'\n";
            std::string frame(5,0);
            for (int i=0;i<4;++i) frame[i+1]=char(cmd.size()>>(8*i));
            write_all(frame+cmd);
            std::string result;
            for (;;) {
                auto header=receive(5);
                size_t n=0;
                for (int i=4;i>0;--i) n=256*n+static_cast<unsigned char>(header[i]);
                if (n>1048576 || header[0]==3 || result.size()>64*1024*1024) throw std::runtime_error("adb packet");
                auto data=receive(n);
                if (header[0]!=1) continue;
                result+=data;
                if (result.ends_with(marker+"N")) throw std::runtime_error("listing failed");
                if (result.ends_with(marker+"Y")) {
                    result.resize(result.size()-marker.size()-1);
                    return result;
                }
            }
        } catch (...) { reset(); }
        return detailed_list(id,path);
    }
    bool connected() const { return fd!=invalid; }
};
}
