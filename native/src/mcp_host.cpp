#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <httplib.h>
#include "mcp_host.hpp"
#include "mcp_tools.hpp"
#include "access.hpp"
#include <deque>
#include <future>
#include <thread>
using Json = McpHost::Json;
using namespace std::chrono_literals;

#include <iostream>

static bool approved(const std::string &device,const std::string &name,const Json &args,const char *source) {
    namespace fs=std::filesystem;
    auto base=access_log::root();
    access_log::Policy policy(base);
    if(!policy.allows(name)) return false;
    if(policy.mode!=2 || access_log::safe(name)) return true;
    auto dir=base/"approvals";fs::create_directories(dir);
    auto key=access_log::nonce();
    auto path=dir/(key+".ask"),answer=dir/(key+".reply"),tmp=dir/(key+".tmp");
    Json summary=Json::object();
    for(auto &[k,v]:args.items()) if(k!="content" && k!="password" && k!="data")
        summary[k]=v;
    auto msg=std::string(source)+"   "+device+"   "+name+"\n"+summary.dump();
    if(msg.size()>4096) return false;
    {std::ofstream o(tmp,std::ios::binary);o<<msg;o.close();if(!o)return false;}
    fs::rename(tmp,path);
    bool ok=false;
    for(int i=0;i<300;++i) {
        std::this_thread::sleep_for(100ms);
        if(fs::exists(answer)){std::ifstream in(answer);std::string s;in>>s;ok=s=="allow";break;}
    }
    std::error_code ec;fs::remove(path,ec);fs::remove(answer,ec);
    return ok && access_log::Policy(base).allows(name);
}
static Json rpc(const Json &data,const Json &tools,const McpHost::Handler &handler,const char *source) {
    Json reply = {{"jsonrpc","2.0"},{"id",data["id"]}};
    auto method = data["method"].get<std::string>();
    auto &out = reply["result"];
    try {
        Json params = data.value("params",Json::object());
        if(method=="initialize")try{
            auto client=params.value("clientInfo",Json::object()).value("name","unknown").substr(0,100);
            std::erase_if(client,[](unsigned char c){return c<32;});
            auto dir=access_log::root()/"clients";std::filesystem::create_directories(dir);
            std::ofstream(dir/(access_log::nonce()+".txt"))<<source<<"   "<<client;
        }catch(...){}
        if (method == "initialize") {
            auto v = params.value("protocolVersion","");
            if (v != "2024-11-05" && v != "2025-03-26" && v != "2025-06-18") v = "2025-11-25";
            out = {{"protocolVersion",v},{"capabilities",{{"tools",Json::object()}}},
                   {"serverInfo",{{"name","Dny"},{"version","3.2.0"}}}};
        } else if (method == "ping") out = Json::object();
        else if (method == "tools/list") {
            access_log::Policy policy(access_log::root());
            Json visible=Json::array();
            for (auto &t:tools) if (policy.allows(t.at("name"))) visible.push_back(t);
            out={{"tools",visible}};
        }
        else if (method == "tools/call") {
            auto name = params.at("name").get<std::string>();
            bool known=std::any_of(tools.begin(),tools.end(),[&](auto &t){return t.at("name")==name;});
            access_log::Call call{known?name:"unknown",source};
            if (!known || !access_log::Policy(access_log::root()).allows(name)) {
                call.state="denied";
                throw std::runtime_error("Tool disabled or unavailable");
            }
            auto args = params.value("arguments",Json::object());
            mcp::validate(name,args);
            Json value;
            try {value=handler(name,args);} catch(const std::exception &e){
                if(std::string_view(e.what()).starts_with("Approval")) call.state="denied";
                throw;
            }
            call.state="ok";
            std::string text = value.is_string() ? value.get<std::string>() : value.dump();
            Json block = {{"type","text"},{"text",text}};
            if (name == "screenshot") block = {{"type","image"},{"mimeType","image/png"},{"data",text}};
            out = {{"content",Json::array({block})},{"isError",false}};
        } else {
            reply.erase("result");
            reply["error"] = {{"code",-32601},{"message","Method not found"}};
        }
    } catch (const std::exception &e) {
        out = {{"content",Json::array({{{"type","text"},{"text",e.what()}}})},{"isError",true}};
    }
    return reply;
}

