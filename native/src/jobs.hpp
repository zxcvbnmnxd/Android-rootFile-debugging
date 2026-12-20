#pragma once
#include "file_tools.hpp"
#include <json.hpp>
namespace files {
using Json=nlohmann::json;
inline Json load_json(const fs::path &p) {
    std::ifstream in(p,std::ios::binary);
    if (!in) return {};
    return Json::parse(in,nullptr,false);
}
inline void store_json(fs::path p,const Json &data) {
    fs::create_directories(p.parent_path());
    auto tmp=p; tmp+=".new";
    std::ofstream out(tmp,std::ios::binary);
    out.exceptions(std::ios::failbit|std::ios::badbit);
    out<<data.dump(); out.close();
    fs::rename(tmp,p);
}
inline bool transferable(int a) {return a==Upload || a==Download || a==Copy || a==Move;}
inline Json snapshot(const Task &t,size_t done) {
    auto names=t.names,paths=t.details;
    names.erase(names.begin(),names.begin()+done);
    if (t.action==Upload) paths.erase(paths.begin(),paths.begin()+done);
    return Json::array({t.action,t.device,t.folder,t.destination,names,paths,t.renamed,t.peer,t.stage,t.signature,t.transferred,t.tree,t.partial.empty()?Json(nullptr):Json::parse(t.partial),t.overwrite,t.source_id,t.target_id,t.cancelled});
}
inline Task resume(const Json &a) {
    Task t{};
    a.at(0).get_to(t.action);a.at(1).get_to(t.device);a.at(2).get_to(t.folder);
    a.at(3).get_to(t.destination);a.at(4).get_to(t.names);a.at(5).get_to(t.details);
    a.at(6).get_to(t.renamed);a.at(7).get_to(t.peer);a.at(8).get_to(t.stage);
    a.at(9).get_to(t.signature);a.at(10).get_to(t.transferred);
    if(a.size()>12){a.at(11).get_to(t.tree);if(!a.at(12).is_null())t.partial=a.at(12).is_string()?a.at(12).get<std::string>():a.at(12).dump();}
    if(a.size()>16){a.at(14).get_to(t.source_id);a.at(15).get_to(t.target_id);a.at(16).get_to(t.cancelled);}
    if(a.size()>13)a.at(13).get_to(t.overwrite);
    if(!t.tree.empty()){
        if(t.action==Download){
            auto d=fs::u8path(t.tree);
            if(d.parent_path()!=fs::u8path(t.destination)||!path_text(d.filename()).starts_with(".dny-")||
                !fs::is_directory(fs::symlink_status(d))) throw std::runtime_error("invalid local tree");
        }else{
            auto prefix=child(t.action==Upload?t.folder:t.destination,".dny-tree.");
            if(!t.tree.starts_with(prefix)||t.tree.size()!=prefix.size()+8||!valid_name(t.tree.substr(prefix.size())))
                throw std::runtime_error("invalid remote tree");
        }
    }
    if (!transferable(t.action) || t.names.empty() || !t.folder.starts_with('/') ||
        (t.action==Upload && t.details.size()!=t.names.size())) throw std::runtime_error("invalid job");
    for (auto &n:t.names) if (!valid_name(n)||!valid_name(t.target_name(n))) throw std::runtime_error("invalid job name");
    if (!t.stage.empty()) {
        if (t.action==Download) {
            auto p=fs::u8path(t.stage);
            if (p.filename()!="payload" || p.parent_path().parent_path()!=fs::u8path(t.destination) ||
                !path_text(p.parent_path().filename()).starts_with(".dny-") || fs::is_symlink(p.parent_path()))
                throw std::runtime_error("invalid download stage");
        } else {
            auto base=child(t.action==Upload?t.folder:t.destination,".dny-part.");
            if (!t.stage.starts_with(base) || t.stage.size()!=base.size()+8 || !valid_name(t.stage.substr(base.size())))
                throw std::runtime_error("invalid stage");
        }
    }
    return t;
}
struct Jobs {
    fs::path dir;
    std::vector<Task> queue;
    bool run=false;
    explicit Jobs(fs::path root):dir(root) {
        if (dir.empty()) return;
        try {
            for (auto &v:load_json(dir/"queue.json")) queue.push_back(resume(v));
        } catch (...) {}
    }
    void save() {
        if (dir.empty()) return;
        Json data=Json::array();
        for (auto &t:queue) data.push_back(snapshot(t,0));
        store_json(dir/"queue.json",data);
    }
    void checkpoint(const Task &t,size_t done) const {
        if (dir.empty()) return;
        store_json(dir/"active.json",done==t.names.size()?Json(nullptr):snapshot(t,done));
    }
};
inline Task bin_item(std::string id,std::string item,int action) {
    auto pos=item.rfind('/');
    auto path=item.substr(0,pos);
    auto parent=path.rfind('/');
    if (pos==item.npos || parent==item.npos || !item.starts_with('/') || item.find("/../")!=item.npos)
        throw std::runtime_error("bad trash path");
    Task t{action,id,parent?path.substr(0,parent):"/","",{item.substr(pos+1)}};
    t.argument=path.substr(parent+1);
    return t;
}
struct TrashIndex {
    fs::path root;
    std::mutex lock;
    std::map<std::string,std::map<std::string,int64_t>> items;
    std::map<std::string,std::string> aliases;
    void bind(const std::string &id,const std::string &physical) {
        std::lock_guard guard(lock);
        aliases[id]=physical;
        if (physical!=id && items.contains(id)) {
            items[physical].insert(items[id].begin(),items[id].end());
            items.erase(id);
            try {if(!root.empty()) store_json(root/"trash.json",items);} catch (...) {}
        }
    }
    explicit TrashIndex(fs::path p):root(p) {
        try {if (!root.empty()) load_json(root/"trash.json").get_to(items);} catch (...) {}
    }
    void record(const std::string &id,const std::string &path,bool remove=false) {
        std::lock_guard guard(lock);
        auto key=aliases.contains(id)?aliases.at(id):id;
        if (remove) items[key].erase(path); else items[key][path]=std::time(nullptr);
        if (!root.empty()) store_json(root/"trash.json",items);
    }
    std::vector<std::string> list(const std::string &id,bool expired=false) {
        std::lock_guard guard(lock);
        if(!root.empty()) {
            std::error_code ec;
            for(auto &f:fs::directory_iterator(root/"trash-inbox",ec)) try {
                if(f.path().extension()!=".json") continue;
                auto rec=load_json(f.path());auto from=rec.at(0).get<std::string>();
                auto path=rec.at(1).get<std::string>();
                if(!bin_item(from,path,Restore).argument.starts_with(".dny-trash.")) continue;
                items[aliases.contains(from)?aliases.at(from):from].try_emplace(path,std::time(nullptr));
                store_json(root/"trash.json",items); fs::remove(f.path(),ec);
            } catch(...) {}
        }
        std::vector<std::string> paths;
        for (auto &[path,time]:items[aliases.contains(id)?aliases.at(id):id]) if (!expired || time<std::time(nullptr)-30*86400) paths.push_back(path);
        return paths;
    }
};
}
