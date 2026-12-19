#pragma once
#include <bit>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <iomanip>
#include <vector>
#include <string>
#include <string_view>
#include <stdexcept>
namespace mcp { std::string resize_png(const std::string &,double,int); }
namespace files {
inline std::string photo_info(std::string_view jpeg) {
    if (!jpeg.starts_with("\xff\xd8")) return {};
    try {
        auto offset=jpeg.find(std::string_view("Exif\0\0",6));
        if (offset==jpeg.npos || offset<4) return {};
        auto length=256*static_cast<unsigned char>(jpeg[offset-2])+static_cast<unsigned char>(jpeg[offset-1]);
        if (length<16) return {};
        auto data=jpeg.substr(offset+6,length-8);
        bool little=data.starts_with("II");
        if (!little && !data.starts_with("MM")) return {};
        auto number=[&](size_t i,int count=2) {
            uint32_t n=0;
            for (int k=0;k<count;k++) n=n*256+static_cast<unsigned char>(data.at(i+(little?count-1-k:k)));
            return n;
        };
        if (number(2)!=42) return {};
        size_t table=number(4,4);
        std::string result;
        for (int depth=0; depth<2 && table; ++depth) {
            auto n=number(table);
            size_t next=0;
            for (size_t i=0;i<n;++i) {
                size_t pos=table+2+12*i;
                auto tag=number(pos),type=number(pos+2),len=number(pos+4,4);
                size_t value=number(pos+8,4);
                if (tag==0x8769) next=value;
                if (type==2 && len>1 && len<=128 && (tag==271 || tag==272 || tag==0x9003 || tag==0x132)) {
                    std::string text(data.substr(len>4?value:pos+8,len-1));
                    for (auto &c:text) if (c<' ' || c>126) c=' ';
                    if (!text.empty() && result.find(text)==result.npos) result+="   "+text;
                }
                if (tag==0x8827 && type==3) result+="   ISO "+std::to_string(number(pos+8));
                if ((tag==0x829d || tag==0x920a || tag==0x829a) && type==5 && value<data.size()) {
                    auto a=number(value,4),b=number(value+4,4);
                    if (!b) continue;
                    auto s=std::to_string(double(a)/b);
                    s.resize(s.find('.')+2);
                    result+=tag==0x829d?"   f/"+s:tag==0x920a?"   "+s+" mm":"   "+std::to_string(a)+"/"+std::to_string(b)+" s";
                }
            }
            table=next;
        }
        return result;
    } catch (...) { return {}; }
}

// Enumerate TIFF directories without following offsets outside the EXIF chunk.
inline std::string photo_details(std::string_view image) {
    try {
        using namespace std::literals;
        auto read=[](std::string_view buf,size_t p,unsigned bytes,bool le) {
            uint64_t n=0;
            for (unsigned i=0;i<bytes;++i) n=n*256+static_cast<unsigned char>(buf.at(p+(le?bytes-1-i:i)));
            return n;
        };
        std::string_view data;
        if (image.starts_with("\xff\xd8")) {
            for (size_t i=2;i+4<=image.size() && image[i]=='\xff';) {
                auto code=(unsigned char)image[i+1];
                if (code==0xda || code==0xd9) break;
                if (code==255) { ++i; continue; }
                auto len=read(image,i+2,2,false);
                if (len<2 || len>image.size()-i-2) break;
                if (code==225 && image.substr(i+4,6)=="Exif\0\0"sv && len>=8) {
                    data=image.substr(i+10,len-8); break;
                }
                i+=2+len;
            }
        } else {
            bool png=image.starts_with("\x89PNG");
            if (!png && image.substr(8,4)!="WEBP") return {};
            for (size_t i=png?8:12;i+8<=image.size();) {
                auto len=read(image,i+(png?0:4),4,!png);
                if (len>image.size()-i-8) break;
                if (image.substr(i+(png?4:0),4)==(png?"eXIf":"EXIF")) {
                    data=image.substr(i+8,len);
                    if (data.starts_with("Exif\0\0"sv)) data.remove_prefix(6);
                    break;
                }
                i+=8+len+(png?4:len%2);
            }
        }
        bool le=data.starts_with("II");
        if ((!le && !data.starts_with("MM")) || read(data,2,2,le)!=42) return {};
        auto num=[&](size_t pos,int width=2){return read(data,pos,width,le);};
        std::vector<std::pair<size_t,std::string>> dirs{{size_t(num(4,4)),"IFD0"}};
        std::set<size_t> seen;
        std::ostringstream out;
        static const std::map<unsigned,const char*> tags{
            {0x100,"ImageWidth"},{0x101,"ImageHeight"},{0x102,"BitsPerSample"},{0x103,"Compression"},
            {0x106,"PhotometricInterpretation"},{0x10e,"ImageDescription"},{0x115,"SamplesPerPixel"},
            {0x11a,"XResolution"},{0x11b,"YResolution"},{0x128,"ResolutionUnit"},{0x131,"Software"},
            {0x132,"DateTime"},{0x13b,"Artist"},{0x13e,"WhitePoint"},{0x14a,"SubIFDs"},
            {0x201,"ThumbnailOffset"},{0x202,"ThumbnailLength"},{0x213,"YCbCrPositioning"},
            {0x8298,"Copyright"},{0x8769,"ExifIFD"},{0x8822,"ExposureProgram"},{0x8825,"GPSInfo"},
            {0x8830,"SensitivityType"},{0x8831,"StandardOutputSensitivity"},{0x8832,"RecommendedExposureIndex"},
            {0x8833,"ISOSpeed"},{0x9000,"ExifVersion"},{0x9004,"DateTimeDigitized"},
            {0x9010,"OffsetTime"},{0x9011,"OffsetTimeOriginal"},{0x9012,"OffsetTimeDigitized"},
            {0x9101,"ComponentsConfiguration"},{0x9102,"CompressedBitsPerPixel"},
            {0x9201,"ShutterSpeedValue"},{0x9202,"ApertureValue"},{0x9203,"BrightnessValue"},
            {0x9204,"ExposureBiasValue"},{0x9205,"MaxApertureValue"},{0x9206,"SubjectDistance"},
            {0x9207,"MeteringMode"},{0x9208,"LightSource"},{0x9209,"Flash"},{0x9214,"SubjectArea"},
            {0x9286,"UserComment"},{0x9290,"SubSecTime"},{0x9291,"SubSecTimeOriginal"},
            {0x9292,"SubSecTimeDigitized"},{0xa000,"FlashpixVersion"},{0xa001,"ColorSpace"},
            {0xa002,"PixelXDimension"},{0xa003,"PixelYDimension"},{0xa005,"InteropIFD"},
            {0xa20b,"FlashEnergy"},{0xa20e,"FocalPlaneXResolution"},{0xa20f,"FocalPlaneYResolution"},
            {0xa210,"FocalPlaneResolutionUnit"},{0xa217,"SensingMethod"},{0xa300,"FileSource"},
            {0xa301,"SceneType"},{0xa401,"CustomRendered"},{0xa402,"ExposureMode"},
            {0xa403,"WhiteBalance"},{0xa404,"DigitalZoomRatio"},{0xa405,"FocalLengthIn35mmFilm"},
            {0xa406,"SceneCaptureType"},{0xa407,"GainControl"},{0xa408,"Contrast"},{0xa409,"Saturation"},
            {0xa40a,"Sharpness"},{0xa40c,"SubjectDistanceRange"},{0xa420,"ImageUniqueID"},
            {0xa430,"CameraOwnerName"},{0xa431,"BodySerialNumber"},{0xa432,"LensSpecification"},
            {0xa433,"LensMake"},{0xa434,"LensModel"},{0xa435,"LensSerialNumber"},{0xa460,"CompositeImage"},
            {0xa500,"Gamma"}
        };
        constexpr const char *gps[]={"Version","LatitudeRef","Latitude","LongitudeRef","Longitude",
            "AltitudeRef","Altitude","TimeStamp","Satellites","Status","MeasureMode","DOP","SpeedRef",
            "Speed","TrackRef","Track","ImgDirectionRef","ImgDirection","MapDatum","DestLatitudeRef",
            "DestLatitude","DestLongitudeRef","DestLongitude","DestBearingRef","DestBearing","DestDistanceRef",
            "DestDistance","ProcessingMethod","AreaInformation","DateStamp","Differential","HPositioningError"};
        constexpr int widths[]={0,1,1,2,4,8,1,1,2,4,8,4,8,4};
        for (size_t d=0;d<dirs.size() && d<32;++d) {
            auto [start,label]=dirs[d];
            if (!start || start+2>data.size() || !seen.insert(start).second) continue;
            size_t count=num(start);
            if (count>(data.size()-start-2)/12) continue;
            out<<"["<<label<<"]\n";
            for (size_t i=0;i<count;++i) {
                if (out.tellp()>2*1024*1024) return out.str()+"…";
                size_t p=start+2+12*i, tag=num(p),type=num(p+2),n=num(p+4,4);
                if (!type || type>=std::size(widths) || !n) continue;
                size_t w=widths[type], v=n*w>4?num(p+8,4):p+8;
                if (v>data.size() || n>(data.size()-v)/w) continue;
                out<<"0x"<<std::hex<<std::setw(4)<<std::setfill('0')<<tag<<std::dec<<"  ";
                if (tag==0x8769 || tag==0x8825 || tag==0xa005) {
                    if (dirs.size()<32) dirs.emplace_back(num(v,w),tag==0x8769?"Exif":tag==0x8825?"GPS":"Interop");
                }
                if (tag==0x14a && w==4)
                    for (size_t j=0;j<n && dirs.size()<32;++j) dirs.emplace_back(num(v+4*j,4),"SubIFD");
                if (label=="GPS" && tag<std::size(gps)) out<<"GPS"<<gps[tag]<<" ";
                else if (auto it=tags.find(unsigned(tag));it!=tags.end()) out<<it->second<<" ";
                else switch(tag) {
                    case 271: out<<"Make "; break;
                    case 272: out<<"Model "; break;
                    case 0x112: out<<"Orientation "; break;
                    case 0x9003: out<<"DateTimeOriginal "; break;
                    case 0x8827: out<<"ISO "; break;
                    case 0x829a: out<<"ExposureTime "; break;
                    case 0x829d: out<<"FNumber "; break;
                    case 0x920a: out<<"FocalLength "; break;
                    case 0x927c: out<<"MakerNote "; break;
                    case 2: if (label=="GPS") out<<"Latitude "; break;
                    case 4: if (label=="GPS") out<<"Longitude "; break;
                }
                if (tag==0x9286 && type==7 && n>=8 && data.substr(v,8)=="ASCII\0\0\0"sv) {
                    type=2; v+=8; n-=8;
                }
                if ((tag==0x9000 || tag==0xa000) && type==7) type=2;
                for (size_t j=0;j<n;++j,v+=w) {
                    if (!(j%1024) && out.tellp()>2*1024*1024) return out.str()+"…";
                    if (type==2) { char c=data[v];out<<(c>=32 && c<=126?c:' ');continue; }
                    auto a=num(v,w);
                    if (type==5) out<<num(v,4)<<"/"<<num(v+4,4);
                    else if (type==10) out<<int32_t(num(v,4))<<"/"<<int32_t(num(v+4,4));
                    else if (type==11) out<<std::bit_cast<float>(uint32_t(a));
                    else if (type==12) out<<std::bit_cast<double>(a);
                    else if (type==7) out<<std::hex<<std::setw(2)<<a<<std::dec;
                    else if (type==6) out<<int(int8_t(a));
                    else if (type==8) out<<int16_t(a);
                    else if (type==9) out<<int32_t(a);
                    else out<<a;
                    out<<" ";
                }
                out<<"\n";
            }
            size_t tail=start+2+12*count;
            if (tail+4<=data.size() && num(tail,4)) dirs.emplace_back(num(tail,4),"IFD1");
        }
        return out.str();
    } catch (...) { return {}; }
}
}
