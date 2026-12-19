#pragma once
#include "download.hpp"
#include <fstream>
#ifndef _WIN32
#include <dlfcn.h>
#endif

// Optional libarchive API. Passphrases never appear on a command line.
namespace files::archive_api {
template<class R,class... Args>
R call(const char *name, Args... args) {
#ifdef _WIN32
    static auto lib=LoadLibraryExW(L"archiveint.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto fn=lib ? GetProcAddress(lib,name) : nullptr;
#else
#ifdef __APPLE__
    static auto lib=dlopen("/usr/lib/libarchive.dylib",RTLD_LAZY);
#else
    static auto lib=dlopen("libarchive.so.13",RTLD_LAZY);
#endif
    auto fn=lib ? dlsym(lib,name) : nullptr;
#endif
    if (!fn) throw std::runtime_error("libarchive unavailable");
    return reinterpret_cast<R(*)(Args...)>(fn)(args...);
}
inline void check(int code) { if (code!=0) throw std::runtime_error("libarchive failed"); }
struct Handle {
    void *p;
    const char *release;
    Handle(const char *create,const char *destroy):p(call<void*>(create)),release(destroy) {
        if (!p) throw std::bad_alloc();
    }
    ~Handle(){ try { call<int>(release,p); } catch (...) {} }
};
inline std::string bytes(const fs::path &p) {
    auto s=p.generic_u8string();
    return {s.begin(),s.end()};
}
inline std::vector<std::string> read(const fs::path &src,const fs::path &dest,const std::string &password,
        const std::string &only={},const std::function<void(int)> &progress={}) {
    Handle h("archive_read_new","archive_read_free");
    auto a=h.p;
    check(call<int>("archive_read_support_filter_all",a));
    check(call<int>("archive_read_support_format_all",a));
    if (!password.empty()) check(call<int>("archive_read_add_passphrase",a,password.c_str()));
#ifdef _WIN32
    check(call<int>("archive_read_open_filename_w",a,src.c_str(),size_t(65536)));
#else
    check(call<int>("archive_read_open_filename",a,src.c_str(),size_t(65536)));
#endif
    if (!dest.empty() && !fs::create_directory(dest)) throw std::runtime_error("output exists");
    std::vector<std::string> names;
    bool extracted=false;
    int previous=35;
    auto total=std::max<uintmax_t>(1,fs::file_size(src));
    void *entry=nullptr;
    for (;;) {
        auto rc=call<int>("archive_read_next_header",a,&entry);
        if (rc==1) break;
        check(rc);
        auto path=call<const char*>("archive_entry_pathname_utf8",entry);
        if (!path || names.size()>=100000) throw std::runtime_error("invalid archive");
        validate_text(path);
        names.emplace_back(path);
        if (dest.empty() || (!only.empty() && only!=path)) { check(call<int>("archive_read_data_skip",a)); continue; }
        if (!only.empty() && extracted) throw std::runtime_error("duplicate path");
        extracted=true;
        auto rel=fs::u8path(path);
        if (rel.has_root_path() || call<const char*>("archive_entry_hardlink",entry))
            throw std::runtime_error("unsafe archive");
        auto target=dest;
        for (const auto &part:rel) if (!part.empty() && part!=".") {
            auto next=target/part;
            if (fs::is_directory(fs::symlink_status(next)) && part!="..") target=next;
            else target=local_child(target,bytes(part));
        }
        int type=call<int>("archive_entry_filetype",entry);
        if (type==0040000) { fs::create_directories(target); continue; }
        if (type!=0100000 || fs::exists(target)) throw std::runtime_error("unsafe entry");
        fs::create_directories(target.parent_path());
        std::ofstream out(target,std::ios::binary);
        out.exceptions(std::ios::failbit|std::ios::badbit);
        char buf[65536];
        for (;;) {
            auto n=call<std::ptrdiff_t>("archive_read_data",a,static_cast<void*>(buf),sizeof buf);
            if (n<0) throw std::runtime_error("archive data");
            if (!n) break;
            out.write(buf,n);
            if (progress) {
                auto used=call<int64_t>("archive_filter_bytes",a,-1);
                int p=35+int(std::clamp(49.0*used/total,0.,49.));
                if (p>previous) progress(previous=p);
            }
        }
        out.close();
    }
    if (!only.empty() && !extracted) throw std::runtime_error("entry missing");
    return names;
}
inline void zip(const fs::path &folder,const fs::path &output,const std::string &password,const std::function<void(int)> &progress) {
    Handle h("archive_write_new","archive_write_free");
    auto a=h.p;
    auto ext=output.extension().string();
    for (auto &c:ext) c=char(std::tolower(static_cast<unsigned char>(c)));
    if (ext==".zip") {
        check(call<int>("archive_write_set_format_zip",a));
        if (!password.empty()) {
            check(call<int>("archive_write_set_options",a,"zip:encryption=aes256"));
            check(call<int>("archive_write_set_passphrase",a,password.c_str()));
        }
    } else {
        if (!password.empty()) throw std::runtime_error("password only supported for ZIP");
        check(call<int>("archive_write_set_format_pax_restricted",a));
        if (ext==".tgz" || ext==".gz") check(call<int>("archive_write_add_filter_gzip",a));
    }
#ifdef _WIN32
    check(call<int>("archive_write_open_filename_w",a,output.c_str()));
#else
    check(call<int>("archive_write_open_filename",a,output.c_str()));
#endif
    uintmax_t total=1,done=0;
    for (auto &f:fs::recursive_directory_iterator(folder)) if (f.is_regular_file()) total+=f.file_size();
    int prev=35;
    for (auto &f:fs::recursive_directory_iterator(folder)) {
        auto name=bytes(f.path().lexically_relative(folder));
        auto dir=f.is_directory();
        auto e=call<void*>("archive_entry_new");
        if (!e) throw std::bad_alloc();
        struct Entry {void *e; ~Entry(){ call<void>("archive_entry_free",e); }} guard{e};
#ifdef _WIN32
        call<void>("archive_entry_copy_pathname_w",e,fs::u8path(name).c_str());
#else
        call<void>("archive_entry_set_pathname",e,name.c_str());
#endif
        call<void>("archive_entry_set_filetype",e,dir?0040000:0100000);
        call<void>("archive_entry_set_perm",e,dir?0755:0644);
        call<void>("archive_entry_set_size",e,int64_t(dir?0:f.file_size()));
        check(call<int>("archive_write_header",a,e));
        if (dir) continue;
        std::ifstream in(f.path(),std::ios::binary);
        char buf[65536];
        while (in.read(buf,sizeof buf) || in.gcount()) {
            auto n=size_t(in.gcount());
            if (call<std::ptrdiff_t>("archive_write_data",a,static_cast<const void*>(buf),n)!=std::ptrdiff_t(n))
                throw std::runtime_error("zip write");
            done+=n;
            int p=35+int(49*done/total);
            if (p!=prev) progress(prev=p);
        }
        if (!in.eof()) throw std::runtime_error("zip input");
    }
    check(call<int>("archive_write_close",a));
}
}
