#include "photo_info.hpp"
#include <webp/encode.h>
#include <array>
#include <iostream>

#include <fstream>
int main(int argc,char **argv) try {
    for(int i=1;i<argc;++i) {
        std::ifstream input(argv[i],std::ios::binary);
        std::string file{std::istreambuf_iterator<char>(input),{}};
        for(int width:{140,32768}) {
            auto out=mcp::resize_png(file,1,width);
            if(!out.starts_with("\x89PNG") || out.size()<100) return 8;
            std::cout<<argv[i]<<" max "<<width<<" -> "<<out.size()<<" bytes\n";
        }
    }
    using namespace std::literals;
    std::array<uint8_t,8> pixels={200,0,0,255,0,200,0,255};
    uint8_t *encoded=nullptr;
    size_t length=WebPEncodeLosslessRGBA(pixels.data(),2,1,8,&encoded);
    if (!length) return 1;
    std::string webp(reinterpret_cast<char*>(encoded),length);
    WebPFree(encoded);
    for (auto &data:{webp,std::string("P6\n2 1\n255\nabcdef"),std::string("P5\n2 1\n255\nab")}) {
        for (int width:{1,2}) {
            auto png=mcp::resize_png(data,1,width);
            if (!png.starts_with("\x89PNG") || png.at(19)!=width || png.at(23)!=1) return 2;
        }
    }
    try { mcp::resize_png(webp.substr(0,16),1,1); return 3; } catch (const std::runtime_error &) {}
    // Big-endian IFD, one long ASCII lens name. Check nested container offsets.
    std::string tiff("MM\0\x2a\0\0\0\x08\0\x01\xa4\x34\0\x02\0\0\x01\x2c\0\0\0\x1a\0\0\0\0"sv);
    tiff+=std::string(297,'A')+"XYZ";
    std::string png("\x89PNG\r\n\x1a\n\0\0\x01\x46" "eXIf"sv);
    std::string riff("RIFF\0\0\0\0WEBPEXIF\x46\x01\0\0"sv);
    for (auto &header:{png,riff}) {
        auto details=files::photo_details(header+tiff);
        if (details.find("LensModel")==details.npos || details.find("XYZ")==details.npos) return 4;
        if (!files::photo_details(header+tiff.substr(0,20)).empty()) return 5;
    }
    std::cout<<"Image formats passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<"\n"; return 6;
}
