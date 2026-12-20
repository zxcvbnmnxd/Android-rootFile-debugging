#pragma once
#include "jobs.hpp"
#include <cstdint>
#include <picosha2.h>

namespace files {
// Resume only a checkpoint belonging to this job. Publish only complete files.
namespace transfer_detail {
inline void stream_verified(Task &t,const std::string &name,const DownloadProgress &report,
                        const std::atomic_bool &stop,const std::atomic_bool &paused,const std::function<void(std::string)> &trashed=[](auto){}) {
    auto gate=[&] {
        while (paused && !stop) std::this_thread::sleep_for(std::chrono::milliseconds(60));
        if (stop) throw std::runtime_error("transfer cancelled");
    };
    gate();
    if(t.peer.empty() && t.overwrite && t.renamed.contains(name)){
        replace_entry(t.device,child(t.folder,name),child(t.destination,name),trashed);
        if(t.action==Move){Task old{Delete,t.device,t.folder}; execute(old,name,trashed);}
        return;
    }
    if (t.peer.empty() && t.action==Move)
        return transfer(t,name,report);
    bool replace=!t.peer.empty() && t.overwrite && t.renamed.contains(name);
    bool up=t.action==Upload,down=t.action==Download;
    auto dest=t.peer.empty()?t.device:t.peer;
    auto src=adb::quote(child(t.folder,name));
    auto local=fs::u8path(t.argument);
    auto folder=up?t.folder:t.destination;
    auto final=down ? local_child(fs::u8path(folder),name) : fs::path{};
    auto remote=down ? "" : adb::quote(child(folder,replace?name:t.target_name(name)));
    auto absent="[ ! -e "+remote+" ] && [ ! -L "+remote+" ]";
    auto allowed=replace?"[ ! -L "+remote+" ] && [ -f "+remote+" ]":absent;
    auto run=[&](const std::string &id,const std::string &cmd,const std::string *input=nullptr) {
        gate();
        return adb::run({"-s",id,"shell","-T","su -c "+adb::quote(cmd)},input,nullptr,120,{},&stop);
    };
    auto fingerprint=[&]() ->std::string {
        if (up) {
            if (fs::is_symlink(local)) throw std::runtime_error("symlink");
            if (fs::is_directory(local)) return "dir";
            // libc++ can use 128-bit file clock ticks. Keep existing checkpoint
            // strings compatible and reject timestamps that would lose precision.
            const auto ticks=fs::last_write_time(local).time_since_epoch().count();
            const auto stamp=static_cast<int64_t>(ticks);
            if (stamp!=ticks) throw std::runtime_error("file timestamp out of range");
            return std::to_string(fs::file_size(local))+":"+std::to_string(stamp);
        }
        return run(t.device,"f="+src+R"(; [ ! -L "$f" ] || exit 1
if [ -d "$f" ]; then echo dir; elif [ -f "$f" ]; then stat -c '%s:%i:%y' "$f"; else exit 1; fi)");
    };
    auto signature=fingerprint();
    auto hash=[&](const std::string &id,const std::string &q) {
        auto data=run(id,"sha256sum < "+q);
        if (data.size()<64 || data.substr(0,64).find_first_not_of("0123456789abcdef")!=data.npos)
            throw std::runtime_error("checksum failed");
        return data.substr(0,64);
    };
    if(!t.tree.empty() && !signature.starts_with("dir")) throw std::runtime_error("source type changed");
    if (signature.starts_with("dir")) {
        if (replace) run(dest,"[ ! -L "+remote+" ] && [ -d "+remote+" ]");
        // Children are copied first. Retire only the whole source tree after
        // comparing every published file, including hidden entries and empty dirs.
        auto manifest=[&](const std::string &id,const std::string &root) {
            std::map<std::string,std::string> entries;
            auto paths=run(id,"[ ! -L "+root+" ] && cd "+root+" && find . -print0");
            if (paths.empty() || paths.back()!=0) throw std::runtime_error("tree listing");
            std::istringstream lines(paths);
            for (std::string path;std::getline(lines,path,'\0');) {
                if (path==".") continue;
                if (!path.starts_with("./")) throw std::runtime_error("invalid path");
                auto q=root+"/"+adb::quote(path);
                auto value=run(id,"f="+q+R"(; [ ! -L "$f" ] || exit 1
if [ -d "$f" ]; then printf dir; elif [ -f "$f" ]; then sha256sum < "$f"; else exit 1; fi)");
                if (value!="dir") {
                    value=value.substr(0,64);
                    if (value.size()!=64 || value.find_first_not_of("0123456789abcdef")!=value.npos)
                        throw std::runtime_error("tree checksum");
                }
                entries.emplace(path,value);
            }
            return entries;
        };
        // Build a private tree and publish it only when every child succeeded.
        auto text=[](auto path) { auto s=path.u8string(); return std::string(s.begin(),s.end()); };
        std::string stage;
        bool resumed=!t.tree.empty();
        if(resumed){
            stage=t.tree;
            if(down){
                if(!fs::is_directory(fs::symlink_status(fs::u8path(stage)))) throw std::runtime_error("stage changed");
            }else run(dest,"[ -d "+adb::quote(stage)+" ] && [ ! -L "+adb::quote(stage)+" ]");
        }else if (down) stage=text(temporary_folder(final.parent_path()));
        else {
            if (!up && t.peer.empty()) {
                run(dest,"a=$(realpath "+src+") && b=$(realpath "+adb::quote(folder)+
                    ") || exit 1; case \"$b/\" in \"$a/\"*) exit 1;; esac");
            }
            auto prefix=child(folder,".dny-tree.");
            stage=run(dest,(replace?std::string{}:absent+" && ")+"mktemp -d "+adb::quote(prefix+"XXXXXXXX"));
            while (stage.ends_with('\n') || stage.ends_with('\r')) stage.pop_back();
            if (!stage.starts_with(prefix) || stage.size()!=prefix.size()+8 ||
                stage.substr(prefix.size()).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=stage.npos)
                throw std::runtime_error("unexpected staging directory");
        }
        t.tree=stage;
        auto notify=[&]{if(report)report(0,0,0);};
        notify();
        std::set<std::string> existing,expected;
        auto entries=[&]{
            std::set<std::string> result;
            if(down) for(auto &f:fs::directory_iterator(fs::u8path(stage))) result.insert(text(f.path().filename()));
            else {
                std::istringstream names(adb::list(dest,stage));
                for(std::string n;std::getline(names,n,'\0');){
                    if(n.ends_with('/'))n.pop_back();
                    if(n!="."&&n!="..")result.insert(n);
                }
            }
            return result;
        };
        if(resumed)existing=entries();
        auto local_digest=[&](const fs::path &p){
            if(!fs::is_regular_file(fs::symlink_status(p)))throw std::runtime_error("stage type changed");
            std::ifstream in(p,std::ios::binary);
            picosha2::hash256_one_by_one h;
            std::vector<char> b(262144);
            while(in){gate();in.read(b.data(),b.size());h.process(b.begin(),b.begin()+in.gcount());}
            if(!in.eof()||in.bad())throw std::runtime_error("hash failed");
            h.finish();return picosha2::get_hash_hex_string(h);
        };
        auto local_manifest=[&](const fs::path &dir){
            std::map<std::string,std::string> out;
            for(auto &e:fs::recursive_directory_iterator(dir)){
                auto u=e.path().lexically_relative(dir).generic_u8string();
                out["./"+std::string(u.begin(),u.end())]=fs::is_directory(e.symlink_status())?"dir":local_digest(e.path());
            }
            return out;
        };
        try {
            auto copy=[&](std::string entry) {
                gate();
                if (!valid_name(entry)) throw std::runtime_error("invalid entry");
                Task sub{t.action==Move?Copy:t.action,t.device,up?stage:child(t.folder,name),stage};
                sub.peer=t.peer;
                if (up) sub.argument=text(local/fs::u8path(entry));
                expected.insert(entry);
                sub.names={entry};
                if(up)sub.details={sub.argument};
                if(existing.contains(entry))return;
                if(!t.partial.empty()){
                    auto prev=Json::parse(t.partial);
                    if(prev.at(4).at(0)==entry){
                        auto old=resume(prev);
                        if(old.action!=sub.action||old.destination!=stage||old.folder!=sub.folder||old.peer.empty()!=sub.peer.empty())
                            throw std::runtime_error("changed subtask");
                        sub.stage=old.stage; sub.signature=old.signature;sub.transferred=old.transferred;sub.tree=old.tree;sub.partial=old.partial;
                    }
                }
                auto relay=[&](int percent,double speed,double seconds){
                    t.partial=snapshot(sub,0).dump();
                    if(report)report(percent,speed,seconds);
                };
                stream_verified(sub,entry,relay,stop,paused);
                t.partial.clear();notify();
            };
            std::set<std::string> names;
            if (up) {
                for (auto &f:fs::directory_iterator(local)) names.insert(text(f.path().filename()));
            } else {
                std::istringstream nodes(adb::list(t.device,child(t.folder,name)));
                for (std::string item;std::getline(nodes,item,'\0');) {
                    if (item.ends_with('/')) item.pop_back();
                    if (item!="." && item!="..") names.insert(item);
                }
            }
            if(!t.partial.empty()){
                auto name=Json::parse(t.partial).at(4).at(0).get<std::string>();
                if(!names.erase(name))throw std::runtime_error("missing source");
                copy(name);
            }
            for(auto &n:names)copy(n);
            gate();
            if(resumed){
                if(entries()!=expected)throw std::runtime_error("staging contents changed");
                auto from=up?local_manifest(local):manifest(t.device,src);
                auto to=down?local_manifest(fs::u8path(stage)):manifest(dest,adb::quote(stage));
                if(from!=to)throw std::runtime_error("tree source changed");
            }
            if (down) {
                if (fs::exists(fs::symlink_status(final))) throw std::runtime_error("target exists");
                fs::rename(fs::u8path(stage),final);
            } else {
                auto q=adb::quote(stage);
                // Verify the complete source before replacing anything. A merge
                // preserves unrelated destination entries. Never follow links.
                if (replace || t.action==Move) {
                    auto incoming=manifest(t.device,src);
                    if (incoming!=manifest(dest,q)) throw std::runtime_error("incomplete tree");
                    if (replace) {
                        auto prior=manifest(dest,remote);
                        for (const auto &[path,value]:incoming) {
                            auto existing=prior.find(path);
                            if (existing!=prior.end() && (value=="dir")!=(existing->second=="dir"))
                                throw std::runtime_error("file/directory collision");
                        }
                        Task merge{Copy,dest};
                        replace_entry(dest,stage,child(folder,name),t.backup?t.backup:trashed);
                        auto after=manifest(dest,remote);
                        for (const auto &[path,value]:incoming)
                            if (!after.contains(path) || after.at(path)!=value)
                                throw std::runtime_error("merge verification failed");
                        adb::root(dest,"rm -rf "+q);
                    }
                }
                if (!replace)
                    adb::root(dest,absent+" && mv -nT "+q+" "+remote+" && [ ! -e "+q+" ]");
                if (t.action==Move) {
                    auto target=manifest(dest,remote);
                    auto source=manifest(t.device,src);
                    if (!std::includes(target.begin(),target.end(),source.begin(),source.end()))
                        throw std::runtime_error("source retained");
                    Task trash{Delete,t.device,t.folder};
                    execute(trash,name,trashed);
                }
            }
        } catch (...) {
            throw;
        }
        t.tree.clear();t.partial.clear();
        return;
    }
    if (!t.stage.empty() && signature!=t.signature) throw std::runtime_error("source changed");
    auto size=std::stoull(signature);
    if (t.stage.empty()) {
        t.signature=signature;
        if (down) {
            auto tmp=temporary_folder(final.parent_path())/"payload";
            std::ofstream(tmp,std::ios::binary).exceptions(std::ios::failbit);
            auto s=tmp.u8string();
            t.stage.assign(s.begin(),s.end());
        } else {
            auto path=run(dest,allowed+" && mktemp "+
                               adb::quote(child(folder,".dny-part.XXXXXXXX")));
            while (path.ends_with('\n') || path.ends_with('\r')) path.pop_back();
            auto prefix=child(folder,".dny-part.");
            if (!path.starts_with(prefix) || path.size()!=prefix.size()+8 ||
                path.substr(prefix.size()).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=path.npos)
                throw std::runtime_error("unexpected staging path");
            t.stage=path;
        }
    }
    auto tmp=fs::u8path(t.stage);
    auto q=adb::quote(t.stage);
    if (down) {
        if (!fs::is_regular_file(fs::symlink_status(tmp)) || fs::file_size(tmp)<t.transferred) throw std::runtime_error("stage changed");
        fs::resize_file(tmp,t.transferred);
    } else {
        run(dest,"[ -f "+q+" ] && [ ! -L "+q+" ] && [ $(stat -c %s "+q+") -ge "+
            std::to_string(t.transferred)+" ] && truncate -s "+std::to_string(t.transferred)+" "+q);
    }
    auto start=std::chrono::steady_clock::now();
    auto base=t.transferred;
    constexpr size_t block=4*1024*1024;
    while (t.transferred<size) {
        gate();
        auto n=std::min<uint64_t>(size-t.transferred,block);
        auto read="dd if="+src+" bs=65536 count="+std::to_string((n+65535)/65536)+
            " skip="+std::to_string(t.transferred/65536)+" status=none";
        std::string data;
        if (up) {
            std::ifstream in(local,std::ios::binary);
            data.resize(n);
            if (!in.seekg(t.transferred).read(data.data(),n)) throw std::runtime_error("short input");
        } else if (down || !t.peer.empty()) {
            data=adb::run({"-s",t.device,"exec-out",adb::binary_output(read+" && printf '\\000OK'")},nullptr,nullptr,120,{},&stop);
            if (!data.ends_with(std::string_view("\0OK",3))) throw std::runtime_error("interrupted download");
            data.resize(data.size()-3);
            if (data.size()!=n) throw std::runtime_error("short read");
        }
        if (down) {
            std::ofstream out(tmp,std::ios::binary|std::ios::app);
            out.exceptions(std::ios::badbit|std::ios::failbit);
            out.write(data.data(),n); out.close();
        } else {
            if (!data.empty()) data=shell_input(data);
            run(dest,"[ ! -L "+q+" ] && "+(data.empty()?read:"base64 -d")+" >> "+q+
                " && [ $(stat -c %s "+q+") -eq "+std::to_string(t.transferred+n)+" ]",data.empty()?nullptr:&data);
        }
        t.transferred+=n;
        double speed=(t.transferred-base)/std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        if (report) report(int(99.*t.transferred/size),speed,(size-t.transferred)/speed);
    }
    gate();
    if (base) {
        auto local_hash=[&](const fs::path &path) {
            std::ifstream in(path,std::ios::binary);
            picosha2::hash256_one_by_one digest;
            std::vector<char> buffer(256*1024);
            while (in) {
                gate();
                in.read(buffer.data(),buffer.size());
                digest.process(buffer.begin(),buffer.begin()+in.gcount());
            }
            if (!in.eof() || in.bad()) throw std::runtime_error("read checksum");
            digest.finish();
            return picosha2::get_hash_hex_string(digest);
        };
        if ((up?local_hash(local):hash(t.device,src))!=(down?local_hash(tmp):hash(dest,q)))
            throw std::runtime_error("resume checksum mismatch");
    }
    if (fingerprint()!=signature) throw std::runtime_error("file changed during copy");
    if (down) {
        fs::create_hard_link(tmp,final);
        std::error_code ec;
        fs::remove(tmp,ec); fs::remove(tmp.parent_path(),ec);
    } else {
        if (!base && !t.peer.empty() && hash(t.device,src)!=hash(dest,q)) throw std::runtime_error("checksum mismatch");
        auto mode=up?"0644":(t.peer.empty()?"$(stat -c %a "+src+" | tail -c 4)":"0600");
        adb::root(dest,"[ ! -L "+q+" ] && [ $(stat -c %s "+q+") -eq "+std::to_string(size)+
            " ] && "+allowed+" && chmod "+mode+" "+q+
            (replace?std::string{}:" && mv -nT "+q+" "+remote+" && [ ! -e "+q+" ]"));
        if(replace){
            replace_entry(dest,t.stage,child(folder,name),t.backup?t.backup:trashed);
            adb::root(dest,"rm -f "+q);
        }
        if (!t.peer.empty() && t.action==Move) {
            if (fingerprint()!=signature || hash(t.device,src)!=hash(dest,remote)) throw std::runtime_error("source retained");
            Task trash{Delete,t.device,t.folder};
            execute(trash,name,trashed);
        }
    }
    t.transferred=0; t.stage.clear(); t.signature.clear();
}
} // namespace transfer_detail

inline void stream_file(Task &t,const std::string &name,const DownloadProgress &report,
                        const std::atomic_bool &stop,const std::atomic_bool &paused,
                        const std::function<void(std::string)> &trashed=[](auto){}) {
    // Verify the two transports once per top-level item, including retries.
    if (!t.peer.empty()) {
        auto physical=[](std::string s) {
            while (!s.empty() && (s.back()=='\r'||s.back()=='\n')) s.pop_back();
            return s;
        };
        auto identity=[&](const std::string &id) {
            return physical(adb::run({"-s",id,"shell","-T","getprop ro.serialno"},nullptr,nullptr,10,{},&stop));
        };
        auto a=identity(t.device),b=identity(t.peer);
        if (a.empty() || b.empty() || a==b) throw std::runtime_error("distinct devices required");
    }
    transfer_detail::stream_verified(t,name,report,stop,paused,trashed);
}
}
