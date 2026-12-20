#pragma once
#include "operations.hpp"
#include <codecvt>
#include <locale>
#ifndef _WIN32
#include <iconv.h>
#endif

namespace files {
inline std::string gbk(const std::string &data,bool encode) {
    if (data.empty()) return {};
#ifdef _WIN32
    auto source=encode?CP_UTF8:936;
    auto dest=encode?936:CP_UTF8;
    std::wstring wide(data.size(),0);
    int n=MultiByteToWideChar(source,MB_ERR_INVALID_CHARS,data.data(),int(data.size()),wide.data(),int(wide.size()));
    if (n<=0) throw std::runtime_error("decode");
    std::string out(4*n,0);
    BOOL substituted=FALSE;
    int m=WideCharToMultiByte(dest,encode?WC_NO_BEST_FIT_CHARS:WC_ERR_INVALID_CHARS,wide.data(),n,out.data(),int(out.size()),nullptr,encode?&substituted:nullptr);
    if (m<=0 || substituted) throw std::runtime_error("unrepresentable GBK text");
    out.resize(m); return out;
#else
    auto cd=iconv_open(encode?"GBK":"UTF-8",encode?"UTF-8":"GBK");
    if (cd==(iconv_t)-1) throw std::runtime_error("iconv");
    std::string out(data.size()*4,0);
    auto in=const_cast<char*>(data.data()),ptr=out.data();
    auto left=data.size(),free=out.size();
    auto count=iconv(cd,&in,&left,&ptr,&free);
    iconv_close(cd);
    if (count!=0 || left) throw std::runtime_error("GBK conversion");
    out.resize(out.size()-free); return out;
#endif
}
inline std::string convert_text(std::string data,int &encoding,bool encode) {
    if (!encode) {
        encoding=data.starts_with("\xef\xbb\xbf")?1:data.starts_with("\xff\xfe")?2:data.starts_with("\xfe\xff")?3:0;
        if (encoding) data.erase(0,encoding==1?3:2);
    }
    if (!encode && !encoding) {
        try { validate_text(data); }
        catch (...) {
            auto decoded=gbk(data,false);
            if (gbk(decoded,true)!=data) throw std::runtime_error("lossy encoding");
            encoding=4; return decoded;
        }
    }
    if (encoding==4) return gbk(data,true);
    if (!encoding) return data;
    if (encoding==1) return encode?"\xef\xbb\xbf"+data:data;
    std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> codec;
    if (encode) {
        std::string result=encoding==2?"\xff\xfe":"\xfe\xff";
        for (auto c:codec.from_bytes(data)) {
            result+=char(encoding==2?c:c>>8);
            result+=char(encoding==2?c>>8:c);
        }
        return result;
    }
    if (data.size()%2) throw std::runtime_error("short UTF16");
    std::u16string u;
    for (size_t i=0;i<data.size();i+=2) {
        auto a=(unsigned char)data[i],b=(unsigned char)data[i+1];
        u.push_back(char16_t(encoding==2?a+(b<<8):b+(a<<8)));
    }
    auto result=codec.to_bytes(u);
    if (codec.converted()!=u.size()) throw std::runtime_error("incomplete UTF16");
    return result;
}
inline std::string hex_view(const std::string &bytes){
    constexpr char digits[]="0123456789ABCDEF";
    std::string out;out.reserve(bytes.size()*3);
    for(size_t i=0;i<bytes.size();++i){
        auto b=static_cast<unsigned char>(bytes[i]);
        if(i)out+=i%16?' ':'\n';
        out+=digits[b>>4];out+=digits[b&15];
    }
    return out;
}
inline std::string hex_bytes(const std::string &text,size_t expected){
    std::string bytes;bytes.reserve(expected);
    int high=-1;
    for(unsigned char c:text){
        if(c==' '||c=='\t'||c=='\n'||c=='\r')continue;
        int digit=c>='0'&&c<='9'?c-'0':c>='A'&&c<='F'?c-'A'+10:c>='a'&&c<='f'?c-'a'+10:-1;
        if(digit<0)throw std::runtime_error("invalid hex");
        if(high<0)high=digit;
        else{bytes+=char(high*16+digit);high=-1;}
    }
    if(high>=0||bytes.size()!=expected)throw std::runtime_error("hex size changed");
    return bytes;
}
inline bool read_page(Task &t,const std::atomic_bool &stop,bool hex_fallback=false) {
    auto path=child(t.folder,t.names.at(0));
    size_t line=1;
    std::string tail;
    while (!stop) {
        t.original=read(t.device,path,&t,true);
        if (!t.image_format.empty()) return true;
        try {
            auto decoded=t.truncated?t.original:convert_text(t.original,t.encoding,false);
            if(decoded.find('\0')!=decoded.npos)throw std::runtime_error("binary");
            validate_text(decoded);
            t.original=std::move(decoded);
        }catch(const std::exception &){
            if(!hex_fallback||t.truncated||t.jump||!t.argument.empty())throw;
            t.encoding=5;return true;
        }
        if (!t.jump && t.argument.empty()) return true;
        t.scanned.push_back(t.offset);
        if (t.jump) {
            for (size_t i=0;i<t.original.size();++i) {
                if (line==t.jump) { t.match=i; return true; }
                if (t.original[i]=='\n') ++line;
            }
            if (!t.has_more && line==t.jump) { t.match=t.original.size(); return true; }
        } else {
            auto combined=tail+t.original;
            size_t base=t.offset-tail.size();
            auto pos=combined.find(t.argument,t.transferred>base?size_t(t.transferred-base):0);
            if (pos!=combined.npos) {
                if (pos<tail.size()) {
                    t.offset=base+pos;
                    t.original=read(t.device,path,&t);
                    t.scanned.back()=t.offset;
                    t.match=0;
                } else t.match=pos-tail.size();
                return true;
            }
            tail=combined.substr(combined.size()-std::min(t.argument.size()-1,combined.size()));
        }
        if (!t.has_more || t.original.empty()) break;
        t.offset+=t.original.size();
    }
    return false;
}
}
