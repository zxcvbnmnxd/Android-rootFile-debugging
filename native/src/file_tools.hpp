#pragma once
#include "download.hpp"
#include <cctype>
#include <unordered_map>
#include <iomanip>

#include "archive_api.hpp"
namespace files {
// Indices match the glyphs in Pane. Folders and unknown files use their own fallback.
inline int kind(std::string name) {
    static const auto types=[] {
        std::unordered_map<std::string,int> map;
        int index=0;
        for (auto group:{"jpg jpeg png bmp webp heic heif avif gif tga psd ppm pgm jfif jpe hdr pic","mp4 mkv avi mov flv webm m4v ts 3gp mpg mpeg ogv m2ts mts",
             "mp3 m4a aac wav wma ogg opus flac amr oga aiff ape mka","zip tar gz tgz bz2 xz 7z rar zst jar",
             "apk apks xapk aab","sh bash zsh fish bat cmd ps1 rc",
             "c h cpp hpp cc rs java kt kts swift js jsx tsx py rb php go css html lua smali slint qml",
             "xml json jsonc yml yaml conf ini cfg prop properties toml env plist",
             "db sqlite sqlite3 sql db3","pdf","txt md rst log doc docx odt rtf srt",
             "so bin img dex odex oat elf exe dll dat class ko wasm","ttf otf ttc woff woff2",
             "xls xlsx csv ods tsv","pem crt key cer p12 jks der"}) {
            ++index;
            std::istringstream stream(group);
            for (std::string ext;stream>>ext;) map[ext]=index;
        }
        return map;
    }();
    auto dot=name.rfind('.');
    if (dot==name.npos) return 0;
    auto suffix=name.substr(dot+1);
    for (char &c:suffix) c=char(std::tolower(static_cast<unsigned char>(c)));
    auto it=types.find(suffix);
    return it==types.end()?0:it->second;
}
inline std::string format_mode(int mode) {
    std::ostringstream out;
    out<<std::oct<<std::setfill('0')<<std::setw(3)<<mode;
    return out.str();
}
inline std::string checksum(const Task &task) {
    auto path=adb::quote(child(task.folder,task.names.front()));
    auto output=adb::root(task.device,"[ -f "+path+" ] && [ ! -L "+path+" ] && md5sum < "+path+" && sha256sum < "+path);
    std::istringstream in(output);
    std::string md5,rest,sha;
    in>>md5; std::getline(in,rest); in>>sha;
    if (md5.size()!=32 || sha.size()!=64) throw std::runtime_error("Invalid digest");
    return "MD5\n"+md5+"\n\nSHA-256\n"+sha;
}
inline std::vector<std::string> search(const Task &task,const std::atomic_bool *stop=nullptr) {
    std::string pattern;
    for (char c:task.argument) {
        if (c=='[' || c==']' || c=='\\') pattern+='\\';
        pattern+=c;
    }
    auto arg=adb::quote(task.argument);
    std::string filter=task.search_contents ?
        " -type f -exec grep -IlZ"+std::string(task.regex?"E":"F")+" -e "+arg+" {} +" :
        task.regex ? " -print0 2>/dev/null | grep -izZE -e "+arg :
        " -iname "+adb::quote("*"+pattern+"*")+" -print0";
    auto validate=task.regex ? "printf '' | grep -E -e "+arg+" 2>/dev/null; [ $? -lt 2 ] || exit 1; " : "";
    auto data=adb::run({"-s",task.device,"shell","-T","su -c "+adb::quote(
        validate+"cd "+adb::quote(task.folder)+" && find . -mindepth 1"+filter+
        " 2>/dev/null | head -c 8388608")},nullptr,nullptr,45,{},stop);
    std::vector<std::string> paths;
    size_t i=0;
    while (i<data.size()) {
        auto n=data.find('\0',i);
        if (n==std::string::npos) break;
        auto item=data.substr(i,n-i);
        if (item.starts_with("./")) paths.push_back((task.folder=="/"?"":task.folder)+item.substr(1));
        i=n+1;
    }
    return paths;
}

// Invoke the system libarchive frontend directly; never pass user paths to a host shell.
inline void run_archive(std::vector<std::string> args,bool curl=false) {
#ifdef _WIN32
    wchar_t sys[MAX_PATH]{};
    auto length=GetSystemDirectoryW(sys,MAX_PATH);
    if (!length || length>=MAX_PATH) throw std::runtime_error("System directory unavailable");
    auto exe=fs::path(sys)/(curl?L"curl.exe":L"tar.exe");
    std::wstring command=exe.filename().wstring();
    for (auto &arg:args) {
        if (arg.find('"')!=arg.npos || arg.ends_with('\\')) throw std::runtime_error("Invalid argument");
        command+=L" \""+fs::u8path(arg).wstring()+L"\"";
    }
    STARTUPINFOW info{};
    info.cb=sizeof(info);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&info,&process))
        throw std::runtime_error("Cannot launch tar.exe");
    WaitForSingleObject(process.hProcess,INFINITE);
    DWORD status=1;
    GetExitCodeProcess(process.hProcess,&status);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
