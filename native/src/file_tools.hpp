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
inline std::vector<std::string> search(const Task &task,const std::atomic_bool *stop=nullptr,
        std::function<void(size_t,const std::string&)> report={}) {
    struct Cache{std::string id,path;std::chrono::steady_clock::time_point created;std::vector<std::string> entries;};
    static Cache stored;
    static std::mutex lock;
    bool indexed=task.indexed&&!task.regex&&!task.search_contents;
    auto lower=[](std::string s){for(char &c:s)if(c>='A'&&c<='Z')c+='a'-'A';return s;};
    auto query=lower(task.argument);
    auto matches=[&](const auto &path){return lower(path.substr(path.rfind('/')+1)).find(query)!=std::string::npos;};
    if(indexed){
        std::lock_guard guard(lock);
        if(stored.id==task.device&&stored.path==task.folder&&std::chrono::steady_clock::now()-stored.created<std::chrono::seconds(30)){
            std::vector<std::string> found;
            for(auto &path:stored.entries)if(matches(path))found.push_back(path);
            return found;
        }
    }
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
    if(indexed)filter=" -print0";
    std::vector<std::string> paths,entries;
    std::string pending;
    struct Sink:std::streambuf{
        std::function<void(const char*,size_t)> consume;
        std::streamsize xsputn(const char *p,std::streamsize n) override{consume(p,n);return n;}
    } sink;
    auto last=std::chrono::steady_clock::time_point{};
    sink.consume=[&](const char* p,size_t n){
        pending.append(p,n);size_t start=0;
        for(size_t end;(end=pending.find('\0',start))!=pending.npos;start=end+1){
            auto item=pending.substr(start,end-start);
            if(!item.starts_with("./"))continue;
            auto path=(task.folder=="/"?"":task.folder)+item.substr(1);
            try{validate_text(path);}catch(...){continue;}
            if(indexed){entries.push_back(path);if(!matches(path))continue;}
            paths.push_back(path);
            auto now=std::chrono::steady_clock::now();
            if(report && now-last>std::chrono::milliseconds(180)){report(paths.size(),path);last=now;}
        }
        pending.erase(0,start);
    };
    std::ostream output(&sink);
    adb::run({"-s",task.device,"shell","-T","su -c "+adb::quote(
        validate+"cd "+adb::quote(task.folder)+" && find . -mindepth 1"+filter+
        " 2>/dev/null | head -c 8388608")},nullptr,&output,45,{},stop);
    if(indexed){std::lock_guard guard(lock);stored={task.device,task.folder,std::chrono::steady_clock::now(),std::move(entries)};}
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
    bool gzip=task.argument.ends_with(".tar.gz")||task.argument.ends_with(".tgz");
    if(task.action==Pack && task.password.empty() && (gzip||task.argument.ends_with(".tar"))){
        std::string names;
        for(auto &s:task.names){
            if(!valid_name(s))throw std::runtime_error("invalid name");
            names+=" "+adb::quote("./"+s);
        }
        if(names.size()<12000 && adb::root(task.device,"command -v tar || :").size()){
            progress(10);
            auto script="cd "+adb::quote(task.folder)+" || exit 1; out="+adb::quote("./"+task.argument)+R"sh(
set -e
[ ! -e "$out" ] && [ ! -L "$out" ]
tmp=$(mktemp .dny-archive.XXXXXXXX)
trap 'rm -f "$tmp"' EXIT
tar )sh"+(gzip?"-czf ":"-cf ")+"\"$tmp\""+names+R"sh(
mv -nT "$tmp" "$out"
[ ! -e "$tmp" ])sh";
            adb::root(task.device,script);progress(100);return;
        }
    }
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