// The desktop calls the same read-only device handlers even when HTTP is off.
std::string McpHost::query_device(const std::string &id,int tool,const std::string &filter,
                                  int option,bool third_party,const std::string &tag) {
    static const char *names[]={"packages","processes","logcat","screenshot","net_info","blocks","package_info"};
    mcp::require(!id.empty() && tool>=0 && tool<7 && filter.size()<=512 && tag.size()<=128);
    if (tool==3) return mcp::screenshot_png(id);
    Json args=Json::object();
    if (tool==0) args["third_party_only"]=third_party;
    if (tool==1) {
        static constexpr const char *order[]={"rss","cpu","pid","name","user","rss_asc","cpu_asc","pid_asc","name_desc","user_desc"};
        args["sort"]=order[std::clamp(option,0,9)];
        args["filter"]=filter;
        args["top_n"]=500;
    }
    if (tool==2) {
        args["lines"]=500;
        args["level"]=std::string(1,"VDIWEF"[std::clamp(option,0,5)]);
        if (!filter.empty()) args["package"]=filter;
        if (!tag.empty()) args["tag"]=tag;
    }
    if (tool==6) {
        mcp::require(!filter.empty() && !filter.starts_with('-'));
        args["package"]=filter;
    }
    auto output=mcp::device_call(id,names[tool],args,25).get<std::string>();
    if (tool==0 || tool==1) {
        std::istringstream lines(output);
        output.clear();
        for (std::string line;std::getline(lines,line);) {
            if (tool==0) {
                if (!line.starts_with("package:")) continue;
                line.erase(0,8);
            } else if (line.find("PID ")!=line.npos) continue;
            if (line.find(filter)!=line.npos) output+=line+"\n";
        }
    }
    std::erase(output,'\r');
    std::replace(output.begin(),output.end(),'\0',' ');
    if (output.size()>2*1024*1024) output=output.substr(0,2*1024*1024)+"\n…";
    // Log buffers can contain malformed UTF-8, which Slint strings cannot accept.
    return Json::parse(Json(output).dump(-1,' ',false,Json::error_handler_t::replace)).get<std::string>();
}

static std::string choose_device() {
    std::istringstream listing(adb::run({"devices"}));
    std::string line, device;
    while (std::getline(listing,line)) {
        std::istringstream row(line);
        std::string id,state;
        if (!(row>>id>>state) || state!="device") continue;
        if (!device.empty()) throw std::runtime_error("Multiple devices. Specify --serial");
        device=id;
    }
    if (device.empty()) throw std::runtime_error("No authorized device");
    return device;
}

int McpHost::stdio_server(std::string device) {
    Json tools=Json::array();
    for (const auto &tool:mcp::catalog())
        if (!tool.at("name").get<std::string>().starts_with("ui_")) tools.push_back(tool);
    auto invoke=[&](const std::string &name,const Json &args) {
        if (name.starts_with("ui_")) throw std::runtime_error("Requires desktop MCP");
        if (device.empty()) device=choose_device();
        if(!approved(device,name,args,"stdio")) throw std::runtime_error("Approval denied or expired");
        return mcp::device_call(device,name,args);
    };
    std::string line;
    while (std::getline(std::cin,line)) {
        auto data=Json::parse(line,nullptr,false);
        Json reply;
        if (!data.is_object() || data.value("jsonrpc",Json())!="2.0" ||
            !data.contains("method") || !data["method"].is_string()) {
            reply={{"jsonrpc","2.0"},{"id",nullptr},{"error",{{"code",data.is_discarded()?-32700:-32600},{"message","Invalid JSON-RPC request"}}}};
        } else if (!data.contains("id")) continue;
        else reply=rpc(data,tools,invoke,"stdio");
        std::cout<<reply.dump(-1,' ',false,Json::error_handler_t::replace)<<std::endl;
    }
    return 0;
}