#else
#ifdef __APPLE__
    args.insert(args.begin(),curl?"/usr/bin/curl":"/usr/bin/tar");
#else
    args.insert(args.begin(),curl?"curl":"bsdtar");
#endif
    std::vector<char*> argv;
    for (auto &a:args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid,argv[0],nullptr,nullptr,argv.data(),environ))
        throw std::runtime_error("bsdtar unavailable");
    int status;
    while (waitpid(pid,&status,0)<0) if (errno!=EINTR) throw std::runtime_error("waitpid");
#endif
    if (status) throw std::runtime_error("Archive failed");
}
inline std::string path_text(const fs::path &path) {
    auto s=path.u8string();
    return {s.begin(),s.end()};
}
inline void pack(const fs::path &input,const fs::path &output) {
    auto out=path_text(output);
    std::string suffix=out;
    for (auto &c:suffix) c=char(std::tolower(static_cast<unsigned char>(c)));
    std::vector<std::string> args;
    if (suffix.ends_with(".zip")) args={"-cf",out,"--format","zip"};
    else if (suffix.ends_with(".tar")) args={"-cf",out};
    else if (suffix.ends_with(".tar.gz") || suffix.ends_with(".tgz")) args={"-czf",out};
    else throw std::runtime_error("Unsupported archive format");
    args.insert(args.end(),{"-C",path_text(input),"."});
    run_archive(args);
}
inline void unpack(const fs::path &source,const fs::path &folder) {
    if (!fs::create_directory(folder)) throw std::runtime_error("Target exists");
    run_archive({"-xkf",path_text(source),"--no-same-owner","--no-same-permissions","-C",path_text(folder)});
    for (const auto &file:fs::recursive_directory_iterator(folder)) {
        auto type=file.symlink_status();
        if (!fs::is_directory(type) && (!fs::is_regular_file(type) || fs::hard_link_count(file.path())!=1))
            throw std::runtime_error("Unsupported archive entry");
    }
}
inline std::vector<std::string> archive_entries(const Task &task) {
    auto tmp=temporary_folder(fs::temp_directory_path());
    struct Cleanup { fs::path p; ~Cleanup(){ std::error_code ec; fs::remove_all(p,ec); } } cleanup{tmp};
    fetch(task.device,child(task.folder,task.names.at(0)),tmp/"input");
    return archive_api::read(tmp/"input",{}, {});
}
inline void archive(const Task &task,const std::function<void(int)> &progress=[](int){}) {
    if (!valid_name(task.argument) || task.names.empty()) throw std::runtime_error("Invalid archive");
    auto tmp=temporary_folder(fs::temp_directory_path());
    struct Cleanup { fs::path p; ~Cleanup(){ std::error_code ec; fs::remove_all(p,ec); } } cleanup{tmp};
    auto input=tmp/"input", output=tmp/"output";
    fs::create_directory(input); fs::create_directory(output);
    auto target=local_child(output,task.argument);
    if (task.action==Pack) {
        int done=0;
        for (auto &name:task.names) {
            fetch(task.device,child(task.folder,name),local_child(input,name));
            progress(int(35*++done/task.names.size()));
        }
        archive_api::zip(input,target,task.password,progress);
    } else {
        auto src=input/"source";
        fetch(task.device,child(task.folder,task.names.front()),src);
        progress(35);
        archive_api::read(src,target,task.password,task.original,progress);
    }
    progress(85);
    adb::upload(task.device,path_text(target),task.folder,task.argument,[](const auto &){});
    progress(100);
}
}
