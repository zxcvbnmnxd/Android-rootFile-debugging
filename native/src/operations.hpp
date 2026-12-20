#pragma once
#include "adb.hpp"
#include <algorithm>
#include <filesystem>
#include <future>
#include <mutex>
#include <set>
#include <map>
#include <sstream>
#include <string_view>

namespace files {
enum Action { NewFile=1, NewFolder, Rename, Delete, Copy, Move, Edit, SelectAll, Clear, Save, Upload,
              Discard, Run, Inspect, ReadMode, ChangeMode, Properties = 18, Download, DragOut,
              UploadPrompt, InvertSelection, SelectFiles, SelectFolders, OpenOpposite,
              MirrorDirectory, SelectExtension, Pack=30, Unpack, Checksum, Search, Results, Digest, Symlink=42, Trash, Restore, Purge, Contents, PlayMedia=49 };

inline bool valid_name(const std::string &s) {
    return !s.empty() && s != "." && s != ".." && s.find('/') == s.npos &&
           s.find('\0') == s.npos && s.size() <= 255;
}

inline std::string child(const std::string &dir, const std::string &name) {
    if (dir.empty() || dir[0] != '/' || !valid_name(name)) throw std::runtime_error("invalid path");
    return (dir == "/" ? "" : dir) + "/" + name;
}

struct Task {
    int action;
    std::string device, folder, destination;
    std::vector<std::string> names;
    std::string argument, original;
    std::vector<std::string> details;
    bool truncated = false;
    std::string image_format;
    std::map<std::string, std::string> renamed;
    bool overwrite=false;
    bool from_clipboard=false;
    bool search_contents=false;
    bool indexed=false;
    size_t offset=0;
    bool has_more=false;
    bool recursive=false, regex=false;
    std::string uid,gid,password,peer;
    size_t page=0;
    std::string stage,signature;
    uint64_t transferred=0;
    int encoding=0;
    size_t jump=0,match=0;
    std::vector<size_t> scanned;
    std::string tree,partial,source_id,target_id;
    bool cancelled=false;
    std::function<void(std::string)> backup;
    const std::string &target_name(const std::string &name) const {
        auto it = renamed.find(name);
        return it == renamed.end() ? name : it->second;
    }
};

// Reserve original batch names first, so a generated name cannot displace another source.
inline void plan_names(Task &task, const std::set<std::string> &existing,
                       const std::set<std::string> &folders) {
    auto used = existing;
    used.insert(task.names.begin(), task.names.end());
    task.renamed.clear();
    for (const auto &name : task.names) {
        if (!existing.contains(name)) continue;
        auto dot = name.rfind('.');
        if (folders.contains(name) || dot == 0 || dot == name.npos || dot + 1 == name.size()) dot = name.size();
        for (size_t i = 1; ; ++i) {
            auto suffix = " (" + std::to_string(i) + ")";
            if (name.size() - dot + suffix.size() >= 255) dot = name.size();
            auto n = std::min(dot, 255 - suffix.size() - (name.size() - dot));
            while (n && n < name.size() && (name[n] & 0xc0) == 0x80) --n;
            auto candidate = name.substr(0,n) + suffix + name.substr(dot);
            if (used.insert(candidate).second) {
                task.renamed.emplace(name, candidate);
                break;
            }
        }
    }
}

inline constexpr size_t limit = 4 * 1024 * 1024;
inline constexpr size_t image_limit = 96 * 1024 * 1024;

inline void validate_text(const std::string &result) {
    // Do not pass invalid text bytes or embedded NULs to the UI.
    for (size_t i = 0; i < result.size();) {
        unsigned char c = result[i];
        if (c < 128) { ++i; continue; }
        size_t len = c < 194 || c > 244 ? 0 : c < 224 ? 2 : c < 240 ? 3 : 4;
        bool valid = len && i + len <= result.size();
        if (valid) {
            unsigned char b = result[i+1];
            valid = !((c == 224 && b < 160) || (c == 237 && b >= 160) ||
                      (c == 240 && b < 144) || (c == 244 && b >= 144));
            for (size_t j = 1; j < len; ++j) valid &= (result[i+j] & 192) == 128;
        }
        if (valid) i += len;
        else throw std::runtime_error("invalid UTF-8");
    }
}

inline std::string read(const std::string &id, const std::string &path, Task *preview = nullptr,bool raw=false) {
    if (preview) {
        auto suffix = path.substr(path.find_last_of('.') + 1);
        for (auto &c : suffix) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        for (auto fmt : {"heic","heif","avif","png","jpg","jpeg","bmp","gif","webp","psd","tga","ppm","pgm","jfif","jpe","hdr","pic"}) if (suffix == fmt) preview->image_format = fmt;
    }
    bool image = preview && !preview->image_format.empty();
    // exec-out keeps LF and CRLF intact on Windows but does not propagate the shell exit code.
    auto cmd = "f=" + adb::quote(path) + R"(; [ -f "$f" ] && [ ! -L "$f" ] && )";
    if (preview && preview->offset)
        cmd+="tail -c +"+std::to_string(preview->offset+1)+" \"$f\" | ";
    cmd+="head -c "+std::to_string((image ? image_limit : limit)+1);
    if (!preview || !preview->offset) cmd+=" \"$f\"";
    cmd+=R"( && printf '\000OK')";
    auto data = adb::run({"-s", id, "exec-out", adb::binary_output(cmd)});
    if (!data.ends_with(std::string_view("\0OK", 3))) throw std::runtime_error("read failed");
    data.resize(data.size() - 3);
    if (image) {
        if (data.size() > image_limit) throw std::runtime_error("image too large");
        return data;
    }
    if (preview) {
        if (preview->offset && data.empty()) throw std::runtime_error("Page unavailable");
        preview->has_more = data.size()>limit;
        preview->truncated = preview->has_more || preview->offset!=0;
    }
    if (preview && preview->has_more) {
        data.resize(limit);
        // Discard only an incomplete trailing UTF-8 code point.
        size_t pos = data.size()-1;
        while (pos && (data[pos] & 192) == 128) --pos;
        unsigned char c = data[pos];
        size_t len = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        if (pos+len > data.size()) data.resize(pos);
    }
    if (raw && data.size()<=limit) return data;
    if (data.size() > limit || data.find('\0') != data.npos)
        throw std::runtime_error("not a small text file");
    validate_text(data);
    return data;
}

// Windows adb shell can translate CRLF and Ctrl-Z on standard input.
inline std::string shell_input(std::string_view data) {
    constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size()+2)/3*4);
    unsigned bits=0;
    int n=0;
    for (unsigned char c:data) {
        bits=(bits<<8)|c;
        n+=8;
        while (n>=6) { n-=6; out+=alphabet[(bits>>n)&63]; }
    }
    if (n) out+=alphabet[(bits<<(6-n))&63];
    while (out.size()%4) out+='=';
    return out;
}

