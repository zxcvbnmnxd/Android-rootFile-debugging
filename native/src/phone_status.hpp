#pragma once
#include "adb.hpp"
#include <algorithm>
#include <sstream>
#include <map>
#include <iomanip>
#include <set>

namespace phone_status {
struct Palette {
    std::vector<uint32_t> colors;
    int source = -1;
};

inline std::string memory(const std::string &id) {
    std::istringstream input(adb::run({"-s", id, "shell", "cat /proc/meminfo; df -k /data 2>/dev/null || true"}));
    double total = 0, free = 0, capacity=0, available=0;
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        std::string key;
        row >> key;
        if (key == "MemTotal:") row >> total;
        if (key == "MemAvailable:") row >> free;
        if (key.starts_with('/')) {
            double used;
            row>>capacity>>used>>available;
        }
    }
    if (total <= 0 || free > total || !free) return {};
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << (total-free)/1048576 << " / "
        << total/1048576 << " GiB   " << int(100*(total-free)/total) << "%";
    if (capacity>0 && available>=0 && available<=capacity)
        out<<"    ·    /data   "<<(capacity-available)/1048576<<" / "<<capacity/1048576
           <<" GiB   "<<int(100*(capacity-available)/capacity)<<"%";
    return out.str();
}

// Scheme order: background, surface, hover, ink, muted, line, primary,
// selected, on-selected, secondary, secondary background. Both modes in one query.
inline Palette palette(const std::string &id) {
    int sdk = std::stoi(adb::run({"-s", id, "shell", "getprop ro.build.version.sdk"}));
    const char *roles[][3] = {
        {"surface_container","neutral1_50","neutral1_900"},
        {"surface","neutral1_10","neutral1_900"},
        {"surface_container_high","neutral1_100","neutral1_800"},
        {"on_surface","neutral1_900","neutral1_100"},
        {"on_surface_variant","neutral2_700","neutral2_200"},
        {"outline_variant","neutral2_200","neutral2_700"},
        {"primary","accent1_600","accent1_200"},
        {"primary_container","accent1_100","accent1_700"},
        {"on_primary_container","accent1_900","accent1_100"},
        {"secondary","accent2_600","accent2_200"},
        {"secondary_container","accent2_100","accent2_700"}
    };
    for (int version = sdk >= 34 ? 2 : sdk >= 31 ? 1 : 0; version; --version) {
        std::vector<std::string> keys;
        for (int dark : {0,1}) for (auto &role : roles)
            keys.push_back(version == 2 ? std::string(role[0]) + (dark ? "_dark" : "_light") : role[1+dark]);
        std::string command = "for k in";
        for (auto &key : std::set<std::string>(keys.begin(),keys.end())) command += " " + key;
        command += "; do v=$(cmd overlay lookup android android:color/system_$k 2>/dev/null); echo \"$k=$v\"; done";
        std::istringstream lines(adb::run({"-s",id,"shell",command}));
        std::map<std::string,uint32_t> values;
        std::string line;
        while (std::getline(lines,line)) {
            if (line.ends_with('\r')) line.pop_back();
            auto split = line.find("=#");
            if (split == line.npos) continue;
            auto hex = line.substr(split+2);
            if ((hex.size()==6 || hex.size()==8) && hex.find_first_not_of("0123456789abcdefABCDEF")==hex.npos)
                values[line.substr(0,split)] = 0xff000000u | std::stoul(hex,nullptr,16);
        }
        Palette result{{},1};
        for (auto &key : keys) if (values.contains(key)) result.colors.push_back(values[key]);
        if (result.colors.size()==22) return result;
    }
    // Android 11 has no Monet resources. Use the OS wallpaper metadata, never the image.
    auto xml = adb::root(id, R"(u=$(am get-current-user); case "$u" in ''|*[!0-9]*) exit 1;; esac
for f in /data/system/users/"$u"/wallpaper_info.xml /data/system/users/"$u"/wallpaper_info.xml.bak /data/system/users/"$u"/wallpaper_lock_info.xml;do
    if [ -r "$f" ];then head -c 16384 "$f";fi
done; true)");
    auto pos = xml.find("colorValue0=\"");
    uint32_t seed=0;
    if(pos!=xml.npos)seed=uint32_t(std::stoll(xml.substr(pos+13)));
    else{
        auto dump=adb::root(id,"dumpsys wallpaper | grep -i -m1 'WallpaperColors' || :");
        auto mark=dump.find('#');
        if(mark==dump.npos)return {};
        auto hex=dump.substr(mark+1);hex.resize(std::min(hex.size(),hex.find_first_not_of("0123456789abcdefABCDEF")));
        if(hex.size()!=6&&hex.size()!=8)return {};
        seed=uint32_t(std::stoul(hex,nullptr,16));
    }
    Palette result{{},2};
    for (int tint : {94,98,89,-80,-43,76,-28,64,-64,-36,75,
                     -86,-80,-70,87,67,-52,49,-51,82,56,-55}) {
        uint32_t rgb = 0xff000000;
        for (int shift : {0,8,16}) {
            int channel = (seed >> shift) & 255;
            int value = channel + ((tint > 0 ? 255 : 0)-channel)*std::abs(tint)/100;
            rgb |= uint32_t(value) << shift;
        }
        result.colors.push_back(rgb);
    }
    return result;
}
} // namespace phone_status
