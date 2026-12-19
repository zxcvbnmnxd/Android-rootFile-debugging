#include "file_tools.hpp"
#include "jobs.hpp"
#include "desktop_data.hpp"
#include "photo_info.hpp"
#include "preferences.hpp"
#include "text_pages.hpp"
#include "device_admin.hpp"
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
    using namespace std::literals;
    auto exif="\xff\xd8\xff\xe1\x00\x22""Exif\0\0II\x2a\0\x08\0\0\0\x01\0\x10\x01\x02\0\x04\0\0\0XYZ\0\0\0\0\0"sv;
    if (files::photo_details(exif).find("Model XYZ")==std::string::npos || !files::photo_details(exif.substr(0,15)).empty()) return 17;
    using preferences::Version;
    if (!(Version::parse("v3.0.0-beta.9")<Version::parse("3.0.0-beta.10")) ||
        !(Version::parse("3.0.0-beta")<Version::parse("3.0.0")) ||
        Version::parse("3.1.0")<Version::parse("3.0.99") ||
        Version::parse("3.0.1")<Version::parse("v3.0.1+build")) return 10;
    if (preferences::select_release({{"tag_name","v3.1.0"}}).tag!="-" ||
        preferences::select_release({{"tag_name","v3.1.1"}}).tag!="v3.1.1") return 18;
    if (!admin::package("com.example.app") || admin::package("a.b; rm")) return 11;
    int enc=4;
    auto blob=files::convert_text("中文",enc,true);
    enc=0;
    if (blob!="\xd6\xd0\xce\xc4" || files::convert_text(blob,enc,false)!="中文" || enc!=4) return 12;
    files::Task job{files::Copy,"test","/src","/dst",{"a","b"}};
    if(files::kind("a.HEIC")!=1 || files::kind("a.avif")!=1) return 51;
    files::ThumbCache thumbs(tmp/"thumbs");
    std::string png="\x89PNG\r\n\x1a\nfixture";
    thumbs.put("a",png);
    if(thumbs.get("a")!=png || !thumbs.get("b").empty() || thumbs.trim()!=png.size() || thumbs.trim(0) || !thumbs.get("a").empty()) return 52;
    files::TrashIndex bins(tmp/"bins");
    bins.bind("wifi","phone"); bins.record("wifi","/test");
    if(bins.list("phone").size()!=1) return 53;
    bins.record("phone","/test",true);
    if(!bins.list("wifi").empty()) return 54;
    job.transferred=4194304;
    job.stage="/dst/.dny-part.abcdefgh";
    files::Jobs jobs(tmp);
    jobs.queue.push_back(job); jobs.save(); jobs.checkpoint(job,1);
    files::Jobs restored(tmp);
    auto resumed=files::resume(files::load_json(tmp/"active.json"));
    if (restored.queue.size()!=1 || resumed.names.front()!="b" || resumed.transferred!=4194304) return 13;
    files::TrashIndex trash(tmp);
    trash.record("device","/a/.dny-trash.abcdefgh/file");
    if (trash.list("device").size()!=1 || !trash.list("device",true).empty() || !trash.list("other").empty()) return 14;
    auto input=tmp/"test dir";
    fs::create_directories(input/"sub");
    std::ofstream(input/"sub"/"data.txt")<<"example";
    preferences::Release release{"v3.1.0","sample.zip",""};
    fs::create_directories(tmp/"versions");
    fs::create_directories(tmp/"package");
    for (auto name:{"dny","dny.exe","dny-mcp"}) std::ofstream(tmp/"package"/name)<<"fixture";
    auto pack=tmp/"versions"/release.name;
    files::archive_api::zip(tmp/"package",pack,"",[](int){});
    release.digest="bad";
    try { preferences::update(release,tmp,true); return 15; } catch (const std::runtime_error &) {}
    release.digest=preferences::checksum(pack);
    if (!fs::is_regular_file(fs::u8path(preferences::update(release,tmp,true)))) return 16;
    auto secure=tmp/"private.zip";
    files::archive_api::zip(input,secure,"secret",[](int){});
    if (files::archive_api::read(secure,{},{}).size()!=2) return 2;
    try { files::archive_api::read(secure,tmp/"bad","wrong"); return 3; } catch (const std::exception &) {}
    files::archive_api::read(secure,tmp/"good","secret");
    if (fs::file_size(tmp/"good"/"sub"/"data.txt")!=7) return 4;
    for (auto suffix:{"new.zip","new.tar","new.tgz"}) {
        int percent=0;
        files::archive_api::zip(input,tmp/suffix,{},[&](int v){percent=v;});
        if (percent<=35) return 15;
        auto dst=tmp/(std::string(suffix)+"-item");
        files::archive_api::read(tmp/suffix,dst,{},"sub/data.txt",[&](int v){percent=v;});
        if (fs::file_size(dst/"sub"/"data.txt")!=7) return 16;
    }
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