inline void save(const Task &task, const std::string &path) {
    if(task.truncated){
        Task page=task;
        if(task.argument.size()>limit || read(task.device,path,&page)!=task.original)
            throw std::runtime_error("page changed");
        auto script="f="+adb::quote(path)+"; dir="+adb::quote(task.folder)+"; begin="+std::to_string(task.offset)+
            "; bytes="+std::to_string(task.original.size())+"; input="+std::to_string(task.argument.size())+R"sh(
set -e
[ -f "$f" ] && [ ! -L "$f" ] || exit 1
stamp=$(stat -c '%i:%s:%y' "$f")
size=$(stat -c %s "$f")
tmp=$(mktemp "$dir/.dny-edit.XXXXXXXX")
trap 'rm -f "$tmp"' EXIT
cp -p "$f" "$tmp"
head -c "$begin" "$f" > "$tmp"
base64 -d >> "$tmp"
tail -c "+$((begin+bytes+1))" "$f" >> "$tmp"
[ "$(stat -c %s "$tmp")" -eq "$((size+input-bytes))" ]
[ "$(stat -c '%i:%s:%y' "$f")" = "$stamp" ]
cd "$dir"
bin=$(mktemp -d .dny-trash.XXXXXXXX)
old="$bin/${f##*/}"
mv -nT "$f" "$old"
if ! mv -nT "$tmp" "$f" || [ -e "$tmp" ]; then mv -nT "$old" "$f";exit 1;fi
printf '%s' "$bin"
)sh";
        auto data=shell_input(task.argument);
        auto bin=adb::run({"-s",task.device,"shell","-T","su -c "+adb::quote(script)},&data);
        if(task.backup && bin.size()==19 && bin.starts_with(".dny-trash."))task.backup(child(child(task.folder,bin),task.names.front()));
        return;
    }
    if (task.argument.size() > limit || read(task.device, path,nullptr,true) != task.original)
        throw std::runtime_error("file changed or too large");
    // Keep the original intact if writing fails or the transport ends early.
    auto script = "f=" + adb::quote(path) + "\nexpected=" + std::to_string(task.argument.size()) +
        "\ndir=" + adb::quote(task.folder) + R"sh(
