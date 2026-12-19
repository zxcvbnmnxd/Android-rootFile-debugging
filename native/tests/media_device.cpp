// Opt-in, read-only. Pass the serial and absolute paths to small media samples.
// Do not print private filenames, EXIF values, or any media bytes.
#include "media.hpp"
#include "photo_info.hpp"
#include <picosha2.h>
#include <iostream>
#ifdef _WIN32
#include "phone_files.hpp"
#endif

int main(int argc,char **argv) try {
    if (argc<3) return 2;
    std::string id=argv[1];
    namespace fs=std::filesystem;
    auto local=files::temporary_folder(fs::temp_directory_path());
    struct Cleanup { fs::path p; ~Cleanup(){std::error_code ec;fs::remove_all(p,ec);} } cleanup{local};
    for (int i=2;i<argc;++i) {
        std::string path=argv[i];
        auto pos=path.rfind('/');
        if (pos==path.npos || !path.starts_with('/')) return 3;
        auto name=path.substr(pos+1);
        auto q=adb::quote(path);
        auto expected=adb::root(id,"[ -f "+q+" ] && [ ! -L "+q+" ] && sha256sum < "+q).substr(0,64);
        auto verify=[&](std::string_view bytes){
            if (picosha2::hash256_hex_string(bytes.begin(),bytes.end())!=expected)
                throw std::runtime_error("SHA-256 mismatch");
        };
        if (files::kind(name)==1 && !media::playable(name)) {
            files::Task image{};
            auto raw=files::read(id,path,&image);
            verify(raw);
            if (!mcp::resize_png(raw,1,140).starts_with("\x89PNG")) return 4;
        } else if (!media::playable(name)) return 5;
        auto copy=local/std::to_string(i);
        files::fetch(id,path,copy);
        std::ifstream in(copy,std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)),{});
        verify(bytes);
#ifdef _WIN32
        // Request the same indexed stream as Explorer when dropping a phone file.
        auto obj=new PhoneFiles({files::DragOut,id,path.substr(0,pos),"",{name}});
        struct Release { PhoneFiles *o; ~Release(){o->Release();} } release{obj};
        obj->prepare();
        FORMATETC fmt{CLIPFORMAT(RegisterClipboardFormatW(L"FileContents")),nullptr,DVASPECT_CONTENT,0,TYMED_ISTREAM};
        STGMEDIUM out{};
        if (FAILED(obj->GetData(&fmt,&out))) return 6;
        std::string actual(bytes.size()+1,'\0');
        ULONG count=0;
        auto hr=out.pstm->Read(actual.data(),ULONG(actual.size()),&count);
        ReleaseStgMedium(&out);
        if (FAILED(hr) || count!=bytes.size() || actual.compare(0,count,bytes)) return 7;
#endif
        std::cout<<"Sample "<<i-1<<" OK ("<<bytes.size()<<" bytes)\n";
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr<<e.what()<<"\n";
    return 1;
}
