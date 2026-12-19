#pragma once
#include <json.hpp>
#include <sstream>
#include <set>
#include "file_tools.hpp"
#include <picosha2.h>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib,"winhttp.lib")
#endif

namespace preferences {
inline constexpr auto defaults="C X V A H +N";
inline std::vector<std::string> keys(std::string value) {
    std::istringstream in(value);
    std::set<std::string> unique;
    std::vector<std::string> result;
    for (std::string key;in>>key;) {
        if (key.size()!=1 && (key.size()!=2 || key.front()!='+')) return {};
        auto &c=key.back();
        if (c>='a' && c<='z') c-=32;
        if (c<'A'||c>'Z'||!unique.insert(key).second) return {};
        result.push_back(key);
    }
    return result.size()==6?result:std::vector<std::string>{};
}
struct Version {
    std::array<unsigned,3> core{};
    std::vector<std::string> pre;
    static Version parse(std::string tag) {
        if (tag.starts_with('v') || tag.starts_with('V')) tag.erase(0,1);
        if (tag.empty() || tag.size()>100 || tag.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-+")!=tag.npos)
            throw std::invalid_argument("tag");
        Version v;
        auto dash=tag.find('-'),plus=tag.find('+');
        auto core=tag.substr(0,std::min(dash,plus));
        std::istringstream input(core);
        std::string part;
        int i=0;
        while (std::getline(input,part,'.')) {
            if (i>2 || part.empty() || part.size()>9 || part.find_first_not_of("0123456789")!=part.npos ||
                (part.size()>1 && part[0]=='0')) throw std::invalid_argument("version");
            v.core[i++]=std::stoul(part);
        }
        if (i<2 || core.ends_with('.')) throw std::invalid_argument("version");
        if (dash<plus) {
            auto suffix=tag.substr(dash+1,plus-dash-1);
            if (suffix.empty() || suffix.ends_with('.')) throw std::invalid_argument("suffix");
            std::istringstream ids(suffix);
            while (std::getline(ids,part,'.')) {
                if (part.empty()) throw std::invalid_argument("suffix");
                v.pre.push_back(part);
            }
        }
        return v;
    }
    bool operator<(const Version &b) const {
        if (core!=b.core) return core<b.core;
        if (pre.empty()!=b.pre.empty()) return !pre.empty();
        for (size_t i=0;i<std::min(pre.size(),b.pre.size());++i) {
            auto &x=pre[i],&y=b.pre[i];
            if (x==y) continue;
            bool nx=x.find_first_not_of("0123456789")==x.npos,ny=y.find_first_not_of("0123456789")==y.npos;
            if (nx!=ny) return nx;
            if (nx && x.size()!=y.size()) return x.size()<y.size();
            return x<y;
        }
        return pre.size()<b.pre.size();
    }
};
struct Release {
    std::string tag,name,digest;
    std::string url() const { return "https://github.com/zxcvbnmnxd/Android-rootFile-debugging/releases/download/"+tag+"/"+name; }
};
inline Release select_release(const nlohmann::json &data) {
    Release r;
    try {
        r.tag=data.at("tag_name").get<std::string>();
        if (!(Version::parse("3.0.0-beta")<Version::parse(r.tag))) return {"-"};
#if defined(_WIN32) && defined(_M_X64)
        std::string suffix="-windows-x64.zip";
#elif defined(__APPLE__) && defined(__aarch64__)
        std::string suffix="-macos-arm64.tar.gz";
#elif defined(__linux__) && defined(__x86_64__)
        std::string suffix="-linux-x64.tar.gz";
#else
        std::string suffix="unsupported-platform";
#endif
        if (data.contains("assets")) for (auto &asset:data["assets"]) {
            auto name=asset.value("name","");
            if (!name.starts_with("dny-") || !name.ends_with(suffix) || name.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-_")!=name.npos) continue;
            if (!asset.contains("digest") || !asset.at("digest").is_string()) continue;
            auto digest=asset.at("digest").get<std::string>();
            if (!digest.starts_with("sha256:") || digest.size()!=71) continue;
            r.name=name; r.digest=digest.substr(7); break;
        }
        return r;
    } catch (...) { return {}; }
}
inline std::string checksum(const std::filesystem::path &p) {
    std::ifstream in(p,std::ios::binary);
    if (!in || std::filesystem::file_size(p)>512ULL*1024*1024) throw std::runtime_error("update unavailable");
    return picosha2::hash256_hex_string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
}
inline std::string update(const Release &r,std::filesystem::path base,bool install) {
    namespace fs=std::filesystem;
    if (r.name.empty() || r.digest.empty()) throw std::runtime_error("no verified package");
    base/="versions";
    fs::create_directories(base);
    auto archive=base/r.name;
    if (!install) {
        auto tmp=files::temporary_folder(base);
        struct Cleanup {fs::path p; ~Cleanup(){std::error_code ec;fs::remove_all(p,ec);}} cleanup{tmp};
        auto out=tmp/"download";
        files::run_archive({"-q","--proto","=https","--proto-redir","=https","-fsSL","--max-time","180","--max-filesize","536870912","-o",files::path_text(out),r.url()},true);
        if (checksum(out)!=r.digest) throw std::runtime_error("update checksum");
        fs::rename(out,archive);
        return files::path_text(archive);
    }
    if (checksum(archive)!=r.digest) throw std::runtime_error("update checksum");
    auto dest=base/("Dny-"+r.tag);
    if (fs::exists(dest)) throw std::runtime_error("version exists");
    auto tmp=files::temporary_folder(base);
    struct Cleanup {fs::path p; ~Cleanup(){std::error_code ec;fs::remove_all(p,ec);}} cleanup{tmp};
    files::archive_api::read(archive,tmp/"app",{});
#ifdef _WIN32
    auto exe="dny.exe";
#else
    auto exe="dny";
    for (auto file:{"dny","dny-mcp"}) fs::permissions(tmp/"app"/file,fs::perms::owner_exec,fs::perm_options::add);
#endif
    if (!fs::is_regular_file(tmp/"app"/exe)) throw std::runtime_error("unsupported layout");
    fs::rename(tmp/"app",dest);
    return files::path_text(dest/exe);
}
inline Release check_release() {
    std::string body;
    char buf[8192];
#ifdef _WIN32
    struct Internet { HINTERNET h; ~Internet(){ if (h) WinHttpCloseHandle(h); } };
    Internet session{WinHttpOpen(L"Dny/3.0",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,nullptr,nullptr,0)};
    if (!session.h) return {};
    WinHttpSetTimeouts(session.h,5000,5000,5000,5000);
    Internet conn{WinHttpConnect(session.h,L"api.github.com",443,0)};
    if (!conn.h) return {};
    Internet req{WinHttpOpenRequest(conn.h,L"GET",L"/repos/zxcvbnmnxd/Android-rootFile-debugging/releases/latest",nullptr,nullptr,nullptr,WINHTTP_FLAG_SECURE)};
    if (!req.h || !WinHttpSendRequest(req.h,nullptr,0,nullptr,0,0,0) || !WinHttpReceiveResponse(req.h,nullptr)) return {};
    DWORD n;
    while (body.size()<1048576 && WinHttpReadData(req.h,buf,sizeof buf,&n) && n) body.append(buf,n);
#else
    auto pipe=popen("curl -q -fsS --max-time 12 https://api.github.com/repos/zxcvbnmnxd/Android-rootFile-debugging/releases/latest","r");
    if (!pipe) return {};
    while (body.size()<1048576) {
        auto n=fread(buf,1,sizeof buf,pipe);
        if (!n) break;
        body.append(buf,n);
    }
    if (pclose(pipe)!=0) return {};
#endif
    auto data=nlohmann::json::parse(body,nullptr,false);
    return select_release(data);
}
}