set -e
[ -f "$f" ] && [ ! -L "$f" ] || exit 1
tmp=$(mktemp "$dir/.dny.XXXXXXXX")
trap 'rm -f "$tmp"' EXIT
cp -p "$f" "$tmp"
base64 -d > "$tmp"
[ "$(stat -c %s "$tmp")" = "$expected" ] || exit 1
)sh";
    if(task.backup)script+=R"sh(
cd "$dir"
bin=$(mktemp -d .dny-trash.XXXXXXXX)
old="$bin/${f##*/}"
mv -nT "$f" "$old"
if ! mv -nT "$tmp" "$f" || [ -e "$tmp" ];then mv -nT "$old" "$f";exit 1;fi
printf '%s' "$bin"
)sh";
    else script+=R"sh(mv -f "$tmp" "$f")sh";
    auto encoded=shell_input(task.argument);
    auto bin=adb::run({"-s", task.device, "shell", "-T", "su -c " + adb::quote(script)}, &encoded);
    if(task.backup && bin.size()==19 && bin.starts_with(".dny-trash.") && valid_name(bin))
        task.backup(child(child(task.folder,bin),path.substr(path.rfind('/')+1)));
}

inline bool valid_mode(const std::string &mode) {
    return (mode.size() == 3 || mode.size() == 4) && mode.find_first_not_of("01234567") == mode.npos;
}

inline std::vector<std::string> inspect(const std::string &id, const std::string &path, bool size) {
    std::string cmd = "f=" + adb::quote(path) +
        R"(; stat -c '%a|%A|%u|%g|%U|%G|%s|%y|%F|%i' "$f" || exit 1)";
    if (size) cmd += R"(
if [ -d "$f" ] && [ ! -L "$f" ]; then
    timeout -k 1 5 du -skx "$f" 2>/dev/null | cut -f1
fi)";
    std::istringstream data(adb::root(id, cmd));
    std::string line, field, blocks;
    std::getline(data, line);
    if (line.ends_with('\r')) line.pop_back();
    std::istringstream row(line);
    std::vector<std::string> fields;
    while (std::getline(row, field, '|')) fields.push_back(field);
    if (fields.size() != 10 || !valid_mode(fields[0]) || fields[1].empty())
        throw std::runtime_error("stat failed");
    auto bytes = fields[6] + " B";
    if (fields[1][0] == 'd') bytes = data >> blocks ? blocks + " KiB" : "—";
    return {fields[8], bytes, fields[0] + "   " + fields[1],
            fields[4] + " (" + fields[2] + ")", fields[5] + " (" + fields[3] + ")",
            fields[7].substr(0, 19), fields[9], fields[0]};
}

