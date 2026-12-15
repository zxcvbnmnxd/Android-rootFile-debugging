#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#define STBI_ONLY_PNG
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
    if (!std::isfinite(scale) || scale<0.1 || scale>1 || max_width<1 || png.size()>128*1024*1024 ||
        !stbi_info_from_memory(data,int(png.size()),&w,&h,nullptr) || w<=0 || h<=0 ||
        int64_t(w)*h>40000000) throw std::runtime_error("Invalid screenshot or scale");
    auto ratio=std::min(scale,double(max_width)/w);
    if (ratio==1) return png;
    int width=std::max(1,int(std::round(w*ratio))), height=std::max(1,int(std::round(h*ratio)));
    using Buffer=std::unique_ptr<unsigned char,decltype(&stbi_image_free)>;
    Buffer pixels(stbi_load_from_memory(data,int(png.size()),&w,&h,nullptr,4),stbi_image_free);
    if (!pixels) throw std::runtime_error("Cannot decode screenshot");
    Buffer resized(stbir_resize_uint8_srgb(pixels.get(),w,h,0,nullptr,width,height,0,STBIR_RGBA),stbi_image_free);
    std::string result;
    auto write=[](void *out,void *buf,int n) { static_cast<std::string*>(out)->append(static_cast<char*>(buf),n); };
    if (!resized || !stbi_write_png_to_func(write,&result,width,height,4,resized.get(),0))
        throw std::runtime_error("Cannot resize screenshot");
    return result;
}
}
