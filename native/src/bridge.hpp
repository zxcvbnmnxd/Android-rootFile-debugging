#pragma once
#include "operations.hpp"
#include <fstream>
namespace android_bridge{
inline std::filesystem::path dex;
inline std::string call(std::string id,std::string cmd,std::string input=""){
    if(!std::filesystem::is_regular_file(dex))throw std::runtime_error("Android helper missing");
    std::ifstream f(dex,std::ios::binary);
    auto data=files::shell_input(std::string(std::istreambuf_iterator<char>(f),{}));
    auto script=R"sh(set -e
d=$(mktemp -d /data/local/tmp/dny.XXXXXXXX)
trap 'rm -f "$d/b.dex"; rmdir "$d"' EXIT
printf '%s' ')sh"+data+R"sh(' | base64 -d > "$d/b.dex"
chmod 400 "$d/b.dex"
CLASSPATH="$d/b.dex" app_process / DnyBridge )sh"+cmd;
    return adb::run({"-s",id,"shell","-T",script},input.empty()?nullptr:&input,nullptr,25);
}
inline std::map<std::string,std::string> icons(std::string id,std::string data){
    std::istringstream in(data);std::string cmd="icons";std::map<std::string,std::string> out;
    for(std::string pkg;std::getline(in,pkg);) {
        if(cmd.size()+pkg.size()>14000)break;
        if(admin::package(pkg))cmd+=" "+adb::quote(pkg);
    }
    if(cmd=="icons")return {};
    std::istringstream rows(call(id,cmd));
    for(std::string line;std::getline(rows,line);){
        auto split=line.find(' ');if(split==line.npos)continue;
        auto pkg=line.substr(0,split),b64=line.substr(split+1);
        if(!b64.starts_with("iVBOR")||b64.size()>80000)continue;
        std::string bytes;unsigned state=0,bits=0;
        for(char c:b64){
            auto v=std::string_view("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/").find(c);
            if(v>=64)break;
            state=state*64+unsigned(v);bits+=6;
            if(bits>=8){bits-=8;bytes+=char(state>>bits);}
        }
        out[pkg]=std::move(bytes);
    }
    return out;
}
}