struct McpHost::State {
    struct Request {
        std::string name, device;
        Json args;
        std::promise<Json> result;
        std::atomic_bool expired{false};
    };
    httplib::Server server;
    std::thread worker;
    std::mutex mutex;
    std::string device;
    std::deque<std::shared_ptr<Request>> queue;
    std::atomic_bool stopping{false}, finished{false};
    int port = 8744;

    Json call(const std::string &name, const Json &args) {
        std::unique_lock lock(mutex);
        if (stopping || device.empty()) throw std::runtime_error("Device disconnected");
        auto requested=device;
        lock.unlock();
        if(!approved(requested,name,args,"HTTP")) throw std::runtime_error("Approval denied or expired");
        lock.lock();
        if(stopping || device!=requested) throw std::runtime_error("Device changed");
        if (!name.starts_with("ui_")) {
            auto id = device;
            lock.unlock();
            return mcp::device_call(id,name,args);
        }
        if (queue.size() >= 16) throw std::runtime_error("UI busy");
        auto item = std::make_shared<Request>();
        item->device = device;
        item->name = name;
        item->args = args;
        auto result = item->result.get_future();
        queue.push_back(item);
        lock.unlock();
        if (result.wait_for(4s) != std::future_status::ready) {
            item->expired = true;
            throw std::runtime_error("UI unavailable");
        }
        return result.get();
    }

    void handle(const httplib::Request &req, httplib::Response &res) {
        auto host = req.get_header_value("Host");
        if ((host != "127.0.0.1:" + std::to_string(port) && host != "localhost:" + std::to_string(port)) ||
            req.has_header("Origin") || !req.get_header_value("Content-Type").starts_with("application/json")) {
            res.status = 403;
            return;
        }
        auto data = Json::parse(req.body, nullptr, false);
        if (!data.is_object() || data["jsonrpc"] != "2.0" || !data["method"].is_string()) {
            res.status = 400; return;
        }
        if (!data.contains("id")) { res.status = 202; return; }
        auto reply=rpc(data,mcp::catalog(),[this](const auto &name,const auto &args) { return call(name,args); },"HTTP");
        res.set_content(reply.dump(-1,' ',false,Json::error_handler_t::replace),"application/json");
    }
};

McpHost::McpHost() = default;
McpHost::~McpHost() { stop(); }
bool McpHost::start(const std::string &device) {
    if (state || device.empty()) return false;
    auto s = std::make_unique<State>();
    s->device = device;
    s->server.new_task_queue = [] { return new httplib::ThreadPool(2,16); };
    s->server.set_payload_max_length(8*1024*1024);
    s->server.set_read_timeout(5,0);
    s->server.set_write_timeout(10,0);
    s->server.Post("/mcp",[p=s.get()](auto &req,auto &res) { p->handle(req,res); });
    s->server.Get("/mcp",[](const auto &,auto &res) { res.status = 405; });
    if (!s->server.bind_to_port("127.0.0.1",s->port)) return false;
    state = std::move(s);
    state->worker = std::thread([p=state.get()] {
        p->server.listen_after_bind();
        p->finished = true;
    });
    return true;
}
void McpHost::bind_device(const std::string &device) {
    if (!state) return;
    std::lock_guard lock(state->mutex);
    state->device = device;
}
void McpHost::stop() {
    if (!state) return;
    state->stopping = true;
    while (!state->server.is_running() && !state->finished) std::this_thread::sleep_for(1ms);
    state->server.stop();
    {
        std::lock_guard lock(state->mutex);
        state->queue.clear();
    }
    state->worker.join();
    state.reset();
}
int McpHost::poll() {
    if (!state) return 0;
    if (state->finished) { stop(); return -1; }
    return state->server.is_running() ? 2 : 1;
}
void McpHost::dispatch(const Handler &handler) {
    if (!state) return;
    std::shared_ptr<State::Request> item;
    {
        std::lock_guard lock(state->mutex);
        if (state->queue.empty()) return;
        item = state->queue.front();
        state->queue.pop_front();
        if (item->expired || item->device != state->device) return;
    }
    try { item->result.set_value(handler(item->name,item->args)); }
    catch (...) { item->result.set_exception(std::current_exception()); }
}
