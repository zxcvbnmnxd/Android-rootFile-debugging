#pragma once
#include <deque>
namespace hub {
class Logstream:public std::streambuf {
    std::mutex lock;
    std::string pending;
    std::deque<std::string> lines;
    bool changed=false;
    std::atomic_bool stop=false;
    std::future<void> worker;
    std::string key;
    std::streamsize xsputn(const char *p,std::streamsize n) override {
        std::lock_guard g(lock);pending.append(p,n);
        size_t start=0;
        for(size_t end;(end=pending.find('\n',start))!=pending.npos;start=end+1){
            lines.push_back(clean(pending.substr(start,end-start)));
            if(lines.size()>2000)lines.pop_front();
            changed=true;
        }
        pending.erase(0,start);if(pending.size()>65536)pending.clear();
        return n;
    }
public:
    ~Logstream(){stop=true;if(worker.valid())worker.wait();}
    std::string poll(std::string id,std::string pkg,std::string tag,int level){
        std::string command="logcat -v brief -T 500";
        if(!pkg.empty())command="pid=$(pidof -s "+adb::quote(pkg)+") && "+command+" --pid=\"$pid\"";
        command+=" "+adb::quote((tag.empty()?"*":tag)+":"+std::string(1,"VDIWEF"[std::clamp(level,0,5)]));
        if(!tag.empty()&&tag!="*")command+=" '*:S'";
        auto next=id.empty()?"":id+"\n"+command;
        if(key!=next){
            stop=true;
            if(worker.valid()&&worker.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready)return {};
            key=next;stop=false;pending.clear();lines.clear();changed=false;
            if(!id.empty())worker=std::async(std::launch::async,[this,id,command]{
                std::ostream sink(this);
                try{adb::run({"-s",id,"shell","-n","-T","su -c "+adb::quote(command)},nullptr,&sink,86400,{},&stop);}catch(...){}
                if(!stop)sink<<"[Logcat stopped]\n";
            });
        }
        std::lock_guard g(lock);if(!changed)return {};changed=false;
        std::string out;for(auto &s:lines)out+=s+"\n";return out;
    }
};
}
