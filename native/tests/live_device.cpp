#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <httplib.h>
#include "live.hpp"
#include "device_admin.hpp"
#include "bridge.hpp"
#include "hub.hpp"
#include "logstream.hpp"
#include <iostream>
int main(int argc,char **argv){
    if(argc!=3)return 2;
    std::string id=argv[1];
    android_bridge::dex=argv[2];
    try{
        auto icons=android_bridge::icons(id,"com.android.settings");
        if(icons.empty())throw std::runtime_error("icon");
        std::cout<<"Icon OK\n";
        Live session;session.shell(id,"cd /data/local/tmp");
        session.shell(id,"printf 'DNY%s\\n' READY;pwd");
        for(int i=0;i<50 && session.output().find("DNYREADY")==std::string::npos;i++)std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if(session.output().find("DNYREADY")==std::string::npos)throw std::runtime_error("interactive shell");
        session.disconnect();std::cout<<"Shell OK\n";
        hub::Logstream log;log.poll(id,"","DnyTestLive",0);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        adb::run({"-s",id,"shell","log -t DnyTestLive dny-log-check"});
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        if(log.poll(id,"","DnyTestLive",0).find("dny-log-check")==std::string::npos)throw std::runtime_error("log stream");
        std::cout<<"Logcat OK\n";
        auto url=session.stream(id,"/system/bin/sh");
        auto result=adb::run({"-s",id,"exec-out","head -c 2048 /system/bin/sh"});
        auto k=url.find('/',8);
        httplib::Client client(url.substr(0,k));
        auto reply=client.Get(url.substr(k),{{"Range","bytes=23-123"}});
        if(!reply || reply->status!=206 || reply->body!=result.substr(23,101))throw std::runtime_error("range");
        std::cout<<"Range OK\n";
    }catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}
}
