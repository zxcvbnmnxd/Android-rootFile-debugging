#include "mcp_host.hpp"
#include <cstdlib>
#include <iostream>

int main(int argc,char **argv) {
    std::string device;
    if (auto serial=std::getenv("ANDROID_SERIAL")) device=serial;
    if (argc==3 && std::string_view(argv[1])=="--serial" && *argv[2]) device=argv[2];
    else if (argc!=1) {
        std::cerr<<"Usage: dny-mcp [--serial DEVICE]\n";
        return 2;
    }
    return McpHost::stdio_server(device);
}
