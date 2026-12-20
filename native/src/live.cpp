#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <httplib.h>
#include "live.hpp"
#include "adb.hpp"
#include "access.hpp"
#include <future>
#include <deque>

struct Live::State {
    std::unique_ptr<httplib::Server> server;
    std::thread worker;
    std::mutex lock;
    std::string buffer,device;
    std::deque<std::string> pending;
    std::atomic_bool stop=false,done=true;
    std::future<void> session;
    ~State(){stop=true;if(session.valid())session.wait();if(server)server->stop();if(worker.joinable())worker.join();}
    void append(std::string s){
        std::lock_guard guard(lock);buffer+=s;
        if(buffer.size()>65536)buffer.erase(0,buffer.size()-49152);
    }
    void run(std::string id){
#ifdef _WIN32
        SOCKET fd=socket(AF_INET,SOCK_STREAM,0);
#else
        int fd=socket(AF_INET,SOCK_STREAM,0);
#endif
        try{
            sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(5037);addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            if(connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)))throw std::runtime_error("ADB server unavailable");
#ifdef _WIN32
            DWORD timeout=2500;
#else
            timeval timeout{2,500000};
#endif
            for(int opt:{SO_RCVTIMEO,SO_SNDTIMEO})setsockopt(fd,SOL_SOCKET,opt,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
#ifdef SO_NOSIGPIPE
            int yes=1;setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
#endif
            auto write=[&](std::string_view msg){
                while(!msg.empty()){
#ifdef MSG_NOSIGNAL
                    int n=send(fd,msg.data(),int(msg.size()),MSG_NOSIGNAL);
#else
                    int n=send(fd,msg.data(),int(msg.size()),0);
#endif
                    if(n<=0)throw std::runtime_error("ADB write failed");msg.remove_prefix(n);
                }
            };
            for(auto msg:{"host:transport:"+id,std::string("shell:sh -i")}){
                char len[16];snprintf(len,sizeof(len),"%04x",unsigned(msg.size()));write(len);write(msg);
                char status[4];for(int k=0;k<4;){int n=recv(fd,status+k,4-k,0);if(n<=0)throw std::runtime_error("ADB timeout");k+=n;}
                if(std::string_view(status,4)!="OKAY")throw std::runtime_error("ADB rejected session");
            }
            while(!stop){
                std::deque<std::string> lines;
                {std::lock_guard guard(lock);pending.swap(lines);}
                for(auto &line:lines)write(line);
                fd_set set;FD_ZERO(&set);FD_SET(fd,&set);timeval tv{0,80000};
                int ready=select(int(fd)+1,&set,nullptr,nullptr,&tv);
                if(ready<0)break;
                if(ready){char buf[8192];int n=recv(fd,buf,sizeof(buf),0);if(n<=0)break;append(std::string(buf,n));}
            }
        }catch(const std::exception &e){append(e.what());}
#ifdef _WIN32
        closesocket(fd);
#else
        close(fd);
#endif
        append("\n[closed]\n");done=true;
    }
};
Live::Live():p(std::make_unique<State>()){}
Live::~Live()=default;
void Live::disconnect(){p->stop=true;}
void Live::shell(std::string id,std::string input){
    if(id.empty())return;
    if(p->done){
        p->device=id;p->stop=false;p->done=false;
        {std::lock_guard g(p->lock);p->buffer.clear();p->pending.clear();}
        p->session=std::async(std::launch::async,[this,id]{p->run(id);});
    }
    if(id==p->device && !p->stop){
        std::lock_guard g(p->lock);p->pending.push_back(input=="\003"?input:input+"\n");
    }
}
std::string Live::output(){
    std::lock_guard g(p->lock);
    auto s=p->buffer;
    std::erase(s,'\r');std::erase(s,'\0');
    return nlohmann::json::parse(nlohmann::json(s).dump(-1,' ',false,nlohmann::json::error_handler_t::replace)).get<std::string>();
}
std::string Live::stream(std::string id,std::string path){
    auto f=adb::quote(path);
    auto bytes=std::stoull(adb::root(id,"[ -f "+f+" ] && stat -c %s "+f));
    if(!bytes)return {};
    if(p->server)p->server->stop();if(p->worker.joinable())p->worker.join();
    p->server=std::make_unique<httplib::Server>();
    auto key="/"+access_log::nonce();
    auto port=p->server->bind_to_any_port("127.0.0.1");
    if(port<=0)return {};
    auto route=key+"/media";
    auto ext=path.substr(path.rfind('.')+1);
    if(ext.size()<10&&ext.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==ext.npos)route+="."+ext;
    p->server->Get(key+"/.*",[=](const httplib::Request &req,httplib::Response &res){
        if(req.path!=route || req.has_header("Origin") ||req.get_header_value("Host")!="127.0.0.1:"+std::to_string(port)){res.status=403;return;}
        res.set_header("Accept-Ranges","bytes");
        res.set_content_provider(bytes,"application/octet-stream",[=](size_t pos,size_t len,httplib::DataSink &sink){
            try{
                auto skip=pos%65536,n=std::min<size_t>(len,2097152);
                auto cmd="dd if="+f+" bs=65536 skip="+std::to_string(pos/65536)+" count="+std::to_string((skip+n+65535)/65536)+" 2>/dev/null";
                auto data=adb::run({"-s",id,"exec-out",adb::binary_output(cmd)},nullptr,nullptr,15);
                return data.size()>=skip+n && sink.write(data.data()+skip,n);
            }catch(...){return false;}
        });
    });
    p->worker=std::thread([this]{p->server->listen_after_bind();});
    p->server->wait_until_ready();
    return "http://127.0.0.1:"+std::to_string(port)+route;
}
