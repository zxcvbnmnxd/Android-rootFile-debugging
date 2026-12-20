#pragma once
#include <json.hpp>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <algorithm>
#include <vector>
#include <chrono>
#include <sstream>
#include <iomanip>
#include <random>
#include <ctime>
namespace access_log {
namespace fs=std::filesystem;
using Json=nlohmann::json;
inline fs::path root() {
#ifdef _WIN32
    if (auto p=_wgetenv(L"LOCALAPPDATA")) return fs::path(p)/"DnyManager";
    if (auto p=_wgetenv(L"USERPROFILE")) return fs::path(p)/".config/DnyManager";
#else
    auto home=std::getenv("HOME");
#ifdef __APPLE__
    if(home) return fs::path(home)/"Library/Application Support/DnyManager";
#else
    if (auto p=std::getenv("XDG_CONFIG_HOME");p && *p) return fs::path(p)/"DnyManager";
    if(home) return fs::path(home)/".config/DnyManager";
#endif
#endif
    return fs::temp_directory_path()/"DnyManager";
}
inline const std::vector<std::pair<std::string,std::string>> &tools() {
    struct Tool {const char *name,*description,*args;};
    static const std::vector<std::pair<std::string,std::string>> list=[]{
        Tool raw[]={
#include "tool_catalog.inc"
        };
        std::vector<std::pair<std::string,std::string>> out;
        for(auto &t:raw) out.emplace_back(t.name,t.description);
        return out;
    }();
    return list;
}
inline bool safe(const std::string &name) {
    static const std::set<std::string> reads={"device_info","list_dir","read_file","find_files","file_info","exists","hash_file","du","tree","read_bytes_b64","read_file_range","tail_file","grep_content","count_lines","device_status","blocks","packages","package_info","processes","net_info","logcat","screenshot","ui_panels","ui_memory","ui_bookmarks","ui_history","ui_mcp_status"};
    return reads.contains(name);
}
inline std::string nonce() {
    std::random_device r; std::ostringstream out;
    for(int i=0;i<4;++i) out<<std::hex<<std::setw(8)<<std::setfill('0')<<r();
    return out.str();
}
struct Policy {
    int mode=0;
    bool valid=true;
    std::set<std::string> denied;
    explicit Policy(const fs::path &base) {
        try {
            if(fs::exists(base/"mcp-mode.json")) {
                std::ifstream f(base/"mcp-mode.json"); mode=Json::parse(f).get<int>();
                if(mode<0 || mode>2) valid=false;
            }
            auto path=base/"mcp-disabled.json";
            if (!fs::exists(path)) return;
            std::ifstream in(path);
            auto data=Json::parse(in);
            if (!data.is_array()) throw std::runtime_error("invalid policy");
            data.get_to(denied);
        } catch (...) {valid=false;}
    }
    bool allows(const std::string &name) const {return valid && !denied.contains(name) && (mode!=1 || safe(name));}
};
inline std::vector<fs::path> records(const fs::path &base) {
    std::vector<fs::path> paths;
    std::error_code ec;
    for(auto &f:fs::directory_iterator(base/"mcp-log",ec))
        if (f.path().extension()==".log" && fs::is_regular_file(f.symlink_status(ec))) paths.push_back(f.path());
    std::sort(paths.begin(),paths.end(),std::greater<>());
    return paths;
}
struct Call {
    std::string name,source,state="error";
    std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
    ~Call() noexcept {
        try {
            using namespace std::chrono;
            auto elapsed=duration_cast<milliseconds>(steady_clock::now()-start).count();
            const auto now=system_clock::now();
            auto t=system_clock::to_time_t(now);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm,&t);
#else
            localtime_r(&t,&tm);
#endif
            static std::mutex guard;
            std::lock_guard g(guard);
            auto dir=root()/"mcp-log";
            fs::create_directories(dir);
            auto file=dir/(std::to_string(duration_cast<microseconds>(now.time_since_epoch()).count())+
                "-"+std::to_string(std::random_device{}())+".log");
            auto tmp=file;tmp+=".tmp";
            std::ofstream out(tmp);
            out.exceptions(std::ios::badbit|std::ios::failbit);
            out<<std::put_time(&tm,"%Y-%m-%d %H:%M:%S")<<"  "<<source<<"  "<<name<<"  "<<state<<"  "<<elapsed<<" ms";
            out.close();fs::rename(tmp,file);
            auto history=records(root());
            for(size_t i=300;i<history.size();++i) {std::error_code ec;fs::remove(history[i],ec);}
        } catch (...) {}
    }
};
}
