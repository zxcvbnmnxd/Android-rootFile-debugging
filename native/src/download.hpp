#pragma once
#include "operations.hpp"
#include <fstream>
#include <random>

namespace files {
namespace fs = std::filesystem;

inline fs::path temporary_folder(const fs::path &parent) {
    fs::create_directories(parent);
    std::random_device random;
    for (int i=0; i<10; ++i) {
        auto path = parent / (".dny-" + std::to_string(random()) + "-" + std::to_string(random()));
        if (fs::create_directory(path)) {
#ifndef _WIN32
            fs::permissions(path, fs::perms::owner_all);
#endif
            return path;
        }
    }
    throw std::runtime_error("cannot create download folder");
}

inline fs::path local_child(const fs::path &parent, const std::string &name) {
    if (!valid_name(name)) throw std::runtime_error("invalid file name");
    auto component = fs::u8path(name);
#ifdef _WIN32
    if (name.find_first_of("\\:*?\"<>|") != name.npos || name.ends_with(' ') || name.ends_with('.'))
        throw std::runtime_error("unsupported Windows file name");
    std::string base = name.substr(0,name.find('.'));
    for (auto &c : base) if (c >= 'a' && c <= 'z') c -= 32;
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" ||
        ((base.starts_with("COM") || base.starts_with("LPT")) && base.size()==4))
        throw std::runtime_error("reserved Windows name");
#endif
    if (component.has_parent_path() || component.has_root_path()) throw std::runtime_error("invalid path");
    auto path = parent / component;
    if (fs::exists(fs::symlink_status(path))) throw std::runtime_error("destination already exists");
    return path;
}

// Stream binary output into a private staging directory. Never follow Android symlinks.
using DownloadProgress=std::function<void(int,double,double)>;
inline void fetch(const std::string &id, const std::string &src, const fs::path &dest,
                  const DownloadProgress &report={}) {
    auto q = adb::quote(src);
    auto kind = adb::root(id, "f=" + q + R"(; [ ! -L "$f" ] || exit 1
if [ -d "$f" ]; then echo dir; elif [ -f "$f" ]; then stat -c %s "$f"; else exit 1; fi)");
    if (kind.starts_with("dir")) {
        if (!fs::create_directory(dest)) throw std::runtime_error("cannot create folder");
        std::istringstream nodes(adb::list(id,src));
        std::string name;
        while (std::getline(nodes,name,'\0')) {
            if (name.ends_with('/')) name.pop_back();
            if (name == "." || name == "..") continue;
            fetch(id,child(src,name),local_child(dest,name));
        }
        return;
    }
    auto size = std::stoull(kind);
    std::ofstream output(dest,std::ios::binary);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    auto started=std::chrono::steady_clock::now(),last=started;
    uint64_t received=0;
    auto progress=[&](size_t chunk) {
        if (!report || !size) return;
        received+=chunk;
        auto now=std::chrono::steady_clock::now();
        if (now-last<std::chrono::milliseconds(300) || received>=size) return;
        last=now;
        double speed=received/std::chrono::duration<double>(now-started).count();
        report(int(100.0*received/size),speed,(size-received)/speed);
    };
    adb::run({"-s",id,"exec-out",adb::binary_output("cat " + q + " && printf '\\000OK'")}, nullptr, &output,0,progress);
    output.close();
    std::ifstream in(dest,std::ios::binary);
    char marker[3]{};
    in.seekg(size);
    in.read(marker,3);
    if (!in || fs::file_size(dest) != size+3 || std::string_view(marker,3) != std::string_view("\0OK",3))
        throw std::runtime_error("incomplete download");
    in.close();
    fs::resize_file(dest,size);
}

inline void download(const Task &task, const std::string &name,const DownloadProgress &report={}) {
    auto folder = fs::u8path(task.destination);
    auto target = local_child(folder,name);
    auto src = child(task.folder,name);
    if (task.action == DragOut) return fetch(task.device,src,target,report);
    auto stage = temporary_folder(folder);
    try {
        fetch(task.device,src,stage/"payload",report);
        fs::copy(stage/"payload",target,fs::copy_options::recursive);
    } catch (...) {
        std::error_code ec;
        fs::remove_all(stage,ec);
        throw;
    }
    fs::remove_all(stage);
}
} // namespace files
