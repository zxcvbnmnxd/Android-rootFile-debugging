#pragma once
#include "adb.hpp"
#include <filesystem>
#include <sstream>
namespace admin {
inline bool package(const std::string &s) {
    return !s.empty() && s.size()<=255 && s.find('.')!=s.npos &&
        s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_.0123456789")==s.npos;
}
inline std::string run(int op,const std::string &id,const std::string &value,const std::string &process) {
    if (op==60) {
        auto path=std::filesystem::u8path(value);
        if(path.is_absolute()&&std::filesystem::is_directory(path)&&!std::filesystem::is_symlink(path)){
            std::vector<std::string> args={"-s",id,"install-multiple","-r"};
            for(auto &f:std::filesystem::directory_iterator(path))if(f.path().extension()==".apk"&&std::filesystem::is_regular_file(f.symlink_status())){
                auto u=f.path().u8string();args.emplace_back(u.begin(),u.end());
            }
            if(args.size()<5||adb::run(args,nullptr,nullptr,180).find("Success")==std::string::npos)throw std::runtime_error("install set");
            return "OK";
        }
        if (!path.is_absolute() || !std::filesystem::is_regular_file(path) || (path.extension()!=".apk"&&path.extension()!=".APK"))
            throw std::runtime_error("APK path");
        auto result=adb::run({"-s",id,"install","-r",value},nullptr,nullptr,180);
        if (result.find("Success")==result.npos) throw std::runtime_error("install failed");
        return "OK";
    }
    if (op==65) {
        if (value.empty() || value.size()>8 || value.find_first_not_of("0123456789")!=value.npos ||
            std::stoi(value)<=1 || process.empty()) throw std::runtime_error("invalid PID");
        // Reject reused PIDs with another name and non-app UIDs.
        adb::root(id,"p="+value+"\nname="+adb::quote(process)+R"sh(
[ "$(ps -p "$p" -o NAME= | xargs)" = "$name" ] || exit 1
uid=$(stat -c %u "/proc/$p") || exit 1
[ "$((uid % 100000))" -ge 10000 ] || exit 1
kill -TERM "$p")sh");
        return "OK";
    }
    if (!package(value) || op<61 || op>64) throw std::runtime_error("package");
    auto q=adb::quote(value);
    const char *commands[]={"pm disable-user --user ","pm enable --user ","pm clear --user ","pm uninstall --user "};
    auto result=adb::root(id,"u=$(am get-current-user) || exit 1\ncase \"$u\" in ''|*[!0-9]*) exit 1;; esac\n"+
        std::string(commands[op-61])+"\"$u\" "+q);
    if (result.find(op>=63?"Success":op==61?"disabled-user":"enabled")==result.npos)
        throw std::runtime_error("package action failed");
    return "OK";
}
}
