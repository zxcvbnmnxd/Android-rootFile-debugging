#pragma once
#include <libheif/heif.h>
#include <filesystem>
#include <cstring>
#include <memory>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace photo_decode {
inline auto library() {
#ifdef _WIN32
    std::wstring buf(32768,0);
    auto n=GetModuleFileNameW(nullptr,buf.data(),DWORD(buf.size()));
    auto path=std::filesystem::path(buf.substr(0,n)).parent_path()/L"codecs"/L"libheif.dll";
    return LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
#elif defined(__APPLE__)
    for (auto p:{"/opt/homebrew/lib/libheif.1.dylib","/usr/local/lib/libheif.1.dylib","libheif.1.dylib"})
        if (auto h=dlopen(p,RTLD_LOCAL|RTLD_NOW)) return h;
    return static_cast<void*>(nullptr);
#else
    return dlopen("libheif.so.1",RTLD_LOCAL|RTLD_NOW);
#endif
}
inline auto symbol(const char *name) {
    static auto lib=library();
    if (!lib) throw std::runtime_error("libheif unavailable");
#ifdef _WIN32
    auto s=GetProcAddress(lib,name);
#else
    auto s=dlsym(lib,name);
#endif
    if(!s) throw std::runtime_error("incompatible libheif");
    return s;
}
#define DNY_HEIF(api) reinterpret_cast<decltype(&heif_##api)>(symbol("heif_" #api))
inline unsigned char* decode(const std::string &data,int &w,int &h) {
    auto check=[](bool ok){if(!ok) throw std::runtime_error("Invalid HEIF image");};
    std::unique_ptr<heif_context,decltype(&heif_context_free)> context(DNY_HEIF(context_alloc)(),DNY_HEIF(context_free));
    check(bool(context));
    DNY_HEIF(context_set_maximum_image_size_limit)(context.get(),32768);
    check(!DNY_HEIF(context_read_from_memory_without_copy)(context.get(),data.data(),data.size(),nullptr).code);
    heif_image_handle *handle=nullptr;
    check(!DNY_HEIF(context_get_primary_image_handle)(context.get(),&handle).code);
    std::unique_ptr<heif_image_handle,decltype(&heif_image_handle_release)> holder(handle,DNY_HEIF(image_handle_release));
    w=DNY_HEIF(image_handle_get_width)(handle);
    h=DNY_HEIF(image_handle_get_height)(handle);
    check(w>0 && h>0 && int64_t(w)*h<=40000000);
    heif_image *decoded=nullptr;
    check(!DNY_HEIF(decode_image)(handle,&decoded,heif_colorspace_RGB,heif_chroma_interleaved_RGBA,nullptr).code);
    std::unique_ptr<heif_image,decltype(&heif_image_release)> image(decoded,DNY_HEIF(image_release));
    int stride=0;
    auto src=DNY_HEIF(image_get_plane_readonly)(decoded,heif_channel_interleaved,&stride);
    check(src && stride>=w*4 && DNY_HEIF(image_get_primary_width)(decoded)==w && DNY_HEIF(image_get_primary_height)(decoded)==h);
    auto out=static_cast<unsigned char*>(std::malloc(size_t(w)*h*4));
    if(!out) throw std::bad_alloc();
    for(int y=0;y<h;++y) std::memcpy(out+size_t(y)*w*4,src+size_t(y)*stride,w*4);
    return out;
}
#undef DNY_HEIF
}
