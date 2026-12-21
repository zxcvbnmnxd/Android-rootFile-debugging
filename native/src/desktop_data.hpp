#pragma once
#include "jobs.hpp"
#include <picosha2.h>
#include <optional>
namespace files {
inline std::string volume(uint64_t bytes) {
    const char *units[]={"B","KiB","MiB","GiB","TiB"};
    double value=double(bytes);int i=0;
    while(value>=1024 && i<4) {value/=1024;++i;}
    std::ostringstream out;
    out<<std::fixed<<std::setprecision(i?1:0)<<value<<" "<<units[i];
    return out.str();
}
struct BinRow {std::string entry,path;int64_t kib=-1;bool folder=false;};
inline std::vector<BinRow> measure_trash(const std::string &id,const std::vector<std::string> &entries,
                                        const std::atomic_bool &closing) {
    std::vector<BinRow> result;
    std::string script;
    auto flush=[&] {
        if(script.empty()) return;
        std::istringstream data(adb::run({"-s",id,"shell","-T","su -c "+adb::quote(script)},nullptr,nullptr,25,{},&closing));
        size_t i; int type;int64_t size;
        while(data>>i>>type>>size) if(i<result.size()) {
            result[i].kib=size;
            result[i].folder=type==1;
        }
        script.clear();
    };
    for(auto &entry:entries) {
        if(closing) return {};
        auto part=bin_item(id,entry,Restore);
        if(!part.argument.starts_with(".dny-trash.") || part.argument.size()!=19) continue;
        auto index=result.size();
        result.push_back({entry,child(part.folder,part.names[0])});
        script+="f="+adb::quote(entry)+"; i="+std::to_string(index)+R"sh(
t=0; n=-1
if [ ! -L "${f%/*}" ] && { [ -e "$f" ] || [ -L "$f" ]; }; then
  if [ -d "$f" ] && [ ! -L "$f" ]; then t=1; fi
  v=$(timeout -k 1 5 du -skx "$f" 2>/dev/null) && n=${v%%[!0-9]*}
fi
echo "$i $t ${n:--1}"
)sh";
        if(script.size()>6000) flush();
    }
    flush();
    return result;
}
class ThumbCache {
    fs::path dir;
    std::mutex lock;
    std::optional<uint64_t> estimated;
public:
    explicit ThumbCache(fs::path base):dir(std::move(base)){}
    uint64_t trim(uint64_t cap=64*1024*1024,bool incremental=false) {
        std::lock_guard g(lock);
        if(incremental && estimated && *estimated<=cap)return *estimated;
        std::vector<std::pair<fs::file_time_type,fs::path>> paths;
        uint64_t total=0;
        std::error_code ec;
        if(dir.empty() || !fs::exists(dir,ec)) return 0;
        for(const auto &f:fs::directory_iterator(dir,ec))
            if(f.path().extension()==".png" && fs::is_regular_file(f.symlink_status(ec))) {
                auto bytes=f.file_size(ec);if(ec) continue;
                paths.emplace_back(f.last_write_time(ec),f.path());total+=bytes;
            }
        if(total>cap || !cap) {
            std::sort(paths.begin(),paths.end());
            for(auto &[_,path]:paths) {
                if(cap && total<=cap) break;
                auto bytes=fs::file_size(path,ec);
                if(!ec && fs::remove(path,ec)) total-=bytes;
            }
        }
        estimated=total;
        return total;
    }
    std::string get(const std::string &key) {
        if(key.empty() || dir.empty()) return {};
        std::lock_guard g(lock);
        auto path=dir/(picosha2::hash256_hex_string(key)+".png");
        std::error_code ec;
        if(!fs::is_regular_file(fs::symlink_status(path,ec)) || fs::file_size(path,ec)>1024*1024) return {};
        std::ifstream in(path,std::ios::binary);
        std::string data{std::istreambuf_iterator<char>(in),{}};
        if (!data.starts_with("\x89PNG\r\n\x1a\n")) return {};
        fs::last_write_time(path,fs::file_time_type::clock::now(),ec);
        return data;
    }
    void put(const std::string &key,const std::string &png) {
        if(key.empty() || dir.empty() || png.size()>1024*1024) return;
        std::lock_guard g(lock);
        std::error_code ec;
        fs::create_directories(dir,ec);
        auto path=dir/(picosha2::hash256_hex_string(key)+".png");
        auto tmp=path;tmp+=".tmp-"+std::to_string(std::random_device{}());
        std::ofstream out(tmp,std::ios::binary);out<<png;out.close();
        if(out) fs::rename(tmp,path,ec);
        if(!out || ec) fs::remove(tmp,ec);
        else if(estimated)*estimated+=png.size();
    }
};
}
