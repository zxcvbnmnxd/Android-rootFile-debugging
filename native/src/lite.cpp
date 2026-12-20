#include "lite.hpp"
#include "jobs.hpp"
#include "access.hpp"
#include "download.hpp"
#include "text_pages.hpp"
#include <fstream>
#include <cctype>
#include <cerrno>

namespace lite {
static std::string utf(const fs::path &p) {
    auto u=p.u8string();
    return {reinterpret_cast<const char*>(u.data()),u.size()};
}
static void write(const fs::path &path,const std::string &data) {
    std::ofstream out(path,std::ios::binary);
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.write(data.data(),data.size());
    out.close();
}
static std::string read(const fs::path &path) {
    if (!fs::is_regular_file(fs::symlink_status(path)))
        throw std::runtime_error("invalid draft");
    auto size=fs::file_size(path);
    if (size>files::limit*3) throw std::runtime_error("draft too large");
    std::string text(size,0);
    std::ifstream in(path,std::ios::binary);
    if (!in.read(text.data(),text.size()) || in.peek()!=EOF) throw std::runtime_error("short draft");
    return text;
}
std::string identity(const std::string &id) {
    try {
        auto value=adb::run({"-s",id,"shell","getprop ro.serialno"},nullptr,nullptr,6);
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
        if (!value.empty() && value!="unknown" && value.find_first_of("\r\n ")==value.npos) return value;
    } catch (...) {}
    return {};
}

struct Process {
#ifdef _WIN32
    HANDLE handle=nullptr;
    ~Process() { if (handle) CloseHandle(handle); }
    bool running() { return handle && WaitForSingleObject(handle,0)==WAIT_TIMEOUT; }
    bool start(const fs::path &exe,const fs::path &file,const fs::path &dir) {
        auto block=GetEnvironmentStringsW();
        if (!block) return false;
        std::vector<std::wstring> env;
        for (auto p=block;*p;p+=wcslen(p)+1)
            if (_wcsnicmp(p,L"LITE_USERDIR=",13)!=0 && _wcsnicmp(p,L"LITE_XL_RUNTIME=",16)!=0) env.emplace_back(p);
        FreeEnvironmentStringsW(block);
        env.push_back(L"LITE_USERDIR="+dir.wstring());
        std::sort(env.begin(),env.end(),[](auto &a,auto &b){return _wcsicmp(a.c_str(),b.c_str())<0;});
        std::wstring data;
        for (const auto &e:env) { data+=e; data.push_back(0); }
        data.push_back(0);
        auto cmd=L"\""+exe.wstring()+L"\" \""+file.wstring()+L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT|CREATE_NO_WINDOW,
                            data.data(),exe.parent_path().c_str(),&si,&pi)) return false;
        CloseHandle(pi.hThread);
        handle=pi.hProcess;
        return true;
    }
#else
    pid_t pid=-1;
    bool running() {
        if (pid<=0) return false;
        auto r=waitpid(pid,nullptr,WNOHANG);
        if (!r || (r<0 && errno==EINTR)) return true;
        pid=-1;
        return false;
    }
    bool start(const fs::path &exe,const fs::path &file,const fs::path &dir) {
        std::string program=exe.string(), path=file.string(), user="LITE_USERDIR="+dir.string();
        std::vector<char*> env;
        for (auto p=environ;*p;++p)
            if (!std::string_view(*p).starts_with("LITE_USERDIR=") && !std::string_view(*p).starts_with("LITE_XL_RUNTIME=")) env.push_back(*p);
        env.push_back(user.data()); env.push_back(nullptr);
        char *args[]={program.data(),path.data(),nullptr};
        return posix_spawn(&pid,program.c_str(),nullptr,nullptr,args,env.data())==0;
    }
#endif
};

static fs::path program(const fs::path &bundle) {
#ifdef _WIN32
    return bundle/"lite-xl.exe";
#elif defined(__APPLE__)
    std::error_code ec;
    return fs::canonical(bundle/"launcher",ec);
#else
    return bundle/"lite-xl";
#endif
}
bool Bridge::available() const {
    std::error_code ec;
    return fs::is_regular_file(program(bundle),ec) && fs::is_regular_file(bundle/"dny.lua",ec);
}

struct Session {
    fs::path dir,file;
    files::Task task{};
    std::string remote,serial;
    Process process;
    unsigned seq=1;
    bool en=false,failed=false,warned=false;
    std::chrono::steady_clock::time_point launched=std::chrono::steady_clock::now();
    std::future<bool> saving;
    fs::path snapshot() const { return dir/("save-"+std::to_string(seq)); }
    bool commit() {
        try {
            auto data=read(snapshot());
            files::validate_text(data);
            if (data.find('\0')!=data.npos || identity(task.device)!=serial) return false;
            task.argument=task.encoding==5?files::hex_bytes(data,task.original.size()):files::convert_text(data,task.encoding,true);
            if (task.argument.size()>files::limit) return false;
            auto current=files::read(task.device,remote,nullptr,true);
            if (current!=task.argument) {
                if (current!=task.original) return false;
                task.backup=[id=task.device](const std::string &old){
                    files::store_json(access_log::root()/"trash-inbox"/(access_log::nonce()+".json"),files::Json::array({id,old}));
                };
                files::save(task,remote);
                if (files::read(task.device,remote,nullptr,true)!=task.argument) return false;
            }
            task.original=task.argument;
            return true;
        } catch (...) { return false; }
    }
};

