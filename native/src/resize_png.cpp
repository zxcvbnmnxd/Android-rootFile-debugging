#include <algorithm>
#include "heif_decode.hpp"
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <webp/decode.h>
#include <webp/demux.h>
#include <cstdlib>
#include <cstring>
#define STBI_ONLY_HDR
#define STBI_ONLY_PIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#define STBI_ONLY_PSD
#define STBI_ONLY_PNM
#define STBI_NO_STDIO
#define STBIW_WINDOWS_UTF8
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>
#include <stb_image_resize2.h>

namespace mcp {
std::string resize_png(const std::string &png,double scale,int max_width) {
    auto data=reinterpret_cast<const unsigned char*>(png.data());
    int w=0,h=0;
    const bool webp=png.size()>=12 && png.starts_with("RIFF") && png.compare(8,4,"WEBP")==0;
    bool heif=png.size()>=12 && png.compare(4,4,"ftyp")==0;
    using Buffer=std::unique_ptr<unsigned char,decltype(&stbi_image_free)>;
    Buffer pixels(nullptr,stbi_image_free);
    if (heif && png.size()<=96*1024*1024) pixels.reset(photo_decode::decode(png,w,h));
    if (!std::isfinite(scale) || scale<0.1 || scale>1 || max_width<1 || png.size()>128*1024*1024 ||
        !(pixels || (webp?WebPGetInfo(data,png.size(),&w,&h):stbi_info_from_memory(data,int(png.size()),&w,&h,nullptr))) || w<=0 || h<=0 ||
        int64_t(w)*h>40000000) throw std::runtime_error("Invalid screenshot or scale");
    auto ratio=std::min(scale,double(max_width)/w);
    if (ratio==1 && png.starts_with("\x89PNG")) return png;
    int width=std::max(1,int(std::round(w*ratio))), height=std::max(1,int(std::round(h*ratio)));
    if (webp) {
        size_t bytes=size_t(w)*h*4;
        pixels.reset(static_cast<unsigned char*>(std::malloc(bytes)));
        WebPData input{data,png.size()};
        std::unique_ptr<WebPAnimDecoder,decltype(&WebPAnimDecoderDelete)> decoder(
            WebPAnimDecoderNew(&input,nullptr),WebPAnimDecoderDelete);
        WebPAnimInfo info{};
        uint8_t *frame=nullptr; int timestamp=0;
        if (!pixels || !decoder || !WebPAnimDecoderGetInfo(decoder.get(),&info) ||
            info.canvas_width!=unsigned(w) || info.canvas_height!=unsigned(h) ||
            !WebPAnimDecoderGetNext(decoder.get(),&frame,&timestamp))
            throw std::runtime_error("Cannot decode WebP");
        std::memcpy(pixels.get(),frame,bytes);
    } else if (!pixels) pixels.reset(stbi_load_from_memory(data,int(png.size()),&w,&h,nullptr,4));
    if (!pixels) throw std::runtime_error("Cannot decode screenshot");
    Buffer resized(stbir_resize_uint8_srgb(pixels.get(),w,h,0,nullptr,width,height,0,STBIR_RGBA),stbi_image_free);
    std::string result;
    auto write=[](void *out,void *buf,int n) { static_cast<std::string*>(out)->append(static_cast<char*>(buf),n); };
    if (!resized || !stbi_write_png_to_func(write,&result,width,height,4,resized.get(),0))
        throw std::runtime_error("Cannot resize screenshot");
    return result;
}
}
