#pragma once
#include "terminal.hpp"
#include "file_tools.hpp"
#ifdef _WIN32
#include <shellapi.h>
#endif

namespace media {
inline bool playable(const std::string &name) {
    if (!files::valid_name(name) || name.find_last_of('.')==name.npos) return false;
    auto kind=files::kind(name);
    auto ext=name.substr(name.find_last_of('.')+1);
    return kind==2 || kind==3 || (ext.size()==3 && (ext[0]=='g'||ext[0]=='G') &&
        (ext[1]=='i'||ext[1]=='I') && (ext[2]=='f'||ext[2]=='F'));
}
inline bool launch_player(const std::filesystem::path &file,int mode,const std::string &custom,bool streaming=false) {
    namespace fs=std::filesystem;
    static constexpr const char *apps[]={"","vlc","mpv","ffplay",""};
    if (mode<1 || mode>4) return false;
    auto exe=mode==4?fs::u8path(custom):fs::path(apps[mode]);
    std::error_code ec;
    if (mode==4 && !exe.is_absolute()) return false;
#ifdef _WIN32
    if(mode!=4) {
        wchar_t player[32768]{};
        auto path=_wgetenv(L"PATH");
        auto len=path?SearchPathW(path,exe.c_str(),L".exe",32768,player,nullptr):0;
        if (len && len<32768) exe=player;
        else if (mode==1) {
            for(auto var:{L"ProgramFiles",L"ProgramFiles(x86)"}) if(auto base=_wgetenv(var)) {
                exe=fs::path(base)/"VideoLAN/VLC/vlc.exe";
                if(fs::is_regular_file(exe,ec)) break;
            }
        }
    }
    if(!exe.is_absolute() || !fs::is_regular_file(exe,ec) || _wcsicmp(exe.extension().c_str(),L".exe")) return false;
    auto cmd=L"\""+exe.wstring()+L"\" "+(mode==3?(streaming?L"-autoexit -loglevel error -protocol_whitelist http,tcp -i ":L"-autoexit -loglevel error -protocol_whitelist file -i "):L"")+L"\""+file.wstring()+L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if(!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)) return false;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);return true;
#else
#ifdef __APPLE__
    if(mode==1 || mode==2 || (mode==4 && exe.extension()==".app"))
        return terminal::launch({"/usr/bin/open","-a",mode==1?"VLC":exe.string(),file.string()});
#endif
    if(mode==3) return terminal::launch({"ffplay","-autoexit","-protocol_whitelist",streaming?"http,tcp":"file","-i",file.string()});
    return terminal::launch({exe.string(),file.string()});
#endif
}
inline bool open(const std::filesystem::path &file,int mode=0,const std::string &custom={}) {
    if (!file.is_absolute() || !playable(files::path_text(file.filename()))) return false;
    if(mode) return launch_player(file,mode,custom);
#ifdef _WIN32
    // Respect the user's default app. Only fall back if Windows can't launch it.
    auto result=reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",file.c_str(),nullptr,nullptr,SW_SHOWNORMAL));
    if (result>32) return true;
    if (result!=SE_ERR_NOASSOC && result!=SE_ERR_ASSOCINCOMPLETE) return false;
    return launch_player(file,3,{});
#elif defined(__APPLE__)
    return terminal::launch({"/usr/bin/open",file.string()});
#else
    return terminal::launch({"xdg-open",file.string()});
#endif
}
}
