#pragma once
#include "operations.hpp"
#include <fstream>
namespace android_bridge{
inline std::filesystem::path dex;
inline std::string call(std::string id,std::string cmd,std::string input="",const std::atomic_bool *stop=nullptr,std::ostream *output=nullptr){
    if(!std::filesystem::is_regular_file(dex))throw std::runtime_error("Android helper missing");
    std::ifstream f(dex,std::ios::binary);
    auto data=files::shell_input(std::string(std::istreambuf_iterator<char>(f),{}));
    auto script=R"sh(set -e
d=$(mktemp -d /data/local/tmp/dny.XXXXXXXX)
trap 'rm -f "$d/b.dex"; rmdir "$d"' EXIT
printf '%s' ')sh"+data+R"sh(' | base64 -d > "$d/b.dex"
chmod 400 "$d/b.dex"
CLASSPATH="$d/b.dex" app_process / DnyBridge )sh"+cmd;
    return adb::run({"-s",id,"shell","-T",script},input.empty()?nullptr:&input,output,25,{},stop);
}
inline std::map<std::string,std::string> png_rows(const std::string &data,size_t max_size){
    std::map<std::string,std::string> out;
    std::istringstream rows(data);
    for(std::string line;std::getline(rows,line);){
        auto split=line.find(' ');if(split==line.npos)continue;
        auto pkg=line.substr(0,split),b64=line.substr(split+1);
        if(!b64.starts_with("iVBOR")||b64.size()>max_size)continue;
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
inline std::map<std::string,std::string> icons(std::string id,std::string data){
    std::istringstream in(data);std::string cmd="icons";std::map<std::string,std::string> out;
    for(std::string pkg;std::getline(in,pkg);) {
        if(cmd.size()+pkg.size()>14000)break;
        if(admin::package(pkg))cmd+=" "+adb::quote(pkg);
    }
    if(cmd=="icons")return {};
    return png_rows(call(id,cmd),80000);
}
// Process one complete response line at a time, including lines split across ADB reads.
class PreviewLines : public std::streambuf {
    std::string pending;
    std::function<void(size_t,std::string)> receive;
    std::streamsize xsputn(const char *p,std::streamsize n) override {
        pending.append(p,n);
        size_t start=0;
        for(size_t end;(end=pending.find('\n',start))!=std::string::npos;start=end+1){
            auto line=pending.substr(start,end-start);
            auto sep=line.find(' ');
            if(sep==0 || sep>3 || line.find_first_not_of("0123456789")!=sep)continue;
            auto entries=png_rows(line,400000);
            for(auto &[key,png]:entries)receive(std::stoul(key),std::move(png));
        }
        pending.erase(0,start);
        if(pending.size()>400008)pending.clear();
        return n;
    }
public:
    explicit PreviewLines(std::function<void(size_t,std::string)> f):receive(std::move(f)){}
};
inline void previews(const std::string &id,int edge,const std::vector<std::string> &paths,
                     const std::atomic_bool &stop,std::function<void(size_t,std::string)> receive){
    std::string cmd="thumbs "+std::to_string(edge);
    for(auto &path:paths)cmd+=" "+adb::quote(path);
    PreviewLines lines(std::move(receive));
    std::ostream stream(&lines);
    call(id,cmd,{},&stop,&stream);
}
}