// Recursively merge real directories only. Never replace a directory with a file
// or traverse a link. Commit each replacement via a sibling temporary file.
inline void merge_entry(const Task &t,const std::string &src,const std::string &dst) {
    auto vars="src="+adb::quote(src)+"\ndst="+adb::quote(dst)+"\n";
    auto kind=adb::root(t.device,vars+R"sh(
[ ! -L "$src" ] && [ ! -L "$dst" ] || exit 1
a=$(realpath "$src") && parent=$(realpath "${dst%/*}/") || exit 1
b="${parent%/}/${dst##*/}"
[ "$a" != "$b" ] || exit 1
if [ -e "$dst" ]; then
    one=$(stat -c '%d:%i' "$src") && two=$(stat -c '%d:%i' "$dst") && [ "$one" != "$two" ] || exit 1
fi
if [ -d "$src" ]; then
    case "$b/" in "$a/"*) exit 1;; esac
    case "$a/" in "$b/"*) exit 1;; esac
    [ -d "$dst" ] || mkdir "$dst" || exit 1
    echo directory
else
    [ -f "$src" ] && { [ ! -e "$dst" ] || [ -f "$dst" ]; } || exit 1
    tmp=$(mktemp "${dst%/*}/.dny-copy.XXXXXXXX") || exit 1
    trap 'rm -f "$tmp"' EXIT
    cp -p "$src" "$tmp" && mv -fT "$tmp" "$dst" || exit 1
    echo file
fi)sh");
    if (kind.starts_with("directory")) {
        std::istringstream input(adb::list(t.device,src));
        for (std::string item; std::getline(input,item,'\0');) {
            if (item.ends_with('/')) item.pop_back();
            // Some Android find versions emit the starting directory even with -mindepth 1.
            if (item=="." || item=="..") continue;
            merge_entry(t,child(src,item),child(dst,item));
        }
        if (t.action==Move) adb::root(t.device,"rmdir "+adb::quote(src));
    } else if (kind.starts_with("file")) {
        if (t.action==Move) adb::root(t.device,"rm "+adb::quote(src));
    } else throw std::runtime_error("Unexpected merge result");
}

