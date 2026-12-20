#pragma once
#include <string>
#include <memory>
class Live {
    struct State;
    std::unique_ptr<State> p;
public:
    Live();
    ~Live();
    void shell(std::string id,std::string input);
    void disconnect();
    std::string output();
    std::string stream(std::string id,std::string path);
};
