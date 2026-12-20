#pragma once
#include "desktop_data.hpp"
#include "access.hpp"
namespace hub {
using namespace files;
inline std::string clean(std::string s){
    std::erase(s,'\0');std::erase(s,'\r');
    return Json::parse(Json(s).dump(-1,' ',false,Json::error_handler_t::replace)).get<std::string>();
}
struct Report{
    std::string text;
    std::vector<std::string> disks;
    std::vector<int> bars;
    int cpu=-1;
};
struct Draft {fs::path path;std::string id,target;};
inline std::vector<Draft> drafts(fs::path dir) {
    std::vector<Draft> result;
    std::error_code ec;
    for(auto &d:fs::directory_iterator(dir,ec))try{
        if(!fs::is_directory(d.symlink_status()))continue;
        auto base=d.path();std::ifstream meta(base/"profile"/"target");
        std::string id,path;
        if(!(meta>>id)||!std::getline(meta>>std::ws,path)||!path.starts_with('/'))continue;
        for(auto &f:fs::directory_iterator(base/"work"))
            if(fs::is_regular_file(f.symlink_status())&&f.path().stem()=="document") result.push_back({f.path(),id,path});
    }catch(...){}
    return result;
}
inline Report inspect(int op,std::string id,std::string value,Draft draft,fs::path downloads,const std::atomic_bool &stop){
    Report r;
    auto run=[&](std::string cmd,int seconds=10){
        if(id.empty())throw std::runtime_error("No device");
        return clean(adb::run({"-s",id,"shell","-T","su -c "+adb::quote(cmd)},nullptr,nullptr,seconds,{},&stop));
    };
    if(op==50){
        r.text=adb::run({"version"},nullptr,nullptr,5)+"\n"+adb::run({"devices","-l"},nullptr,nullptr,5);
        if(!id.empty())try{r.text+="\n"+run("id; getprop ro.product.model; getprop ro.build.version.release; echo TCP; getprop service.adb.tcp.port; ip -4 addr; ip route");}catch(...){r.text+="\nRoot unavailable";}
    }else if(op==20){
        auto s=run(R"sh(head -1 /proc/stat; sleep 0.4; head -1 /proc/stat
echo MEMORY; head -3 /proc/meminfo
echo GPU; for f in /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage /sys/class/kgsl/kgsl-3d0/devfreq/cur_freq /sys/class/devfreq/*gpu*/cur_freq /sys/kernel/ged/hal/gpu_utilization; do
if [ -r "$f" ];then echo "$f  $(cat "$f")";fi;done
echo THERMAL; for d in /sys/class/thermal/thermal_zone*;do
[ -r "$d/temp" ] && echo "$(cat "$d/type")   $(cat "$d/temp")";done
dumpsys battery | grep temperature; true)sh");
        std::istringstream in(s);long long total=0,idle=0;
        for(int i:{-1,1}){
            std::string line,cpu;std::getline(in,line);std::istringstream row(line);row>>cpu;
            for(int j=0;j<8;++j){long long n=0;row>>n;total+=i*n;if(j==3||j==4)idle+=i*n;}
        }
        r.cpu=total>0?std::clamp(int(100*(total-idle)/total),0,100):0;
        r.text="CPU  "+std::to_string(r.cpu)+"%\n"+std::string(std::istreambuf_iterator<char>(in),{});
    }else if(op==30){
        if(value!="/data"&&value!="/sdcard")throw std::runtime_error("storage");
        auto s=run("cd "+value+" && du -kx -d 1 . 2>/dev/null | sort -nr | head -n 51",100);
        std::istringstream lines(s);double total=1;
        for(std::string l;std::getline(lines,l);){
            std::istringstream row(l);uint64_t n;std::string path;
            if(!(row>>n)||!std::getline(row>>std::ws,path))continue;
            if(path=="."){total=std::max<double>(1,n);r.text=value+"   "+volume(n*1024);continue;}
            r.disks.push_back(volume(n*1024)+"     "+path);
            r.bars.push_back(std::min(1000,int(n*1000./total)));
        }
        if(r.text.empty())r.text="du unavailable";
    }else if(op==41){
        auto dir=temporary_folder(downloads);
        auto copy=dir/draft.path.filename();fs::copy_file(draft.path,copy);
        auto target=downloads/("Dny-draft-"+access_log::nonce().substr(0,8));fs::rename(dir,target);
        r.text=path_text(target/draft.path.filename());
    }else if(op==40){
        if(id!=draft.id)throw std::runtime_error("Reconnect "+draft.id);
        auto remote=run("head -c 4194304 "+adb::quote(draft.target));
        std::ifstream f(draft.path,std::ios::binary);
        if(!f||fs::file_size(draft.path)>4194304)throw std::runtime_error("Cannot read draft");
        std::istringstream a(remote),b(clean(std::string(std::istreambuf_iterator<char>(f),{})));
        r.text="- Phone   + Draft   (UTF-8)\n";int count=0;
        for(int i=1;a||b;++i){
            std::string left,right;bool l=bool(std::getline(a,left)),rr=bool(std::getline(b,right));
            if(l==rr&&left==right)continue;
            r.text+=std::to_string(i)+"\n- "+left.substr(0,1000)+"\n+ "+right.substr(0,1000)+"\n";
            if(++count==200){r.text+="…";break;}
        }
        if(!count)r.text+="No differences";
    }else if(op==60){
        if(!admin::package(value))throw std::runtime_error("Invalid package");
        std::istringstream paths(run("pm path "+adb::quote(value)));
        auto out=downloads/(value+"-"+access_log::nonce().substr(0,6));
        for(std::string line;std::getline(paths,line);)if(line.starts_with("package:/")&&line.ends_with(".apk")){
            auto path=line.substr(8);fs::create_directories(out);
            fetch(id,path,local_child(out,path.substr(path.rfind('/')+1)));
        }
        if(!fs::exists(out))throw std::runtime_error("No APK");
        r.text=path_text(out);
    }else if(op==61){
        if(value.empty()||value.find_first_not_of("0123456789")!=value.npos)throw std::runtime_error("Invalid PID");
        r.text=run("cd /proc/"+value+" && cat status io");
    }
    r.text=clean(r.text);return r;
}
struct Stats{
    std::string log,label,summary,last;
    std::vector<int> bars;
    Stats(const fs::path &base,std::string filter,int kind){
        static const char* filters[]={"","HTTP","stdio","ok","denied","error"};
        int count=0;long long sum=0,peak=1;
        std::map<std::string,int> byName;
        for(auto &file:access_log::records(base)){
            std::ifstream in(file);std::string line;
            if(!std::getline(in,line)||line.size()>256)continue;
            std::istringstream row(line);std::string date,time,source,name,state;int ms=0;
            if(!(row>>date>>time>>source>>name>>state>>ms))continue;
            if(last.empty())last=time+"  "+source+"  "+name+"  "+state;
            if(line.find(filter)==line.npos || (kind>=1 && kind<=5 && (kind<=2?source:state)!=filters[kind]))continue;
            log+=line+"\n";++count;sum+=ms;++byName[name];
            if(bars.size()<60){bars.push_back(ms);peak=std::max<long long>(ms,peak);}
        }
        for(auto &v:bars)v=int(v*1000LL/peak);
        std::reverse(bars.begin(),bars.end());
        label=std::to_string(count)+" calls   ·   avg "+std::to_string(sum/std::max(1,count))+" ms    ·   last 60 / peak "+std::to_string(peak)+" ms";
        summary="Clients (last 5 min)\n";
        std::error_code ec;
        for(auto &f:fs::directory_iterator(base/"clients",ec))try{
            if(fs::file_time_type::clock::now()-f.last_write_time()>std::chrono::minutes(5)){fs::remove(f.path(),ec);continue;}
            std::ifstream in(f.path());std::string s;if(std::getline(in,s))summary+=clean(s)+"\n";
        }catch(...){}
        summary+="\n";
        for(auto &[name,n]:byName)summary+=name+"   "+std::to_string(n)+"   "+std::string(std::min(50,n),'|')+"\n";
    }
};
}
