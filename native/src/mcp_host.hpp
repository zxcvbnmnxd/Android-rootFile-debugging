#pragma once
#include <json.hpp>
#include <functional>
#include <memory>
#include <string>

class McpHost {
    struct State;
    std::unique_ptr<State> state;
public:
    using Json = nlohmann::json;
    using Handler = std::function<Json(const std::string &, const Json &)>;
    static std::string query_device(const std::string &id,int tool,const std::string &filter,
                                    int option,bool third_party,const std::string &tag);
    static int stdio_server(std::string device);
    McpHost();
    ~McpHost();
    McpHost(const McpHost &) = delete;
    bool start(const std::string &device);
    void bind_device(const std::string &device);
    void stop();
    int poll();
    void dispatch(const Handler &handler);
};
