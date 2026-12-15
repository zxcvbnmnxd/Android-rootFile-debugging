#include "file_tools.hpp"
#include <fstream>
#include <iostream>

int main() try {
    std::atomic_bool stop=false, cancelled=false;
    adb::Deadline deadline(5,[&] { cancelled=true; },&stop);
    stop=true;
    for (int i=0;i<100 && !cancelled;++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    deadline.finish();
    if (!cancelled) return 1;
    int kind=0;
    for (auto suffix:{"JpG","mp4","flac","ZIP","apk","sh","cpp","json","sqlite","pdf",
                      "txt","so","ttf","xlsx","pem"}) {
        if (files::kind(std::string("some.file.")+suffix)!=++kind) return 1;
    }
    if (files::kind("Makefile") || files::kind("video.mp4.unknown")) return 1;
    namespace fs = std::filesystem;
    auto tmp=files::temporary_folder(fs::temp_directory_path());
    struct Cleanup { fs::path p; ~Cleanup(){ std::error_code ec; fs::remove_all(p,ec); } } cleanup{tmp};
    auto input=tmp/"test dir";
    fs::create_directories(input/"sub");
    std::ofstream(input/"sub"/"data.txt")<<"example";
    for (auto name:{"test.zip","test.tar","test.tar.gz","test.tgz"}) {
        auto extracted=tmp/(std::string(name)+"-out");
        files::pack(input,tmp/name);
        files::unpack(tmp/name,extracted);
        std::string data;
        if (!(std::ifstream(extracted/"sub"/"data.txt")>>data) || data!="example") return 1;
    }
    try {
        files::pack(input,tmp/"unknown.format");
        return 1;
    } catch (const std::runtime_error &) {}
    try {
        files::unpack(tmp/"test.zip",input);
        return 1;
    } catch (const std::runtime_error &) {}
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