bool Bridge::open(const files::Task &t,const std::string &serial,const std::string &appearance) {
    if (!available() || serial.empty() || t.names.size()!=1 || t.truncated || t.offset) return false;
    auto s=std::make_shared<Session>();
    try {
        s->serial=serial;
        s->remote=files::child(t.folder,t.names.front());
        s->task={files::Save,t.device,t.folder};
        s->task.encoding=t.encoding;
        s->task.original=t.encoding==5?t.original:files::convert_text(t.original,s->task.encoding,true);
        s->en=appearance.starts_with("en");
        s->dir=files::temporary_folder(fs::absolute(drafts));
        auto profile=s->dir/"profile";
        fs::create_directories(profile/"plugins");
        fs::copy_file(bundle/"dny.lua",profile/"plugins/dny.lua");
        write(profile/"init.lua","local c=require 'core.config'\nc.plugins.workspace=false\nc.plugins.trimwhitespace=false\nc.plugins.treeview=false\n");
        write(profile/"appearance",appearance);
        write(profile/"target",t.device+"  "+s->remote);
        fs::create_directory(s->dir/"work");
        auto ext=utf(fs::u8path(t.names.front()).extension());
        if (ext.size()<2 || ext.size()>18 || !std::all_of(ext.begin()+1,ext.end(),[](unsigned char c){return std::isalnum(c);})) ext=".txt";
        // A phone filename must never become a Lua project configuration file.
        if(t.encoding==5){ext=".dnyhex";write(profile/"hex","1");}
        s->file=s->dir/"work"/("document"+ext);
        write(s->file,t.encoding==5?files::hex_view(t.original):t.original);
        sessions.push_back(s);
        if (s->process.start(program(bundle),s->file,profile)) return true;
        sessions.pop_back();
    } catch (...) { if (!sessions.empty() && sessions.back()==s) sessions.pop_back(); }
    std::error_code ec;
    if (!s->dir.empty()) fs::remove_all(s->dir,ec);
    return false;
}

std::vector<Event> Bridge::poll() {
    std::vector<Event> events;
    std::erase_if(sessions,[&](auto &ptr) {
        auto &s=*ptr;
        try {
            if (s.saving.valid()) {
                if (s.saving.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return false;
                bool ok=s.saving.get();
                s.failed=!ok;
                events.push_back({s.task.device,s.task.folder,ok?(s.en?"Saved to phone":"已保存到手机"):
                    (s.en?"Not synced. Draft: ":"未同步，草稿位于 ")+utf(s.file),ok});
                auto result=s.dir/("ack-"+std::to_string(s.seq));
                write(s.dir/"ack.tmp",ok?"ok":"error");
                fs::rename(s.dir/"ack.tmp",result);
                fs::remove(s.snapshot());
                ++s.seq;
            }
            if (fs::exists(s.snapshot())) {
                s.saving=std::async(std::launch::async,[&s]{return s.commit();});
                return false;
            }
            if (s.process.running()) {
                if (!s.warned && std::chrono::steady_clock::now()-s.launched>std::chrono::seconds(10)) {
                    s.warned=true;
                    if (!fs::exists(s.dir/"ready"))
                        events.push_back({{}, {},s.en?"Lite XL plugin unavailable. Local saves only.":"Lite XL 插件未响应，仅保存到本地。"});
                }
                return false;
            }
            auto data=read(s.file);
            if (!s.failed && (s.task.encoding==5?files::hex_bytes(data,s.task.original.size()):files::convert_text(data,s.task.encoding,true))==s.task.original) {
                if (!fs::exists(s.dir/"ready"))
                    events.push_back({{}, {}, s.en?"Lite XL failed to start. Disable it in Settings.":"Lite XL 启动失败，可在设置中关闭。"});
                fs::remove_all(s.dir);
            } else events.push_back({{}, {},(s.en?"Draft retained: ":"已保留草稿 ")+utf(s.file)});
            return true;
        } catch (...) {
            events.push_back({{}, {},(s.en?"Check draft: ":"请检查草稿 ")+utf(s.file)});
            return true;
        }
    });
    return events;
}

Bridge::~Bridge() {
    for (auto &s:sessions) {
        if (s->saving.valid()) s->saving.wait();
        try { write(s->dir/"closed","1"); } catch (...) {}
    }
}
}
