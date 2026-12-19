#pragma once
#include "operations.hpp"
#include <filesystem>
#include <future>

namespace lite {
namespace fs = std::filesystem;
struct Session;
struct Event {
    std::string device, folder, message;
    bool saved=false;
};
std::string identity(const std::string &device);
class Bridge {
    std::vector<std::shared_ptr<Session>> sessions;
public:
    fs::path bundle, drafts;
    bool available() const;
    bool open(const files::Task &task, const std::string &serial, const std::string &appearance);
    std::vector<Event> poll();
    ~Bridge();
};
}