// Assemble replacements beside the target. The old tree stays intact until commit.
inline void replace_entry(const std::string &id,const std::string &src,const std::string &dst,
                          const std::function<void(std::string)> &record){
    auto slash=dst.rfind('/');
    auto dir=slash?dst.substr(0,slash):"/", leaf=dst.substr(slash+1);
    if(!valid_name(leaf)) throw std::runtime_error("invalid replacement");
    auto q=adb::quote;
    auto vars="s="+q(src)+"; d="+q(dst)+"; p="+q(dir)+"; ";
    auto tag=adb::root(id,vars+R"sh(
[ ! -L "$s" ] && [ ! -L "$d" ] || exit 1
a=$(realpath "$s") && b=$(realpath "$d") || exit 1
case "$a/" in "$b/"*) exit 1;; esac
case "$b/" in "$a/"*) exit 1;; esac
[ "$(stat -c '%d:%i' "$s")" != "$(stat -c '%d:%i' "$d")" ] || exit 1
if [ -d "$d" ]; then [ -d "$s" ] || exit 1; else [ -f "$d" ] && [ -f "$s" ] || exit 1; fi
cd "$p" && mktemp -d .dny-trash.XXXXXXXX)sh");
    while(tag.ends_with('\n')||tag.ends_with('\r'))tag.pop_back();
    if(tag.size()!=19||!tag.starts_with(".dny-trash.")||!valid_name(tag))throw std::runtime_error("invalid backup");
    auto bin=child(dir,tag),old=child(bin,leaf),fresh=child(bin,leaf=="new"?"new2":"new");
    try{
        adb::root(id,vars+"if [ -d \"$d\" ]; then cp -a \"$d\" "+q(fresh)+"; fi");
        Task clone{Copy,id};
        merge_entry(clone,src,fresh);
        record(old);
        adb::root(id,vars+"old="+q(old)+"; new="+q(fresh)+R"sh(
[ ! -L "$d" ] && mv -nT "$d" "$old" && [ ! -e "$d" ] || exit 1
if mv -nT "$new" "$d" && [ ! -e "$new" ]; then exit 0; fi
mv -nT "$old" "$d"; exit 1)sh");
    }catch(...){
        try{adb::root(id,"[ ! -L "+q(bin)+" ] && rm -rf "+q(fresh)+"; rmdir "+q(bin)+" 2>/dev/null || :");}catch(...){}
        throw;
    }
}
inline std::vector<std::string> trash_entries(const Task &t) {
    auto data=adb::root(t.device,"cd "+adb::quote(t.folder)+R"sh( || exit 1
for d in .dny-trash.????????; do
    [ -d "$d" ] && [ ! -L "$d" ] || continue
    for f in "$d"/.[!.]* "$d"/..?* "$d"/*; do
        if [ -e "$f" ] || [ -L "$f" ]; then printf '%s\0' "$f"; fi
    done
done)sh");
    std::istringstream input(data);
    std::vector<std::string> entries;
    for (std::string s;std::getline(input,s,'\0');) entries.push_back(s);
    return entries;
}

inline void execute(const Task &t, const std::string &name,
                    const std::function<void(const std::string &)> &staging = [](const auto &) {}) {
    auto src = child(t.folder, name);
    if ((t.action==Copy || t.action==Move) && t.overwrite && t.renamed.contains(name))
        return merge_entry(t,src,child(t.destination,name));
    auto q = adb::quote(src);
    switch (t.action) {
    case ChangeMode: {
        if (!valid_mode(t.argument)) throw std::runtime_error("invalid mode");
        for (auto &v:{t.uid,t.gid})
            if (!v.empty() && (v.size()>10 || v.find_first_not_of("0123456789")!=v.npos || std::stoull(v)>=4294967295ULL))
                throw std::runtime_error("invalid owner");
        auto run=[&](std::string op) {
            return t.recursive ? "find "+q+" -xdev ! -type l -exec "+op+" {} + || exit 1\n" :
                                 op+" "+q+" || exit 1\n";
        };
        std::string script="[ ! -L "+q+" ] || exit 1\n";
        if (!t.uid.empty() || !t.gid.empty()) script+=run("chown "+t.uid+(t.gid.empty()?"":":"+t.gid));
        script+=run("chmod "+t.argument);
        std::istringstream check(adb::root(t.device,script+"stat -c '%a %u %g' "+q));
        std::string mode,u,g;
        if (!(check>>mode>>u>>g) || std::stoi(mode,nullptr,8)!=std::stoi(t.argument,nullptr,8) ||
            (!t.uid.empty() && u!=t.uid) || (!t.gid.empty() && g!=t.gid)) throw std::runtime_error("permissions not applied");
        break;
    }
    case Symlink: {
        if (!t.argument.starts_with('/') || t.argument=="/" || !valid_name(t.argument.substr(t.argument.rfind('/')+1)))
            throw std::runtime_error("invalid link path");
        auto dest=adb::quote(t.argument);
        adb::root(t.device,"[ -e "+q+" ] && [ ! -e "+dest+" ] && [ ! -L "+dest+" ] && ln -sT "+q+" "+dest);
        break;
    }
    case NewFile:
        adb::root(t.device, "set -C; [ ! -L " + q + " ] && : > " + q);
        break;
    case NewFolder:
        adb::root(t.device, "mkdir " + q);
        break;
    case Delete: {
        auto bin=adb::root(t.device,"cd "+adb::quote(t.folder)+" || exit 1\nf="+adb::quote("./"+name)+R"sh(
d=$(mktemp -d .dny-trash.XXXXXXXX) || exit 1
mv -nT "$f" "$d/$f" && [ ! -e "$f" ] && [ ! -L "$f" ] && { printf '%s' "$d"; exit 0; }
rmdir "$d"; exit 1)sh");
        if (bin.starts_with(".dny-trash.") && bin.size()==19) staging(child(child(t.folder,bin),name));
        break;
    }
    case Restore:
    case Purge: {
        if (!t.argument.starts_with(".dny-trash.") || t.argument.size()!=19 || !valid_name(t.argument))
            throw std::runtime_error("invalid trash");
        auto bin=adb::quote(child(t.folder,t.argument));
        auto item=adb::quote(child(child(t.folder,t.argument),name));
        auto cmd=t.action==Restore ? "[ ! -e "+q+" ] && [ ! -L "+q+" ] && mv -nT "+item+" "+q :
                                   "rm -r "+item;
        adb::root(t.device,"[ -d "+bin+" ] && [ ! -L "+bin+" ] && "+cmd+
            " && [ ! -e "+item+" ] && [ ! -L "+item+" ] || exit 1; rmdir "+bin+" 2>/dev/null || :");
        break;
    }
    case Rename:
    case Move: {
        auto dest = child(t.destination, t.action == Rename ? t.argument : t.target_name(name));
        adb::root(t.device, "src=" + q + "\ndst=" + adb::quote(dest) + R"(
[ ! -e "$dst" ] && [ ! -L "$dst" ] || exit 1
mv -nT "$src" "$dst" && [ ! -e "$src" ] && [ ! -L "$src" ])");
        break;
    }
    case Copy: adb::copy(t.device, src, t.destination, t.target_name(name)); break;
    case Save: save(t, src); break;
    case Upload: adb::upload(t.device, t.argument, t.folder, name, staging); break;
    default: throw std::runtime_error("unsupported operation");
    }
}

// Skip polling for short operations. Progress for folders is measured by completed items.
inline void transfer(const Task &task, const std::string &name, std::function<void(int,double,double)> report) {
    if (task.action != Copy && task.action != Move && task.action != Upload)
        return execute(task, name);
    std::mutex mutex;
    std::string stage;
    auto worker = std::async(std::launch::async, [&] {
        execute(task, name, [&](const std::string &path) {
            std::lock_guard lock(mutex);
            stage = path;
        });
    });
    const auto started=std::chrono::steady_clock::now();
    while (worker.wait_for(std::chrono::milliseconds(450)) != std::future_status::ready) {
        try {
            std::string src;
            { std::lock_guard lock(mutex); src = stage; }
            if (task.overwrite && task.renamed.contains(name)) continue;
            auto dst = child(task.action == Upload ? task.folder : task.destination, task.target_name(name));
            double total = 0, written = 0;
            if (task.action == Upload) {
                if (src.empty()) continue;
                auto local=std::filesystem::u8path(task.argument);
                if (!std::filesystem::is_regular_file(local)) continue;
                total = 2.0 * std::filesystem::file_size(local);
                auto cmd = "stat -c %s " + adb::quote(src) + " 2>/dev/null; if [ -f " + adb::quote(dst) +
                           " ]; then stat -c %s " + adb::quote(dst) + "; fi";
                std::istringstream stats(adb::root(task.device, cmd));
                double copied = 0;
                stats >> written >> copied;
                written += copied;
            } else {
                src = child(task.folder, name);
                auto cmd = "[ -f " + adb::quote(src) + " ] && [ -f " + adb::quote(dst) +
                           " ] && stat -c %s " + adb::quote(src) + " " + adb::quote(dst);
                std::istringstream stats(adb::root(task.device, cmd));
                stats >> total >> written;
            }
            if (total>0 && written>0) {
                double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
                double speed=written/seconds;
                report(int(std::clamp(100*written/total,0.0,99.0)),
                       task.action==Upload?speed/2:speed,std::max(0.0,total-written)/speed);
            }
        } catch (const std::exception &) {
            // A fast rename or cleanup may remove the sampled path before stat runs.
        }
    }
    worker.get();
}
} // namespace files
