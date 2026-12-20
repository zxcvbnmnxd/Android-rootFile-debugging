#pragma once
#include "download.hpp"
#include "access.hpp"
#include "jobs.hpp"
#include <json.hpp>

namespace mcp {
std::string resize_png(const std::string &png, double scale, int max_width);
using Json = nlohmann::json;
namespace fs = std::filesystem;
struct Tool { const char *name, *description, *arguments; };
inline constexpr Tool tools[] = {
#include "tool_catalog.inc"
};
inline const Json &catalog() {
    static const Json result = [] {
        Json items = Json::array();
        for (auto &tool : tools) {
            Json props = Json::object(), required = Json::array();
            std::istringstream fields(tool.arguments);
            std::string field;
            while (fields >> field) {
                auto pos = field.find(':');
                auto name = field.substr(0,pos);
                char type = field[pos+1];
                props[name]["type"] = type=='i' ? "integer" : type=='a' ? "array" :
                    type=='b' ? "boolean" : type=='n' ? "number" : "string";
                if (type=='a') props[name]["items"] = {{"type","string"}};
                if (!field.ends_with('?')) required.push_back(name);
            }
            items.push_back({{"name",tool.name},{"description",tool.description},
                {"inputSchema",{{"type","object"},{"properties",props},{"required",required},{"additionalProperties",false}}}});
        }
        return items;
    }();
    return result;
}
inline void require(bool ok, const char *msg="Invalid argument") {
    if (!ok) throw std::runtime_error(msg);
}
inline void validate(const std::string &name, const Json &args) {
    require(args.is_object());
    for (auto &tool : catalog()) if (tool["name"] == name) {
        auto &schema = tool["inputSchema"];
        for (auto &key : schema["required"]) require(args.contains(key.get<std::string>()));
        for (auto &[key,value] : args.items()) {
            auto &kind = schema["properties"].at(key)["type"];
            if (kind == "array") {
                require(value.is_array());
                for (auto &s : value) require(s.is_string() && s.get_ref<const std::string&>().find('\0')==std::string::npos);
            } else if (kind=="string") require(value.is_string() && value.get_ref<const std::string&>().find('\0')==std::string::npos);
            else if (kind=="integer") require(value.is_number_integer() && value>=0 && value<=100000000);
            else if (kind=="boolean") require(value.is_boolean());
            else require(value.is_number());
        }
        return;
    }
    throw std::runtime_error("Unknown tool");
}
inline std::string absolute(std::string path) {
    require(path.starts_with('/') && path.find('\0')==path.npos,"Expected an absolute phone path");
    std::istringstream in(path);
    std::string part, result;
    while (std::getline(in,part,'/')) {
        if (part.empty() || part==".") continue;
        require(part!="..");
        result += "/" + part;
    }
    return result.empty() ? "/" : result;
}
inline void mutable_path(const std::string &path) {
    require(path != "/" && path != "/data" && path != "/system" && path != "/sdcard" &&
            path != "/storage" && path != "/vendor", "Protected path");
}
inline std::string screenshot_png(const std::string &id) {
    auto png=adb::run({"-s",id,"exec-out","screencap","-p"},nullptr,nullptr,25);
    require(png.starts_with("\x89PNG"),"Screenshot failed");
    return png;
}
inline Json device_call(const std::string &id, const std::string &name, const Json &a,int timeout=0) {
    auto get = [&](const char *k) { return a.at(k).get<std::string>(); };
    auto path = [&](const char *k) { return absolute(get(k)); };
    auto run = [&](const std::string &s) { return adb::run({"-s",id,"shell","-T","su -c "+adb::quote(s)},nullptr,nullptr,timeout); };
    auto change = [&](const std::string &s) { run(s); return "OK"; };
    auto q = adb::quote;
    auto p = a.contains("path") ? path("path") : "";
    auto f = q(p);
    auto offset = a.value("offset",0);
    auto limit = std::clamp(a.value("limit",a.value("max_results",200)),1,10000);
    auto page = " | sed -n '" + std::to_string(offset+1) + "," + std::to_string(offset+limit) + "p'";
    if (name=="device_info") return "device="+id+", root="+(adb::run({"-s",id,"shell","su -c 'id -u'"}).starts_with("0")?"yes":"no");
    if (name=="list_dir") {
        std::istringstream in(adb::run({"-s",id,"shell","su -c "+q("ls -la "+f)}));
        Json entries = Json::array();
        std::string line;
        while (std::getline(in,line)) {
            std::istringstream row(line);
            std::string mode, links, owner, group, date, time, file;
            long long bytes;
            if (!(row >> mode >> links >> owner >> group >> bytes >> date >> time)) continue;
            row.get(); std::getline(row,file);
            if (file.ends_with('\r')) file.pop_back();
            if (file=="." || file==".." || file.empty()) continue;
            entries.push_back({{"name",file},{"type",mode[0]=='d'?"dir":mode[0]=='l'?"link":"file"},
                {"size",bytes},{"owner",owner},{"mode",mode},{"mtime",date+" "+time}});
        }
        std::sort(entries.begin(),entries.end(),[](const Json &a,const Json &b) {
            if ((a["type"]=="dir") != (b["type"]=="dir")) return a["type"]=="dir";
            return a["name"]<b["name"];
        });
        Json selected = Json::array();
        for (int i=offset; i<int(entries.size()) && i<offset+limit; ++i) selected.push_back(entries[i]);
        return {{"path",p},{"entries",selected},{"total",entries.size()},{"offset",offset},{"limit",limit}};
    }
    if (name=="read_file" || name=="read_bytes_b64") {
        auto cap = std::clamp(a.value("max_bytes",name=="read_file"?500000:2000000),1,8000000);
        auto bytes = adb::run({"-s",id,"exec-out",adb::binary_output("head -c "+std::to_string(cap)+" "+f+" && printf '\\000OK'")});
        require(bytes.ends_with(std::string_view("\0OK",3)),"Read failed");
        bytes.resize(bytes.size()-3);
        if (name=="read_bytes_b64") return httplib::detail::base64_encode(bytes);
        return bytes;
    }
    if (name=="write_file") {
        mutable_path(p);
        auto body = get("content");
        auto tmp=run("mktemp "+q(files::child(p.rfind('/')?p.substr(0,p.rfind('/')):"/",".dny-write.XXXXXXXX")));
        while(tmp.ends_with('\n')||tmp.ends_with('\r'))tmp.pop_back();
        require(tmp.starts_with(p.substr(0,p.rfind('/')+1)+".dny-write.") && files::valid_name(tmp.substr(p.rfind('/')+1)));
        try {
            adb::run({"-s",id,"shell","-T","su -c "+q("cat > "+q(tmp))},&body);
            if(run("if [ -e "+f+" ] || [ -L "+f+" ]; then printf y; fi")=="y"){
                run("[ -f "+f+" ] && [ ! -L "+f+" ] && chmod $(stat -c %a "+f+") "+q(tmp));
                files::replace_entry(id,tmp,p,[&](auto old){
                    files::store_json(access_log::root()/"trash-inbox"/(access_log::nonce()+".json"),Json::array({id,old}));
                });
                run("rm -f "+q(tmp));
            }else run("mv -nT "+q(tmp)+" "+f+" && [ ! -e "+q(tmp)+" ]");
        }catch(...){try{run("rm -f "+q(tmp));}catch(...){}throw;}
        return "OK";
    }
    if (name=="mkdir") return change("mkdir -p "+f);
    if (name=="delete_path") {
        mutable_path(p);
        require(p.find("/.dny-trash.")==p.npos);
        if(!a.value("recursive",false))
            run("if [ -d "+f+" ] && [ ! -L "+f+" ]; then cd "+f+" && entries=$(ls -A) && [ -z \"$entries\" ]; fi");
        auto slash=p.rfind('/');
        auto folder=slash?p.substr(0,slash):"/",entry=p.substr(slash+1);
        auto bin=run("cd "+q(folder)+" && mktemp -d .dny-trash.XXXXXXXX");
        while(bin.ends_with('\n')||bin.ends_with('\r')) bin.pop_back();
        require(bin.starts_with(".dny-trash.") && bin.size()==19 && files::valid_name(bin));
        auto target=files::child(files::child(folder,bin),entry);
        auto inbox=access_log::root()/"trash-inbox"/(access_log::nonce()+".json");
        files::store_json(inbox,Json::array({id,target}));
        run("mv -nT "+f+" "+q(target)+" && [ ! -e "+f+" ] && [ ! -L "+f+" ]");
        return "OK";
    }
    if (name=="file_info") {
        auto info=files::inspect(id,p,false);
        return {{"path",p},{"type",info[0]},{"size",info[1]},{"mode",info[7]},{"owner",info[3]},
                {"group",info[4]},{"mtime",info[5]},{"inode",info[6]}};
    }
    if (name=="exists") {
        auto result=run("if [ -L "+f+" ]; then echo link; elif [ -d "+f+" ]; then echo dir; elif [ -e "+f+" ]; then echo file; fi");
        return {{"path",p},{"exists",!result.empty()},{"type",result.substr(0,result.find_first_of("\r\n"))}};
    }
    if (name=="rename" || name=="copy" || name=="move") {
        auto src=name=="rename"?p:path("src");
        mutable_path(src);
        auto dst=name=="rename"?files::child(src.substr(0,std::max<size_t>(1,src.rfind('/'))),get("new_name")):path("dst");
        if (name!="rename" && run("if [ -d "+q(dst)+" ]; then echo d; fi").starts_with("d"))
            dst=files::child(dst,src.substr(src.rfind('/')+1));
        if (name=="copy") adb::copy(id,src,dst.substr(0,std::max<size_t>(1,dst.rfind('/'))),dst.substr(dst.rfind('/')+1));
        else change("[ ! -e "+q(dst)+" ] && [ ! -L "+q(dst)+" ] && mv -nT "+q(src)+" "+q(dst));
        return dst;
    }
    if (name=="chmod") {
        mutable_path(p);
        require(files::valid_mode(get("mode")));
        return change("[ ! -L "+f+" ] && chmod "+get("mode")+" "+f);
    }
    if (name=="symlink") return change("ln -s "+q(path("target"))+" "+q(path("link_path")));
    if (name=="hash_file") {
        auto algo=a.value("algo","sha256");
        require(algo=="sha256" || algo=="md5" || algo=="sha1" || algo=="sha512");
        return run(algo+"sum "+f);
    }
    if (name=="du") return run("du -sh "+f);
    if (name=="tree") return run("find "+f+" -maxdepth "+std::to_string(std::min(20,a.value("depth",2)))+page);
    if (name=="find_files") return run("find "+q(path("root"))+" -name "+q(get("name_glob"))+page);
    if (name=="grep_content") {
        auto pattern=a.value("name_glob","");
        return run("find "+q(path("root"))+" -type f "+(pattern.empty()?"":"-name "+q(pattern))+
                   " -exec grep -Hn "+(a.value("ignore_case",false)?"-i ":"")+(a.value("fixed",false)?"-F ":"")+
                   "-e "+q(get("pattern"))+" {} +"+page);
    }
    if (name=="read_file_range") return run("sed -n '"+std::to_string(offset+1)+","+
        std::to_string(offset+(a.contains("limit")?limit:2000))+"p' "+f);
    if (name=="tail_file") return run("tail -n "+std::to_string(std::min(10000,a.value("lines",200)))+" "+f);
    if (name=="count_lines") return run("wc -l "+f);
    if (name=="archive") {
        auto out=path("out_path");
        std::string cmd="cd / && [ ! -e "+q(out)+" ] && [ ! -L "+q(out)+" ] && ";
        cmd+=(out.ends_with(".zip")?"zip -r ":out.ends_with(".tar")?"tar -cf ":"tar -czf ")+q(out);
        require(!a.at("paths").empty());
        for (auto &s : a.at("paths")) cmd+=" "+q("."+absolute(s.get<std::string>()));
        return change(cmd);
    }
    if (name=="extract") {
        auto src=path("archive_path"),dir=path("dest_dir");
        mutable_path(dir);
        auto unpack=src.ends_with(".zip")?"unzip -n "+q(src)+" -d "+q(dir):
            std::string(src.ends_with(".tar")?"tar -xf ":"tar -xzf ")+q(src)+" -C "+q(dir);
        return change("mkdir -p "+q(dir)+" && "+unpack);
    }
    if (name=="download") {
        auto dest=fs::u8path(get("local_path"));
        require(dest.is_absolute() && !fs::exists(fs::symlink_status(dest)) && !dest.filename().empty());
        auto stage=files::temporary_folder(dest.parent_path());
        try {
            files::fetch(id,path("remote"),stage/"data");
            fs::copy(stage/"data",dest,fs::copy_options::recursive);
        } catch (...) { fs::remove_all(stage); throw; }
        fs::remove_all(stage);
        return "OK";
    }
    if (name=="upload" || name=="upload_files") {
        auto paths=name=="upload"?std::vector<std::string>{get("local_path")}:a.at("local_paths").get<std::vector<std::string>>();
        auto folder=path("remote_dir");
        change("mkdir -p "+q(folder));
        for (auto &local : paths) {
            auto file=fs::u8path(local);
            require(file.is_absolute() && !fs::is_symlink(file));
            auto base=file.filename().u8string();
            std::string leaf(base.begin(),base.end());
            auto dst=files::child(folder,leaf);
            require(fs::is_regular_file(file) || fs::is_directory(file));
            if (fs::is_directory(file)) {
                for (const auto &entry:fs::recursive_directory_iterator(file))
                    require(!entry.is_symlink() && (entry.is_directory() || entry.is_regular_file()));
            }
            std::function<void(const std::string &)> commit;
            if (name=="upload_files" && a.value("overwrite",false)) {
                mutable_path(dst);
                commit=[&](const auto &src) {
                    files::Task batch{files::Copy,id,folder};
                    if(run("if [ -e "+q(dst)+" ] || [ -L "+q(dst)+" ]; then printf y; fi")=="y")
                        files::replace_entry(id,src,dst,[&](auto old){
                            files::store_json(access_log::root()/"trash-inbox"/(access_log::nonce()+".json"),Json::array({id,old}));
                        });
                    else files::merge_entry(batch,src,dst);
                };
            }
            adb::upload(id,local,folder,leaf,[](const auto &){},commit);
        }
        return "OK";
    }
    if (name=="device_status") return Json{{"device",id},{"status",run("uptime; df -h /data; head -n 3 /proc/meminfo; dumpsys battery")}};
    if (name=="blocks") return run("df -h; cat /proc/partitions");
    if (name=="net_info") return run("ip addr show && ip route show; if command -v ss >/dev/null; then ss -lntu 2>/dev/null || true; fi");
    auto filter=a.value("filter","");
    auto match=filter.empty()?"":" | grep -F -e "+q(filter);
    if (name=="packages") return run(std::string("pm list packages ")+(a.value("third_party_only",false)?"-3 ":"")+
        (a.value("show_path",false)?"-f ":"")+match);
    if (name=="package_info") return run("dumpsys package "+q(get("package")));
    if (name=="processes") {
        auto sort=a.value("sort","rss");
        static const std::map<std::string,std::string> keys={{"rss","-nr -k3,3"},{"cpu","-nr -k4,4"},
            {"pid","-nr -k1,1"},{"name","-k5,5"},{"user","-k2,2"},{"rss_asc","-n -k3,3"},
            {"cpu_asc","-n -k4,4"},{"pid_asc","-n -k1,1"},{"name_desc","-r -k5,5"},{"user_desc","-r -k2,2"}};
        require(keys.contains(sort));
        return run("ps -A -o PID,USER,RSS,%CPU,NAME | sed '1d'"+match+" | sort "+keys.at(sort)+
                   " | head -n "+std::to_string(std::clamp(a.value("top_n",30),1,500)));
    }
    if (name=="dumpsys") {
        std::string cmd="dumpsys "+q(get("service"));
        std::istringstream args(a.value("args",""));
        std::string arg;
        while (args>>arg) cmd+=" "+q(arg);
        return run(cmd+" | head -c 2000000");
    }
    if (name=="logcat") {
        auto pkg=a.value("package",""), tag=a.value("tag",""), level=a.value("level","");
        std::string cmd="logcat -d -t "+std::to_string(std::clamp(a.value("lines",200),1,5000));
        if (!pkg.empty()) cmd="pid=$(pidof -s "+q(pkg)+") && "+cmd+" --pid=\"$pid\"";
        if (!tag.empty() || !level.empty()) {
            cmd+=" "+q((tag.empty()?"*":tag)+":"+(level.empty()?"V":level));
            if (!tag.empty() && tag!="*") cmd+=" '*:S'";
        }
        return run(cmd);
    }
    if (name=="screenshot") {
        auto png=screenshot_png(id);
        return httplib::detail::base64_encode(resize_png(png,a.value("scale",1.0),a.value("max_width",1080)));
    }
    throw std::runtime_error("Unsupported device action");
}
}
