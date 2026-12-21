#include "app.h"
#include "operations.hpp"
#include "preferences.hpp"
#include "text_pages.hpp"
#include "photo_info.hpp"
#include "terminal.hpp"
#include "media.hpp"
#include "lite.hpp"
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include "download.hpp"
#include "transfer.hpp"
#include "jobs.hpp"
#include "device_admin.hpp"
#include "app_backup.hpp"
#include "hub.hpp"
#include "bridge.hpp"
#include "logstream.hpp"
#include "list_channel.hpp"
#include "live.hpp"
#include "file_tools.hpp"
#include "editor.hpp"
#include "phone_status.hpp"
#include "mcp_host.hpp"
#include "access.hpp"
#include "desktop_data.hpp"
#include "device_link.hpp"
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <future>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include "file_drop.hpp"
#ifndef _WIN32
#include "desktop_drop.hpp"
#endif
#ifdef _WIN32
#include <shlobj.h>
#include <commdlg.h>
#endif

namespace fs = std::filesystem;
using Rows = std::vector<Entry>;

std::string utf8(const fs::path &path) {
    auto bytes = path.u8string();
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

std::string normalize(std::string path) {
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos) return {};
    std::istringstream parts(path);
    std::string part, result;
    while (std::getline(parts, part, '/')) {
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            if (!result.empty()) result.resize(result.rfind('/'));
        } else result += "/" + part;
    }
    return result.empty() ? "/" : result;
}

Rows parse_listing(const std::string &output) {
    Rows rows;
    rows.reserve(std::count(output.begin(),output.end(),'\0'));
    std::istringstream entries(output);
    auto append=[&](std::string line,bool folder,const std::string &meta) {
        std::string details,byte_key,modified;
        bool executable=false;
        if (line.empty() || line == "." || line == ".." || line.find('/') != std::string::npos) return;
        auto a=meta.find('|'), b=meta.rfind('|');
        if (a!=meta.npos && b>a+16 && meta.size()>=b+11) {
            modified=meta.substr(a+1,b-a-1);
            auto mode=std::string_view(meta).substr(b+1,10);
            executable=mode[0]=='-' && mode.find_first_of("xst")!=mode.npos;
            std::ostringstream display;
            uint64_t bytes=0;
            if (!folder && (std::istringstream(meta.substr(0,a))>>bytes)) {
                constexpr const char *units[]={"B","KiB","MiB","GiB","TiB"};
                byte_key=std::to_string(bytes);
                double size=double(bytes);
                int unit=0;
                while (size>=1024 && unit<4) { ++unit; size/=1024; }
                display<<std::fixed<<std::setprecision(unit?1:0)<<size<<' '<<units[unit]<<"  ·  ";
            }
            display<<meta.substr(a+1,16)<<"  ·  "<<meta.substr(b+1,10);
            details=display.str();
        }
        const int kind=folder?0:files::kind(line);
        std::string extension;
        const auto dot=line.rfind('.');
        if (!folder && dot!=line.npos && dot>0 && line.size()-dot<=12) {
            extension=line.substr(line.rfind('.')+1);
            for (auto &c:extension) c=char(std::toupper(static_cast<unsigned char>(c)));
        }
        rows.push_back(Entry{.name=slint::SharedString(line), .folder=folder,
                             .extension=slint::SharedString(extension), .kind=kind, .details=slint::SharedString(details),
                             .bytes=slint::SharedString(byte_key), .modified=slint::SharedString(modified), .executable=executable});
    };
    std::string line;
    const bool detailed=output.starts_with(std::string_view("DNY4\0./",7));
    while (std::getline(entries,line,'\0')) {
        if (!detailed) {
            bool folder=line.ends_with('/');
            if (folder) line.pop_back();
            append(std::move(line),folder,{});
            continue;
        }
        if (line!="DNY4") throw std::runtime_error("Invalid batch");
        std::vector<std::string> names;
        while (std::getline(entries,line,'\0') && !line.empty()) names.push_back(std::move(line));
        if (names.empty() || !std::getline(entries,line,'\0')) throw std::runtime_error("Incomplete listing");
        std::istringstream attrs(line);
        bool valid=!line.empty() && size_t(std::count(line.begin(),line.end(),'\n'))+1==names.size();
        for (const auto &name:names) {
            std::string meta;
            if (valid) std::getline(attrs,meta);
            if (!name.starts_with("./")) throw std::runtime_error("Invalid entry");
            bool folder=name.starts_with("././");
            append(name.substr(folder?4:2),folder,meta);
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Entry &a, const Entry &b) {
        if (a.folder != b.folder) return a.folder;
        return std::string_view(a.name) < std::string_view(b.name);
    });
    return rows;
}

struct PaneState {
    std::string path;
    std::string locate;
    Rows rows;
    Rows visible;
    std::shared_ptr<slint::VectorModel<Entry>> model;
    bool images=false,videos=false;
    std::vector<std::string> trail;
    std::map<std::string,float> positions;
    int cursor = -1;
    std::vector<bool> marks;
    int anchor = -1;
    int sort_key=0;
    bool reverse = false;
    bool busy = false;
    std::future<void> worker;
};

std::string folded(std::string value) {
    for (auto &ch : value)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return value;
}

struct SavedFolder {
    std::string device, path, category, note;
    bool operator==(const SavedFolder &b) const { return device == b.device && path == b.path; }
};

fs::path user_home() {
#ifdef _WIN32
    if (auto home = _wgetenv(L"USERPROFILE")) return home;
#else
    if (auto home = std::getenv("HOME")) return home;
#endif
    return fs::current_path();
}

fs::path download_folder() {
    auto downloads = user_home()/"Downloads";
#ifdef _WIN32
    PWSTR location = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads,0,nullptr,&location))) {
        downloads = location;
        CoTaskMemFree(location);
    }
#endif
    return downloads;
}

fs::path settings_file() { return access_log::root()/"preferences"; }

// Version 2 kept one global list, either a bare array or {bookmarks,history}.
bool import_bookmarks(const nlohmann::json &data,const std::string &id,std::vector<SavedFolder> &saved) {
    if (id.empty()) return false;
    if (data.is_object() && !data.contains("bookmarks")) return false;
    const auto &list=data.is_object()?data.at("bookmarks"):data;
    if (!list.is_array()) return false;
    for (const auto &row:list) {
        auto field=[&](const char *key)->std::string {
            return row.contains(key) && row[key].is_string()?row[key].get<std::string>():"";
        };
        auto path=normalize(row.is_string()?row.get<std::string>():field("path"));
        if (path.empty()) continue;
        SavedFolder item{id,path,field("group"),field("note")};
        if (item.category=="默认") item.category.clear();
        if (std::find(saved.begin(),saved.end(),item)==saved.end()) saved.push_back(std::move(item));
    }
    return true;
}

fs::path program_folder(const char *program) {
    std::error_code ec;
    auto exe=fs::absolute(program,ec);
#ifdef _WIN32
    std::wstring buffer(32768,0);
    auto n=GetModuleFileNameW(nullptr,buffer.data(),DWORD(buffer.size()));
    if (n && n<buffer.size()) exe=buffer.substr(0,n);
#elif defined(__APPLE__)
    uint32_t length=0;
    _NSGetExecutablePath(nullptr,&length);
    std::vector<char> path(length);
    if (length && !_NSGetExecutablePath(path.data(),&length)) exe=fs::canonical(path.data());
#elif defined(__linux__)
    auto actual=fs::read_symlink("/proc/self/exe",ec);
    if (!ec) exe=actual;
#endif
    return exe.parent_path();
}

std::vector<fs::path> legacy_locations(const char *program) {
    std::vector<fs::path> dirs{settings_file().parent_path(),program_folder(program)};
#ifdef __linux__
    auto xdg=std::getenv("XDG_DATA_HOME");
    dirs.push_back((xdg && *xdg?fs::path(xdg):user_home()/".local/share")/"DnyManager");
#endif
    // Source checkout and the 2.0 Windows package.
    std::error_code ec;
    auto cwd=fs::current_path(ec);
    if (!ec && fs::exists(cwd/"qml_model.py",ec)) dirs.push_back(cwd);
    return dirs;
}

int main(int argc, char **argv) {
    const bool mcp_test=argc==2 && std::string_view(argv[1])=="--mcp-test" && std::getenv("DNY_EXPECT_FIXTURE");
    android_bridge::dex=program_folder(argv[0])/"dny-bridge.dex";
    int font_step=1,scale_step=0;bool tray=false,external_tools=true;
    if(argc==1)try{
        auto cfg=files::load_json(settings_file().parent_path()/"display.json");
        if(cfg.is_object()){
            font_step=std::clamp(cfg.value("font",1),0,3);scale_step=std::clamp(cfg.value("scale",0),0,5);tray=cfg.value("tray",false);external_tools=cfg.value("external_tools",true);
            if(scale_step){
                auto scale=std::to_string(.75+.25*scale_step);
#ifdef _WIN32
                _putenv_s("SLINT_SCALE_FACTOR",scale.c_str());
#else
                setenv("SLINT_SCALE_FACTOR",scale.c_str(),1);
#endif
            }
        }
    }catch(...){}
    auto ui = App::create();
    ui->set_font_step(font_step);ui->set_scale_step(scale_step);ui->set_tray(tray);ui->set_external_tools(external_tools);
#ifdef _WIN32
    ui->set_code_font("Consolas");
#elif defined(__APPLE__)
    ui->set_code_font("Menlo");
#else
    ui->set_code_font("DejaVu Sans Mono");
#endif
    ui->on_network([](slint::SharedString device) {
        std::string_view id(device);
        return id.find(':') != id.npos || id.find("_adb-tls-connect.") != id.npos;
    });
    auto change_language = [&](int lang) {
        slint::select_bundled_translation(lang == 0 ? "zh_CN" : "");
        ui->set_language(lang);
    };
    change_language(0);
    ui->on_change_language(change_language);
    if (argc > 1 && std::string_view(argv[1]) == "--smoke-test") {
        for (int lang : {0,1,0}) {
            change_language(lang);
            std::cout << ui->get_heading() << '\n';
            if (std::string_view(ui->get_heading()) != (lang ? "Right pane" : "右栏")) return 1;
        }
        using namespace std::string_literals;
        std::vector<SavedFolder> test{{"dev","/keep","group","new"}};
        auto legacy=nlohmann::json::parse(R"({"bookmarks":[{"path":"/keep","note":"old"},{"path":"/a/","group":"组","note":"备注"}]})");
        if (!import_bookmarks(legacy,"dev",test) || !import_bookmarks(legacy["bookmarks"],"dev",test) ||
            test.size()!=2 || test[0].note!="new" || test[1].category!="组" || test[1].note!="备注") return 1;
        auto meta=parse_listing("DNY4\0./a\nb\0\0" "2048|2026-01-02 03:04:00.000 +0800|-rw-r--r--\0"s);
        if (meta.size()!=1 || std::string_view(meta.front().details)!="2.0 KiB  ·  2026-01-02 03:04  ·  -rw-r--r--") return 1;
        auto executable=parse_listing("DNY4\0./tool\0\0" "42|2026-01-02 03:04:00.000 +0800|-rwxr-xr-x\0"s);
        if (executable.size()!=1 || !executable.front().executable || meta.front().executable) return 1;
        auto blocks=parse_listing("DNY4\0././dir\0./x\0\0\0DNY4\0./y\0\0" "5|2026-01-02 03:04:00|-rw-r--r--\0"s);
        if (blocks.size()!=3 || !blocks[0].folder || !std::string_view(blocks[1].details).empty() ||
            !std::string_view(blocks[2].details).starts_with("5 B")) return 1;
        auto rows = parse_listing("中文目录/\0notes.txt\0Music/\0"s);
        if (rows.size() != 3 || !rows[0].folder || !rows[1].folder || rows[2].folder) return 2;
        files::Task batch{files::Copy,"ci-phone","/sdcard","/data",
            {"notes.txt","notes (1).txt","dir.v1",".hidden","中文.txt"}};
        files::plan_names(batch, {"notes.txt","dir.v1",".hidden","中文.txt","中文 (1).txt"}, {"dir.v1"});
        if (batch.renamed.size() != 4 || batch.renamed.at("notes.txt") != "notes (2).txt" ||
            batch.renamed.at("dir.v1") != "dir.v1 (1)" || batch.renamed.at(".hidden") != ".hidden (1)" ||
            batch.renamed.at("中文.txt") != "中文 (2).txt") return 4;
        if (ui->invoke_network("ci-phone") || !ui->invoke_network("192.168.0.1:5555")
            || !files::valid_mode("0755") || files::valid_mode("888") || files::valid_mode("64")) return 3;
        return normalize("/sdcard/..") != "/" || normalize("/../../") != "/" ||
               normalize("/data//local/./tmp/") != "/data/local/tmp" ||
               !normalize("relative").empty() || adb::quote("a'b") != "'a'\\''b'";
    }
    const bool ui_test = mcp_test || (argc > 1 && std::string_view(argv[1]) == "--ui-test");
    const bool fixture = ui_test && std::getenv("DNY_EXPECT_FIXTURE");
    const bool check_directory=ui_test && argc==4 && std::string_view(argv[2])=="--check-thumbnails" && argv[3][0]=='/';
    const bool preview_test=check_directory || (ui_test && argc>3 && std::string_view(argv[3])=="preview-list" && std::getenv("DNY_PREVIEW_FIXTURE"));
    const auto config = (fixture||preview_test) ? files::temporary_folder(fs::temp_directory_path()) / "preferences" : settings_file();
    const bool first_setup = !fs::exists(config);
    bool monet = !ui_test;
    std::string key_text=preferences::defaults;
    ui->set_auto_update(!ui_test);
    auto restore_settings = [&] {
        std::string language;
        bool dark = false;
        std::ifstream preferences(config);
        if (!(preferences >> language >> dark)) return;
        int theme = 0;
        if (preferences >> theme && theme >= 0 && theme < 5) ui->set_theme(theme);
        // Keep existing non-default themes when upgrading three-field preferences.
        if (!(preferences >> monet)) monet = theme == 0;
        bool automatic;
        if (preferences>>automatic) {
            ui->set_auto_update(automatic);
            std::string keys;
            if (preferences>>std::quoted(keys) && !preferences::keys(keys).empty()) key_text=keys;
        }
        bool external;
        if (preferences>>external) ui->set_use_lite(external);
        change_language(language == "en" ? 1 : 0);
        ui->set_dark(dark);
    };
    if (!ui_test) restore_settings();
    ui->set_monet(monet);
    auto save_settings = [&] {
        if (ui_test && !fixture) return;
        std::error_code ec;
        fs::create_directories(config.parent_path(),ec);
        if (ec || !(std::ofstream(config) << (ui->get_language() ? "en" : "zh_CN") << ' '
                     << ui->get_dark() << ' ' << ui->get_theme() << ' ' << ui->get_monet() << ' ' << ui->get_auto_update() << ' ' << std::quoted(key_text) << ' ' << ui->get_use_lite()))
            std::cerr << "Cannot save preferences\n";
    };
    auto bindings=preferences::keys(key_text);
    ui->set_keys(slint::SharedString(key_text));
    ui->on_apply_keys([&] {
        auto keys=preferences::keys(std::string(ui->get_keys()));
        if (keys.empty()) { ui->set_key_state(-1); return; }
        bindings=keys; key_text=std::string(ui->get_keys());
        ui->set_key_state(1); save_settings();
    });
    ui->on_binding([&](slint::SharedString k,bool shift) {
        std::string key(k);
        if (key.size()!=1) return 0;
        if (key[0]>='a' && key[0]<='z') key[0]-=32;
        if (shift) key.insert(0,"+");
        constexpr int codes[]={36,37,38,8,40,2};
        for (size_t i=0;i<bindings.size();++i) if (bindings[i]==key) return codes[i];
        return 0;
    });
    if(!ui_test) {
        std::ifstream changelog(program_folder(argv[0])/"CHANGELOG.md",std::ios::binary);
        std::string notes(std::istreambuf_iterator<char>(changelog),{});
        if(!notes.empty()&&notes.size()<4194304)ui->set_notes(slint::SharedString(hub::clean(notes)));
    }
    preferences::Release release;
    std::future<preferences::Release> releases;
    ui->on_check_update([&] {
        if (releases.valid() || ui_test) return;
        ui->set_latest("…"); ui->set_update_state(0); ui->set_admin_status("");
        releases=std::async(std::launch::async,preferences::check_release);
    });
    if (ui->get_auto_update()) ui->invoke_check_update();
    PaneState right{"/data"}, left{"/sdcard"};
    std::vector<slint::SharedString> devices;
    std::string serial,second;
    bool peerOffline=false, pairMissing=false, wait_peer=false;
    bool review_peer=false, pairInterrupted=false;
    auto device=[&](bool first)->const std::string & { return first || second.empty()?serial:second; };
    auto attached=[&](const std::string &id) { return !id.empty() && (id==serial || id==second); };
    std::future<phone_status::Palette> palette;
    std::future<std::string> memory;
    std::string palette_id, memory_id;
    const auto color_cache = config.parent_path() / "monet.rgb";
    auto apply_palette = [&](const phone_status::Palette &result) {
        if (result.colors.size()!=22) return false;
        std::vector<slint::Color> colors;
        for (auto c : result.colors) colors.push_back(slint::Color::from_argb_encoded(c));
        ui->set_dynamic_colors(std::make_shared<slint::VectorModel<slint::Color>>(colors));
        ui->set_color_source(result.source);
        return true;
    };
    auto cached_colors = [&] {
        if (ui_test && !fixture) return false;
        phone_status::Palette cached{{},3};
        std::ifstream input(color_cache);
        uint32_t c;
        while (cached.colors.size()<22 && input>>c && (c>>24)==255) cached.colors.push_back(c);
        return apply_palette(cached);
    };
    bool requested = false;
    int tick = 0;
    auto sync_colors = [&] {
        requested = ui->get_monet() && ui->get_device_index() >= 0;
        ui->set_color_source(requested ? 0 : -1);
        if (!ui->get_monet()) ui->set_dynamic_colors(std::make_shared<slint::VectorModel<slint::Color>>());
        else if (!requested) cached_colors();
    };
    sync_colors();
    ui->on_sync_colors(sync_colors);
    ui->on_preferences([&] {
        save_settings();
        if (monet != ui->get_monet()) { monet = ui->get_monet(); sync_colors(); }
    });
    std::atomic_bool stop_wallpaper=false;
    std::future<bool> wallpaper;
    std::string watched;
    slint::Timer telemetry;
    telemetry.start(slint::TimerMode::Repeated,std::chrono::milliseconds(250),[&] {
        using namespace std::chrono_literals;
        if (releases.valid() && releases.wait_for(0ms)==std::future_status::ready) {
            release=releases.get();
            if(!release.notes.empty())ui->set_notes(slint::SharedString(release.notes));
            auto v=release.tag;
            ui->set_update_state(release.name.empty()?0:1);
            ui->set_latest(slint::SharedString(v.empty()?"!":v));
        }
        if (memory.valid() && memory.wait_for(0ms)==std::future_status::ready) {
            auto value = memory.get();
            if (memory_id == serial && ui->get_device_index() >= 0) ui->set_memory(slint::SharedString(value));
        }
        if (palette.valid() && palette.wait_for(0ms)==std::future_status::ready) {
            auto result = palette.get();
            if (palette_id == serial && ui->get_monet() && ui->get_device_index() >= 0) {
                if (apply_palette(result)) {
                    if (!ui_test || fixture) {
                        std::error_code ec;
                        fs::create_directories(config.parent_path(),ec);
                        std::ofstream out(color_cache);
                        for (auto c : result.colors) out << c << ' ';
                    }
                } else if (!cached_colors()) ui->set_color_source(-1);
            }
        }
        if (ui->get_device_index() < 0) return;
        if (wallpaper.valid()) {
            if (!ui->get_monet() || watched!=serial) stop_wallpaper=true;
            if (wallpaper.wait_for(0ms)==std::future_status::ready && wallpaper.get() && watched==serial)
                requested=true;
        }
        if (!ui_test && ui->get_monet() && !wallpaper.valid() && tick%8==0) {
            watched=serial; stop_wallpaper=false;
            wallpaper=std::async(std::launch::async,[&,id=serial] {
                try {
                    auto script=R"sh(u=$(am get-current-user); case "$u" in ''|*[!0-9]*) exit 1;; esac
timeout 50 inotifyd - "/data/system/users/$u:wmnd" | while read -r ev dir name; do
    case "$name" in wallpaper*) echo changed;; esac
done)sh";
                    std::atomic_bool changed=false;
                    try {
                        adb::run({"-s",id,"shell","-T","su -c "+adb::quote(script)},nullptr,nullptr,55,
                            [&](size_t){changed=true;stop_wallpaper=true;},&stop_wallpaper);
                    } catch (...) {}
                    return changed.load();
                } catch (...) {return false;}
            });
        }
        if (tick && tick%120==0 && !ui_test && ui->get_monet()) requested=true;
        if (requested && !palette.valid() && ui->get_monet()) {
            requested = false;
            palette_id = serial;
            palette = std::async(std::launch::async,[id=serial] {
                try { return phone_status::palette(id); } catch (...) { return phone_status::Palette{}; }
            });
        }
        if (tick++ % 16 == 0 && !memory.valid()) {
            memory_id = serial;
            memory = std::async(std::launch::async,[id=serial] {
                try { return phone_status::memory(id); } catch (...) { return std::string{}; }
            });
        }
    });
    McpHost host;
    slint::Timer monitor;
    ui->on_toggle_mcp([&] {
        if (ui->get_mcp_state() == 2) host.stop();
        else if (ui->get_mcp_state() > 0 || ui->get_device_index() < 0 || ui->get_link_busy()) return;
        else if (!host.start(serial)) { ui->set_mcp_state(-1); return; }
        ui->set_mcp_state(host.poll());
        monitor.start(slint::TimerMode::Repeated, std::chrono::milliseconds(200), [&] {
            auto state = host.poll();
            ui->set_mcp_state(state);
            if (state <= 0) monitor.stop();
        });
    });
    auto closing = std::make_shared<std::atomic_bool>(false);
    std::future<void> tool_worker;
    std::string screenshot;
    unsigned tool_epoch=0;
    std::vector<int> rss_history,cpu_history;
    bool live_sample=false;
    struct ToolPage {
        int state=0,option=0,peak=1;
        slint::SharedString output,filter,tag,package,message;
        std::string png;
        slint::Image capture;
        std::vector<int> rss;
        std::shared_ptr<slint::Model<slint::SharedString>> packages;
    };
    std::array<ToolPage,6> tool_pages{};
    int active_tool=0;
    auto reset_tool=[&] {
        ++tool_epoch;
        rss_history.clear();cpu_history.clear();ui->set_proc_cpu(std::make_shared<slint::VectorModel<int>>());
        ui->set_rss(std::make_shared<slint::VectorModel<int>>());
        ui->set_live(false);
        screenshot.clear();
        ui->set_capture(slint::Image());
        ui->set_tool_output("");
        ui->set_package_list(std::make_shared<slint::VectorModel<slint::SharedString>>());
        ui->set_tool_state(0);
    };
    auto clear_tool=[&] {
        reset_tool();
        for (auto &p:tool_pages) p=ToolPage{};
        ui->set_tool_filter(""); ui->set_log_tag(""); ui->set_tool_option(0);
        ui->set_selected_package(""); ui->set_admin_status("");
    };
    ui->on_switch_tool([&](int index) {
        if (index<0 || index>=6 || index==active_tool) return;
        auto &out=tool_pages[active_tool];
        out.state=ui->get_tool_state(); out.option=ui->get_tool_option();
        out.peak=ui->get_peak(); out.output=ui->get_tool_output();
        out.filter=ui->get_tool_filter(); out.tag=ui->get_log_tag();
        out.package=ui->get_selected_package(); out.message=ui->get_admin_status();
        out.png=std::move(screenshot); out.capture=ui->get_capture();
        out.packages=ui->get_package_list(); out.rss=std::move(rss_history);
        active_tool=index;
        reset_tool();
        auto &in=tool_pages[index];
        screenshot=std::move(in.png); rss_history=std::move(in.rss);
        ui->set_tool_filter(in.filter); ui->set_log_tag(in.tag); ui->set_tool_option(in.option);
        ui->set_tool_output(in.output); ui->set_selected_package(in.package);
        ui->set_admin_status(in.message); ui->set_capture(in.capture);
        if (in.packages) ui->set_package_list(in.packages);
        ui->set_rss(std::make_shared<slint::VectorModel<int>>(rss_history));
        ui->set_peak(in.peak); ui->set_tool_state(in.state);
    });
    ui->on_query_tool([&](int tool,slint::SharedString value) {
        if (ui->get_device_index()<0 || ui->get_tool_busy() || ui->get_page()!=6 || serial.empty()) return;
        if (!live_sample) reset_tool();
        if (tool==6) ui->set_selected_package(value);
        ui->set_tool_busy(true);
        tool_worker=std::async(std::launch::async,[&,closing,id=serial,epoch=tool_epoch,tool,
            filter=std::string(value),option=ui->get_tool_option(),third=ui->get_third_party(),
            tag=std::string(ui->get_log_tag())] {
            std::string data;
            bool ok=false;
            try {
                data=McpHost::query_device(id,tool,filter,option,third,tag);
                ok=true;
            } catch (const std::exception &e) { std::cerr<<"Device query: "<<e.what()<<'\n'; }
            if (closing->load()) return;
            std::map<std::string,std::string> icons;
            if(tool==0 && ok && !ui_test)try{icons=android_bridge::icons(id,data);}catch(...){}
            slint::invoke_from_event_loop([&,closing,id,epoch,tool,ok,icons=std::move(icons),data=std::move(data)]() mutable {
                if (closing->load()) return;
                ui->set_tool_busy(false);
                if (epoch!=tool_epoch || serial!=id || ui->get_device_index()<0) return;
                if (!ok || data.empty()) { ui->set_tool_state(ok?2:3); return; }
                if (tool==3) {
                    auto bytes=std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(data.data()),data.size());
                    auto image=slint::Image::load_from_data(bytes,"png");
                    if (!image.size().width) { ui->set_tool_state(3); return; }
                    screenshot=std::move(data);
                    ui->set_capture(image);
                } else {
                    if (tool==0) {
                        std::istringstream input(data);
                        std::vector<slint::SharedString> packages;
                        for (std::string name;std::getline(input,name);)
                            if (!name.empty()) packages.emplace_back(name);
                        std::sort(packages.begin(),packages.end(),[](const auto &a,const auto &b) {
                            return std::string_view(a)<std::string_view(b);
                        });
                        std::vector<slint::Image> art;
                        for(auto &pkg:packages){
                            auto &bytes=icons[std::string(pkg)];
                            if(bytes.empty())art.emplace_back();
                            else art.emplace_back(slint::Image::load_from_data(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes.data()),bytes.size()),"png"));
                        }
                        ui->set_pkg_icons(std::make_shared<slint::VectorModel<slint::Image>>(art));
                        ui->set_package_list(std::make_shared<slint::VectorModel<slint::SharedString>>(packages));
                    }
                    if (tool==1) {
                        std::istringstream input(data);
                        uint64_t total=0;double cpu_total=0;
                        for (std::string line;std::getline(input,line);) {
                            std::istringstream fields(line); std::string pid,user; uint64_t kib;
                            double pct=0;
                            if (fields>>pid>>user>>kib) {total+=kib;if(fields>>pct)cpu_total+=pct;}
                        }
                        if(cpu_history.size()>=60)cpu_history.erase(cpu_history.begin());
                        cpu_history.push_back(int(cpu_total+.5));
                        ui->set_proc_cpu(std::make_shared<slint::VectorModel<int>>(cpu_history));
                        ui->set_proc_peak(std::max(100,*std::max_element(cpu_history.begin(),cpu_history.end())));
                        if (rss_history.size()>=60) rss_history.erase(rss_history.begin());
                        rss_history.push_back(int(total/1024));
                        ui->set_peak(std::max(1,*std::max_element(rss_history.begin(),rss_history.end())));
                        ui->set_rss(std::make_shared<slint::VectorModel<int>>(rss_history));
                    }
                    ui->set_tool_output(slint::SharedString(data));
                }
                ui->set_tool_state(tool==6?4:1);
            });
        });
    });
    hub::Logstream log_stream;
    slint::Timer log_timer;
    if(!ui_test)log_timer.start(slint::TimerMode::Repeated,std::chrono::milliseconds(400),[&]{
        bool active=ui->get_live()&&ui->get_tool_index()==2&&ui->get_page()==6&&ui->get_device_index()>=0;
        auto text=log_stream.poll(active?serial:"",std::string(ui->get_tool_filter()),std::string(ui->get_log_tag()),ui->get_tool_option());
        if(!active||text.empty())return;
        ui->set_tool_output(slint::SharedString(text));ui->set_tool_state(1);
        std::vector<slint::SharedString> rows;std::vector<int> levels;
        std::istringstream in(text);
        for(std::string line;std::getline(in,line);){
            rows.emplace_back(line);levels.push_back(line.starts_with("E/")||line.starts_with("F/")?2:line.starts_with("W/")?1:line.starts_with("I/")?3:0);
        }
        ui->set_log_rows(std::make_shared<slint::VectorModel<slint::SharedString>>(rows));
        ui->set_log_levels(std::make_shared<slint::VectorModel<int>>(levels));
    });
    slint::Timer sampling;
    sampling.start(slint::TimerMode::Repeated,std::chrono::milliseconds(1500),[&] {
        int i=ui->get_tool_index();
        if (!ui->get_live() || ui->get_page()!=6 || i!=1 || ui->get_tool_busy() ||
            ui->get_transferring() || !std::string_view(ui->get_pending()).empty()) return;
        live_sample=true; ui->invoke_query_tool(i,ui->get_tool_filter()); live_sample=false;
    });
    ui->on_save_capture([&] {
        if (screenshot.empty() || ui->get_tool_index()!=3 || ui->get_tool_state()!=1) return;
        try {
            auto dir=fixture ? config.parent_path()/"Downloads" : download_folder();
            auto temp=files::temporary_folder(dir);
            struct Cleanup { fs::path path; ~Cleanup(){std::error_code ec;fs::remove_all(path,ec);} } cleanup{temp};
            auto src=temp/"capture.png";
            std::ofstream output(src,std::ios::binary);
            output.exceptions(std::ios::badbit|std::ios::failbit);
            output.write(screenshot.data(),screenshot.size());
            output.close();
            auto stamp=std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            auto path=dir/("Dny-"+std::to_string(stamp)+".png");
            fs::copy_file(src,path);
            ui->set_tool_output(slint::SharedString(utf8(path)));
        } catch (const std::exception &) {
            ui->set_tool_output(ui->get_language()?"Could not save screenshot":"保存截图失败，请检查下载目录");
        }
    });
    std::string query;
    auto update_selection = [&](bool first) {
        auto &pane = first ? left : right;
        int count = int(std::count(pane.marks.begin(), pane.marks.end(), true));
        auto index = std::find(pane.marks.begin(), pane.marks.end(), true) - pane.marks.begin();
        bool file = count == 1 && !pane.visible[index].folder;
        bool archive=file && (pane.visible[index].kind==4 || pane.visible[index].kind==5);
        bool runnable=file && (pane.visible[index].executable ||
            std::string_view(pane.visible[index].name).ends_with(".sh") ||
            (std::string_view(pane.visible[index].details).empty() && !archive));
        if (first) { ui->set_left_archive(archive); ui->set_left_runnable(runnable); }
        else { ui->set_right_archive(archive); ui->set_right_runnable(runnable); }
        if (first) ui->set_left_file(file);
        else ui->set_right_file(file);
        auto model = std::make_shared<slint::VectorModel<bool>>(pane.marks);
        if (first) { ui->set_left_marks(model); ui->set_left_count(count); }
        else { ui->set_right_marks(model); ui->set_right_count(count); }
    };
    bool active_left = true;
    auto pick = [&](bool first, int index, int mode) {
        active_left=first;
        auto &pane = first ? left : right;
        auto &marks = pane.marks;
        if (mode == 4 || index < 0) {
            marks.assign(marks.size(), mode == 4);
            pane.anchor = -1;
        } else if (size_t(index) < marks.size()) {
            if (mode == 3 && marks[index]) return;
            if (mode == 2 && pane.anchor >= 0) {
                marks.assign(marks.size(), false);
                std::fill(marks.begin() + std::min(index, pane.anchor),
                          marks.begin() + std::max(index, pane.anchor) + 1, true);
            } else {
                if (mode != 1) marks.assign(marks.size(), false);
                marks[index] = !marks[index];
                pane.anchor = index;
            }
        }
        update_selection(first);
    };
    ui->on_pick(pick);
    files::Task clipboard{},remaining{};
    std::set<std::string> clipboard_folders;
    auto clear_clipboard=[&] {
        clipboard={};
        clipboard_folders.clear();
        ui->set_clipboard_count(0);
        ui->set_cutting(false);
    };
    auto present = [&](bool first) {
        auto &pane = first ? left : right;
        auto &rows = pane.visible;
        rows.clear();
        for (const auto &row : pane.rows)
            if ((ui->get_show_hidden() || !std::string_view(row.name).starts_with('.')) &&
                (query.empty() || folded(std::string(row.name)).find(query) != std::string::npos))
                rows.push_back(row);
        if (pane.sort_key || pane.reverse) {
            std::sort(rows.begin(),rows.end(),[&](const Entry &a,const Entry &b) {
                if (a.folder!=b.folder) return a.folder;
                int cmp=0;
                if (pane.sort_key==1) {
                    auto x=std::string_view(a.bytes),y=std::string_view(b.bytes);
                    cmp=x.size()==y.size()?x.compare(y):(x.size()<y.size()?-1:1);
                } else if (pane.sort_key==2) cmp=std::string_view(a.modified).compare(std::string_view(b.modified));
                else if (pane.sort_key==3) cmp=std::string_view(a.extension).compare(std::string_view(b.extension));
                if (!cmp) cmp=std::string_view(a.name).compare(std::string_view(b.name));
                return pane.reverse?cmp>0:cmp<0;
            });
        }
        pane.marks.assign(rows.size(), false);
        pane.anchor = -1;
        update_selection(first);
        auto model = std::make_shared<slint::VectorModel<Entry>>(rows);
        pane.model=model;
        pane.images=std::any_of(rows.begin(),rows.end(),[](const auto &r){return r.kind==1;});
        pane.videos=std::any_of(rows.begin(),rows.end(),[](const auto &r){return r.kind==2;});
        if (first) ui->set_left_rows(model);
        else ui->set_right_rows(model);
    };
    ui->on_filter([&](slint::SharedString value) {
        query = folded(std::string(value));
        present(true);
        present(false);
    });
    ui->on_sort([&](bool first, bool reverse,int key) {
        auto &pane=first?left:right;
        std::set<std::string> selected;
        for (size_t i=0;i<pane.visible.size();++i)
            if (pane.marks[i]) selected.emplace(pane.visible[i].name);
        pane.reverse=reverse;
        pane.sort_key=key;
        present(first);
        for (size_t i=0;i<pane.visible.size();++i)
            pane.marks[i]=selected.contains(std::string(pane.visible[i].name));
        update_selection(first);
    });

    std::vector<SavedFolder> saved;
    std::map<std::string,std::vector<std::string>> history;
    const auto profiles=config.parent_path()/"devices";
    files::TrashIndex trash(ui_test?fs::path{}:config.parent_path());
    std::map<std::string,std::string> identities;
    auto key=[&](const std::string &id) {auto i=identities.find(id); return i==identities.end()?id:i->second;};
    auto on_device=[&](const std::string &id){return !id.empty() && (key(serial)==id || key(second)==id);};
    const auto history_file = config.parent_path() / "history";
    if (!ui_test) {
        std::ifstream input(history_file);
        std::string id, path;
        while (input >> std::quoted(id) >> std::quoted(path))
            if (!normalize(path).empty() && history[id].size()<100) history[id].push_back(path);
    }
    auto show_history = [&] {
        std::vector<slint::SharedString> list;
        for (const auto &path : history[key(device(active_left))]) list.emplace_back(path);
        ui->set_history(std::make_shared<slint::VectorModel<slint::SharedString>>(list));
        ui->set_left_back(left.cursor > 0);
        ui->set_left_forward(left.cursor+1 < int(left.trail.size()));
        ui->set_right_back(right.cursor > 0);
        ui->set_right_forward(right.cursor+1 < int(right.trail.size()));
    };
    std::vector<size_t> shown;
    bool modified=false, imported=false;
    const auto bookmarks = config.parent_path() / "bookmarks";
    if (!ui_test) {
        std::ifstream input(bookmarks);
        bool extended = input.peek() == '#';
        if (extended) { std::string version; std::getline(input,version); imported=version=="#3"; }
        SavedFolder item;
        while (input >> std::quoted(item.device) >> std::quoted(item.path)) {
            if (extended && !(input >> std::quoted(item.category) >> std::quoted(item.note))) break;
            if (item.device.empty() || normalize(item.path).empty()) continue;
            saved.push_back(item);
        }
    }
    std::vector<std::string> categories;
    int group_index = 1;
    auto group_file=config.parent_path()/"bookmark-groups.json";
    std::map<std::string,std::vector<std::string>> custom_groups;
    if (!ui_test) try { files::load_json(group_file).get_to(custom_groups); } catch (...) {}
    std::set<std::pair<std::string,std::string>> folded_groups;
    auto folds=config.parent_path()/"folds.json";
    if (!ui_test) try { files::load_json(folds).get_to(folded_groups); } catch (...) {}
    // Each profile supersedes the corresponding rows from the v3 shared files.
    // Leave legacy files intact so a rollback can still read them.
    std::set<std::string> profile_ids;
    if (!ui_test) {
        std::error_code ec;
        for (auto &f:fs::directory_iterator(profiles,ec)) try {
            if (f.path().extension()!=".json") continue;
            auto data=files::load_json(f.path());
            auto id=data.at("device").get<std::string>();
            if (id.empty() || f.path().stem().string()!=link_manager::digest(id)) continue;
            std::vector<SavedFolder> bookmarks_in;
            for (auto &row:data.at("bookmarks"))
                bookmarks_in.push_back({id,row.at(0),row.at(1),row.at(2)});
            auto names=data.at("groups").get<std::vector<std::string>>();
            auto folded=data.at("folded").get<std::vector<std::string>>();
            auto recent=data.at("history").get<std::vector<std::string>>();
            std::erase_if(saved,[&](auto &b){return b.device==id;});
            saved.insert(saved.end(),bookmarks_in.begin(),bookmarks_in.end());
            custom_groups[id]=names;history[id]=recent;
            std::erase_if(folded_groups,[&](auto &entry){return entry.first==id;});
            for (auto &name:folded) folded_groups.insert({id,name});
            profile_ids.insert(id);
        } catch (...) {std::cerr<<"Invalid device profile\n";}
        imported=imported || fs::exists(profiles/"imported",ec);
    }
    auto persist_profiles=[&] {
        if (ui_test && !fixture) return;
        for (const auto &[id,_]:history) if (!id.empty()) profile_ids.insert(id);
        for (const auto &[id,_]:custom_groups) if (!id.empty()) profile_ids.insert(id);
        for (const auto &b:saved) profile_ids.insert(b.device);
        for (const auto &id:profile_ids) {
            auto rows=files::Json::array(), folded=files::Json::array();
            for(auto &b:saved) if(b.device==id) rows.push_back({b.path,b.category,b.note});
            for(auto &f:folded_groups) if(f.first==id) folded.push_back(f.second);
            files::Json data={{"device",id},{"bookmarks",rows},{"groups",custom_groups[id]},{"folded",folded},{"history",history[id]}};
            auto dest=profiles/(link_manager::digest(id)+".json");
            if (files::load_json(dest)!=data) files::store_json(dest,data);
        }
        if (imported) files::store_json(profiles/"imported",true);
    };
    auto bind_profile=[&](const std::string &id,const std::string &physical) {
        if (physical.empty()) return;
        identities[id]=physical;
        trash.bind(id,physical);
        if (id==physical) return;
        auto aliased=std::any_of(saved.begin(),saved.end(),[&](auto &b){return b.device==id;});
        if(aliased) profile_ids.insert(id);
        for (auto &b:saved) if(b.device==id) b.device=physical;
        std::set<std::pair<std::string,std::string>> seen;
        std::erase_if(saved,[&](auto &b){return !seen.emplace(b.device,b.path).second;});
        auto merge=[&](auto &m) {
            if (!m.contains(id)) return;
            auto &values=m[physical];
            for (auto &v:m[id]) if (std::find(values.begin(),values.end(),v)==values.end()) values.push_back(v);
            m[id].clear();
        };
        merge(history); merge(custom_groups);
        if (history[physical].size()>100) history[physical].resize(100);
        for(auto &f:folded_groups) if(f.first==id) folded_groups.insert({physical,f.second});
        std::erase_if(folded_groups,[&](auto &f){return f.first==id;});
        if (!profile_ids.contains(id) && (history.contains(id) || custom_groups.contains(id))) profile_ids.insert(id);
    };
    auto update_bookmarks = [&] {
        if (!ui_test && !imported && !serial.empty() && ui->get_device_index()>=0) {
            for (const auto &dir:legacy_locations(argv[0])) {
                std::ifstream input(dir/"bookmarks.json");
                if (!input) continue;
                auto data=nlohmann::json::parse(input,nullptr,false);
                if (import_bookmarks(data,key(serial),saved)) {
                    imported=modified=true;
                    break;
                }
            }
        }
        auto previous = group_index > 0 && size_t(group_index) <= categories.size() ?
            categories[group_index-1] : std::string{};
        categories={""};
        std::stable_sort(saved.begin(),saved.end(),[](const auto &a,const auto &b) { return a.category < b.category; });
        auto add_group=[&](const std::string &name) {
            if (std::find(categories.begin(),categories.end(),name)==categories.end()) categories.push_back(name);
        };
        for (const auto &id:{serial,second}) if (!id.empty())
            for (const auto &name:custom_groups[key(id)]) add_group(name);
        for (const auto &item:saved) if (on_device(item.device)) add_group(item.category);
        std::vector<slint::SharedString> groups;
        for (const auto &name:categories)
            groups.emplace_back(name.empty() ? (ui->get_language() ? "Default" : "默认") : name);
        auto match = std::find(categories.begin(),categories.end(),previous);
        group_index = group_index==0 ? 0 : match!=categories.end() ? int(match-categories.begin())+1 : 1;
        ui->set_groups(std::make_shared<slint::VectorModel<slint::SharedString>>(groups));
        ui->set_group_index(group_index);
        std::vector<Bookmark> items;
        shown.clear();
        bool left_saved = false, right_saved = false;
        for (size_t i = 0; i < saved.size(); ++i) {
            const auto &item = saved[i];
            if (!on_device(item.device) || ui->get_device_index() < 0) continue;
            left_saved |= item.device==key(serial) && item.path == left.path;
            right_saved |= item.device==key(device(false)) && item.path == right.path;
            if (group_index && categories[group_index-1] != item.category) continue;
            bool first=shown.empty() || saved[shown.back()].category!=item.category || saved[shown.back()].device!=item.device;
            bool collapsed=!group_index && folded_groups.contains({item.device,item.category});
            if (collapsed && !first) continue;
            shown.push_back(i);
            Bookmark row{};
            row.path=slint::SharedString(item.path);
            row.group_id=int(std::find(categories.begin(),categories.end(),item.category)-categories.begin());
            row.category=slint::SharedString(item.category);
            row.note=slint::SharedString(item.note);
            if (!second.empty()) row.device=slint::SharedString(item.device);
            row.first=first; row.collapsed=collapsed;
            items.push_back(row);
        }
        ui->set_left_saved(left_saved);
        ui->set_right_saved(right_saved);
        ui->set_bookmarks(std::make_shared<slint::VectorModel<Bookmark>>(items));
        if (modified && !ui_test) try {persist_profiles();modified=false;} catch (...) {std::cerr<<"Cannot store bookmarks\n";}
    };
    ui->on_filter_group([&](int index) {
        if (index<0 || size_t(index)>categories.size()) return;
        group_index = index;
        update_bookmarks();
    });
    ui->on_create_group([&](slint::SharedString value) {
        std::string group(value);
        if (serial.empty() || group.find_first_not_of(" \t")==group.npos ||
            group.find_first_of("\r\n")!=group.npos || group.size()>96) return false;
        group=group.substr(group.find_first_not_of(" \t"));
        group.resize(group.find_last_not_of(" \t")+1);
        if (group=="默认" || group=="历史" || group=="Default" || group=="History" ||
            std::find(categories.begin(),categories.end(),group)!=categories.end()) return false;
        auto &list=custom_groups[key(serial)];
        list.push_back(group);
        if (!ui_test) try { persist_profiles(); }
        catch (...) { list.pop_back(); return false; }
        update_bookmarks();
        group_index=int(std::find(categories.begin(),categories.end(),group)-categories.begin())+1;
        update_bookmarks(); return true;
    });
    ui->on_change_language([&](int lang) { change_language(lang); update_bookmarks(); });
    ui->on_annotate([&](int index, slint::SharedString group, slint::SharedString note) {
        if (size_t(index) >= shown.size()) return;
        auto &item = saved[shown[index]];
        item.category = std::string(group);
        item.note = std::string(note);
        modified = true;
        update_bookmarks();
    });
    ui->on_mark([&](bool first) {
        if (serial.empty()) return;
        SavedFolder item{key(device(first)), first ? left.path : right.path};
        if (!std::erase(saved, item)) { saved.push_back(item); group_index=1; }
        modified = true;
        update_bookmarks();
    });
    ui->on_fold([&](int i) {
        if (size_t(i)>=shown.size()) return;
        auto &b=saved[shown[i]];
        if (!folded_groups.erase({b.device,b.category})) folded_groups.insert({b.device,b.category});
        if (!ui_test) try { persist_profiles(); } catch (...) {}
        update_bookmarks();
    });
    ui->on_reorder([&](int i,int delta) {
        if (!delta || size_t(i)>=shown.size()) return;
        auto a=shown[i],b=shown[std::clamp(i+delta,0,int(shown.size())-1)];
        if (saved[a].device!=saved[b].device) return;
        auto item=saved[a];
        item.category=saved[b].category;
        saved.erase(saved.begin()+a); saved.insert(saved.begin()+b,item);
        modified=true; update_bookmarks();
    });
    ui->on_remove_bookmark([&](int i) {
        if (size_t(i) >= shown.size()) return;
        saved.erase(saved.begin() + shown[i]);
        modified = true;
        update_bookmarks();
    });
    slint::Timer notice;
    auto status = [&](int code) {
        notice.stop();
        ui->set_status(code);
        if (code > 1) notice.start(slint::TimerMode::SingleShot, std::chrono::seconds(4),
                                  [&] { ui->set_status(0); });
    };
    using Clock=std::chrono::steady_clock;
    struct Snapshot {
        std::string id,path;
        Clock::time_point created;
        Rows rows;
    };
    std::vector<Snapshot> cache;
    adb::ListChannel channels[3];
    std::future<void> prefetch;
    unsigned generation=0;
    ui->on_preload([&](bool first,int index) {
        auto &pane=first?left:right;
        if (ui_test || ui->get_page()!=0 || ui->get_transferring() || pane.busy ||
            size_t(index)>=pane.visible.size() || !pane.visible[index].folder ||
            (prefetch.valid() && prefetch.wait_for(std::chrono::seconds(0))!=std::future_status::ready)) return;
        auto path=files::child(pane.path,std::string(pane.visible[index].name));
        auto id=device(first);
        for (auto &s:cache) if (s.id==id && s.path==path) return;
        prefetch=std::async(std::launch::async,[&,id,path,closing,epoch=generation] {
            try {
                auto rows=parse_listing(channels[2].list(id,path));
                if (rows.size()>3000 || closing->load()) return;
                slint::invoke_from_event_loop([&,id,path,closing,epoch,rows=std::move(rows)]() mutable {
                    if (closing->load() || epoch!=generation || !attached(id)) return;
                    if (cache.size()>=12) cache.erase(cache.begin());
                    cache.push_back({id,path,Clock::now(),std::move(rows)});
                });
            } catch (...) {}
        });
    });
    auto publish = [&](bool first,bool failed,Rows rows) {
        auto &state=first ? left : right;
        if (!failed) {
            auto &recent = history[key(device(first))];
            std::erase(recent,state.path);
            recent.insert(recent.begin(),state.path);
            if (recent.size()>100) recent.pop_back();
            show_history();
        }
        state.busy = false;
        state.rows = std::move(rows);
        present(first);
        auto pos = state.positions.find(state.path);
        float y = pos==state.positions.end() ? 0.f : pos->second;
        if (!state.locate.empty()) {
            for (size_t i=0;i<state.visible.size();++i) {
                if (std::string_view(state.visible[i].name)!=state.locate) continue;
                pick(first,int(i),0);
                y=-44.f*float(i>2?i-2:0);
                break;
            }
            state.locate.clear();
        }
        if (first) {
            ui->set_left_scroll(y);
            ui->set_left_failed(failed);
            ui->set_left_busy(false);
        } else {
            ui->set_right_scroll(y);
            ui->set_right_failed(failed);
            ui->set_right_busy(false);
        }
        update_bookmarks();
    };
    auto load = [&](bool first, std::string path, bool reuse=false) {
        auto &pane = first ? left : right;
        if (pane.busy || ui->get_transferring() || !std::string_view(ui->get_pending()).empty()) return;
        path = normalize(path);
        if (path.empty()) { status(4); return; }
        if (query.empty() && !pane.rows.empty()) {
            if (pane.positions.size()>=100) pane.positions.erase(pane.positions.begin());
            pane.positions[pane.path] = first ? ui->get_left_scroll() : ui->get_right_scroll();
        }
        if (pane.cursor < 0 || pane.trail[pane.cursor] != path) {
            pane.trail.resize(pane.cursor+1);
            pane.trail.push_back(path);
            if (pane.trail.size()>100) pane.trail.erase(pane.trail.begin());
            pane.cursor = int(pane.trail.size())-1;
        }
        show_history();
        const bool revisit=reuse && path!=pane.path && pane.locate.empty();
        pane.path = path;
        if (first) ui->set_left_path(slint::SharedString(path));
        else ui->set_right_path(slint::SharedString(path));
        auto now=Clock::now();
        std::erase_if(cache,[&](const Snapshot &item) {
            return !attached(item.id) || now-item.created>=std::chrono::seconds(4) ||
                   (!revisit && item.id==device(first) && item.path==path);
        });
        if (revisit) {
            for (auto it=cache.rbegin();it!=cache.rend();++it) {
                if (it->id!=device(first) || it->path!=path) continue;
                publish(first,false,it->rows);
                return;
            }
        }
        pane.busy = true;
        if (first) ui->set_left_busy(true);
        else ui->set_right_busy(true);
        pane.worker = std::async(std::launch::async, [&, first, path, id=device(first), closing] {
            Rows rows;
            bool failed = true;
            try {
                if (!id.empty()) {
                    rows = parse_listing(channels[first?0:1].list(id,path,!ui_test));
                    failed = false;
                }
            } catch (const std::exception &e) { std::cerr << e.what() << '\n'; }
            if (closing->load()) return;
            slint::invoke_from_event_loop([&, first, closing, failed, id, path, rows=std::move(rows)]() mutable {
                if (closing->load()) return;
                auto &state = first ? left : right;
                if (state.path!=path || device(first)!=id) failed=true;
                if (!failed && rows.size()<=3000 && state.locate.empty()) {
                    if (cache.size()>=12) cache.erase(cache.begin());
                    cache.push_back({id,path,Clock::now(),rows});
                }
                publish(first,failed,failed?Rows{}:std::move(rows));
            });
        });
    };
    std::future<void> discovery, transfer;
    link_manager::Link links(config.parent_path()/"trusted-lan");
    bool scanning=false;
    std::future<void> watch_folder;
    slint::Timer folder_timer;
    if(!ui_test)folder_timer.start(slint::TimerMode::Repeated,std::chrono::seconds(3),[&,side=false]()mutable{
        if(ui->get_page()!=0 || ui->get_editing()||ui->get_viewing()||ui->get_transferring()||ui->get_device_index()<0||
           !std::string_view(ui->get_pending()).empty()||(watch_folder.valid()&&watch_folder.wait_for(std::chrono::seconds(0))!=std::future_status::ready))return;
        side=!side;auto &pane=side?left:right;
        if(pane.busy||pane.rows.size()>3000||std::count(pane.marks.begin(),pane.marks.end(),true)>0)return;
        watch_folder=std::async(std::launch::async,[&,closing,first=side,id=device(side),path=pane.path,epoch=generation]{
            try{
                auto rows=parse_listing(adb::detailed_list(id,path));
                if(closing->load())return;
                slint::invoke_from_event_loop([&,closing,first,id,path,epoch,rows=std::move(rows)]()mutable{
                    if(closing->load()||epoch!=generation||id!=device(first)||ui->get_page()!=0||ui->get_transferring()||!std::string_view(ui->get_pending()).empty())return;
                    auto &pane=first?left:right;
                    if(pane.busy||pane.path!=path||std::count(pane.marks.begin(),pane.marks.end(),true)>0)return;
                    if(std::equal(rows.begin(),rows.end(),pane.rows.begin(),pane.rows.end(),[](auto &a,auto &b){return a.name==b.name&&a.details==b.details&&a.folder==b.folder;}))return;
                    pane.positions[path]=first?ui->get_left_scroll():ui->get_right_scroll();
                    cache.clear();publish(first,false,std::move(rows));
                });
            }catch(...){}
        });
    });
    int queued_action=0;
    std::string queued_device;
    slint::Timer link_timer;
    auto scan = [&](int action,bool force) {
        if (scanning) {
            if (action) { queued_action=action; queued_device=serial; }
            return;
        }
        if ((force || action) && (left.busy || right.busy || ui->get_transferring() || ui->get_editing() ||
            ui->get_viewing() || !std::string_view(ui->get_pending()).empty())) return;
        scanning=true;
        if (action || force) ui->set_link_busy(true);
        if (force) { ui->set_left_busy(true); ui->set_right_busy(true); }
        discovery=std::async(std::launch::async,[&,closing,action,force,current=serial,known=identities,
            allowRestart=!left.busy && !right.busy && !ui->get_transferring() && !ui->get_editing(),
            ip=std::string(ui->get_phone_ip()),port=std::string(ui->get_phone_port()),trust=ui->get_trusted()]() mutable {
            link_manager::Result r;
            if (ui_test) {
                // Test/screenshot modes never enable networking, including on a trusted machine.
                try {
                    std::istringstream lines(adb::run({"devices"}));
                    std::string line,id,state;
                    while (std::getline(lines,line)) {
                        std::istringstream row(line);
                        if (row>>id>>state && state=="device") r.devices.push_back(id);
                    }
                    if (!r.devices.empty()) r.selected=r.devices.front();
                } catch (...) {}
            } else r=links.update(current,action,ip,port,trust,allowRestart);
            std::erase_if(known,[&](const auto &p){return !r.has(p.first);});
            if (!ui_test) for (auto &id:r.devices) if(!known.contains(id)) {
                auto value=lite::identity(id);
                known[id]=value.empty()?id:value;
            }
            if (closing->load()) return;
            slint::invoke_from_event_loop([&,closing,current,action,force,known=std::move(known),r=std::move(r)]() mutable {
                if (closing->load()) return;
                scanning=false;
                ui->set_link_busy(false);
                if (force) { ui->set_left_busy(false); ui->set_right_busy(false); }
                if (current!=serial) return;
                for (auto &[id,physical]:known)
                    if (!identities.contains(id) || identities.at(id)!=physical) bind_profile(id,physical);
                identities=std::move(known);
                auto presentId=[&](const auto &id) {
                    return std::find(r.devices.begin(),r.devices.end(),id)!=r.devices.end();
                };
                pairMissing=!second.empty() && (!presentId(second) || !presentId(serial));
                if (pairMissing && ui->get_transferring()) pairInterrupted=true;
                if (!second.empty() && !action) r.selected=presentId(serial)?serial:"";
                bool online=!r.selected.empty();
                bool changed=(online != (ui->get_device_index()>=0)) || (online && serial!=r.selected);
                if (changed && !force && (left.busy || right.busy || ui->get_transferring() ||
                    ui->get_editing() || ui->get_viewing() || !std::string_view(ui->get_pending()).empty())) {
                    host.bind_device(second.empty()?r.selected:std::string{});
                    if (second.empty()) ui->set_dual(false);
                    return;
                }
                bool peerChanged=!second.empty() && (std::find(r.devices.begin(),r.devices.end(),second)!=r.devices.end())==peerOffline;
                if (online) serial=r.selected;
                host.bind_device(r.selected);
                std::vector<slint::SharedString> found;
                for (auto &id:r.devices) found.emplace_back(id);
                if (devices!=found || force) {
                    devices=found;
                    ui->set_devices(std::make_shared<slint::VectorModel<slint::SharedString>>(devices));
                }
                auto it=std::find(devices.begin(),devices.end(),slint::SharedString(serial));
                ui->set_device_index(!online || it==devices.end() ? -1 : int(it-devices.begin()));
                ui->set_dual(r.notice==link_manager::Ready);
                ui->set_remembered(r.remembered);
                if (!r.ip.empty() && (action || force)) ui->set_phone_ip(slint::SharedString(r.ip));
                if (force && r.remembered) ui->set_phone_port(slint::SharedString(std::to_string(r.port)));
                if (action || changed || force || r.notice==link_manager::Changed || r.notice==link_manager::Mismatch ||
                    r.notice==link_manager::Ready || r.notice==link_manager::Waiting)
                    ui->set_link_message(link_manager::message(r.notice, ui->get_language()));
                if (!force && !changed) {
                    if (peerChanged && online && !right.busy && !ui->get_transferring() && !ui->get_editing() &&
                        !ui->get_viewing() && std::string_view(ui->get_pending()).empty()) {
                        peerOffline=!peerOffline;
                        if (peerOffline) {
                            right.rows.clear(); present(false); ui->set_right_failed(true);
                            ++generation; cache.clear();
                        } else load(false,right.path);
                    }
                    return;
                }
                if (changed && ui->get_page()==9) ui->invoke_load_bin();
                if (changed) { clear_tool(); clear_clipboard(); ui->set_can_retry(!remaining.names.empty() && attached(remaining.device)); }
                ++generation; cache.clear();
                tick=0; ui->set_memory(""); sync_colors();
                if (!online) {
                    left.rows.clear(); right.rows.clear();
                    present(true); present(false);
                    ui->set_left_failed(true); ui->set_right_failed(true);
                    update_bookmarks();
                    return;
                }
                load(true,left.path);
                load(false,right.path);
            });
        });
    };
    auto refresh=[&] { scan(0,true); };
    ui->on_refresh_devices(refresh);
    ui->on_link_action([&](int action) {
        if (action==link_manager::Direct && ui->get_mcp_state()>0) {
            ui->set_link_message(ui->get_language()?"Stop MCP before connecting manually.":"手动连接前请先停止 MCP。");
            return;
        }
        scan(action,false);
    });
    if (!ui_test) link_timer.start(slint::TimerMode::Repeated,std::chrono::milliseconds(500),[&,cycle=0]() mutable {
        if (scanning) return;
        if (queued_action) {
            int action=queued_action; queued_action=0;
            if (queued_device==serial) scan(action,false);
        }
        else if (++cycle%4==0) scan(0,false);
    });
    ui->on_browse([&](bool first, int index) {
        active_left=first;
        auto &pane = first ? left : right;
        if (index == -2 && ui->get_device_index() < 0) { refresh(); return; }
        std::string path = pane.path;
        if (pane.busy || ui->get_transferring()) return;
        if (index == -4 && pane.cursor>0) path = pane.trail[--pane.cursor];
        else if (index == -5 && pane.cursor+1 < int(pane.trail.size())) path = pane.trail[++pane.cursor];
        else if (index == -3) path = first ? "/sdcard" : "/data";
        else if (index == -1) path += "/..";
        else if (index >= 0) {
            if (size_t(index) >= pane.visible.size() || !pane.visible[index].folder) return;
            path += "/" + std::string(pane.visible[index].name);
        }
        if (index != -2) ui->set_query("");
        load(first, path, index!=-2);
    });
    // Keep the editable path intact. Trim the idle label at UTF-8 boundaries,
    // preferring complete trailing components over a partial directory name.
    ui->on_display_path([](slint::SharedString value,float width) {
        std::string_view path(value);
        auto cost=[](unsigned char c) {
            if (c>=128) return 14;
            if (std::string_view("iIl./!|: ").find(c)!=std::string_view::npos) return 5;
            return std::string_view("WMwm@%").find(c)!=std::string_view::npos?12:8;
        };
        int room=std::max(0,int(width)-5);
        size_t start=path.size(),suffix=start;
        while (start) {
            size_t prev=start-1;
            while (prev && (static_cast<unsigned char>(path[prev])&192)==128) --prev;
            room-=cost(path[prev]);
            if (room<0) break;
            if (room>=18) suffix=prev;
            start=prev;
        }
        if (!start) return value;
        auto slash=path.find('/',suffix);
        if (slash!=path.npos && slash-suffix<=8) suffix=slash;
        return slint::SharedString("..."+std::string(path.substr(suffix)));
    });
    ui->on_edit_path([&](bool first, slint::SharedString path) {
        active_left=first;
        ui->set_query("");
        load(first, std::string(path));
    });
    ui->on_forget_path([&](int i) {
        auto &recent = history[key(device(active_left))];
        if (size_t(i) >= recent.size()) return;
        recent.erase(recent.begin() + i);
        show_history();
    });
    ui->on_revisit([&](int i,bool first) {
        if (size_t(i)>=history[key(device(active_left))].size() || (first ? left : right).busy) return;
        ui->set_query(""); ui->set_page(0);
        load(first,history[key(device(active_left))][i]);
    });
    ui->on_open_bookmark([&](int i, bool first) {
        if (size_t(i) >= shown.size()) return;
        ui->set_page(0);
        ui->set_query("");
        load(first, saved[shown[i]].path);
    });
    ui->on_assign_right([&](int i) {
        if (size_t(i)>=devices.size() || left.busy || right.busy || ui->get_transferring() || ui->get_link_busy()) return;
        pairMissing=false; wait_peer=false; peerOffline=false;
        second=std::string(devices[i]);
        if (second==serial) second.clear();
        ui->set_right_device(slint::SharedString(second));
        ui->set_can_retry(!remaining.names.empty() && attached(remaining.device));
        right.trail.clear(); right.cursor=-1; right.positions.clear(); right.rows.clear();
        clear_clipboard(); ++generation; cache.clear(); ui->set_query("");
        load(false,"/data");
    });
    ui->on_choose_device([&](int i) {
        if (ui->get_link_busy() || ui->get_mcp_state() > 0 || i < 0 || size_t(i) >= devices.size() || ui->get_transferring()) return;
        ++generation; cache.clear();
        wait_peer=false; pairMissing=false; peerOffline=false;
        serial = std::string(devices[i]);
        clear_tool(); clear_clipboard(); ui->set_can_retry(!remaining.names.empty() && attached(remaining.device));
        if (serial==second) { second.clear(); ui->set_right_device(""); }
        ui->set_trusted(false); ui->set_dual(false); ui->set_phone_ip("");
        ui->set_device_index(i);
        left.cursor = right.cursor = -1;
        left.trail.clear(); right.trail.clear();
        left.positions.clear(); right.positions.clear();
        left.rows.clear(); right.rows.clear();
        ui->set_memory(""); tick = 0; sync_colors();
        ui->set_query("");
        load(true, "/sdcard");
        load(false, "/data");
    });

#ifdef _WIN32
    std::unique_ptr<FileDrop> drop;
#else
    ui->set_transfer_panel(true);
    bool edge_drag=false;
    std::vector<fs::path> drag_folders;
    slint::Timer desktop_events;
#ifndef __APPLE__
    desktop_events.start(slint::TimerMode::Repeated,std::chrono::milliseconds(16),[] { desktop::pump(); });
#endif
#endif
    std::vector<fs::path> media_folders;
    ui->set_desktop_drag(true);
    lite::Bridge bridge;
    bridge.bundle=program_folder(argv[0])/"editor";
    bridge.drafts=config.parent_path()/"LiteXL";
    slint::Timer editor_events;
    editor_events.start(slint::TimerMode::Repeated,std::chrono::milliseconds(300),[&] {
        for (const auto &event:bridge.poll()) {
            if (event.saved) {
                ++generation; cache.clear();
                if (!ui->get_transferring() && !ui->get_link_busy()) {
                    if (!left.busy && device(true)==event.device && left.path==event.folder) load(true,left.path);
                    if (!right.busy && device(false)==event.device && right.path==event.folder) load(false,right.path);
                }
            }
            if (!event.message.empty()) {
                ui->set_toast(slint::SharedString(event.message));
                status(17);
            }
        }
    });
    files::Task job{}, editor{};
    editor_ui::Search find;
    std::vector<size_t> pages;
    ui->on_render_line(editor_ui::tokenize);
    ui->on_line_numbers([](slint::SharedString data) {
        std::string_view text(data);
        std::string numbers="1";
        int line=1;
        for (auto c:text) if (c=='\n') numbers+="\n"+std::to_string(++line);
        return slint::SharedString(numbers);
    });
    std::string before_edit;
    ui->on_indent([&](slint::SharedString value) {
        std::string next(value);
        auto previous=std::exchange(before_edit,next);
        if (next.size()!=previous.size()+1 || !ui->get_editing() || ui->get_readonly()) return;
        size_t pos=0;
        while (pos<previous.size() && next[pos]==previous[pos]) ++pos;
        if (next[pos]!='\n' || next.compare(pos+1,next.npos,previous,pos,previous.npos)!=0) return;
        auto start=pos?previous.rfind('\n',pos-1):std::string::npos;
        auto line=previous.substr(start+1,pos-(start+1));
        auto pad=line.substr(0,line.find_first_not_of(" \t"));
        auto last=line.find_last_not_of(" \t\r");
        if (last!=line.npos && std::string_view("{[:(").find(line[last])!=std::string::npos) pad+="    ";
        if (pad.empty() || next.size()+pad.size()>files::limit) return;
        before_edit.insert(pos+1,pad);
        ui->set_draft(slint::SharedString(before_edit));
        ui->invoke_highlight(int(pos+1+pad.size()),int(pos+1+pad.size()));
    });
    ui->on_preview_code([&] {
        std::istringstream input{std::string(ui->get_draft())};
        std::vector<slint::SharedString> lines;
        std::string line;
        while (std::getline(input,line)) {
            if (line.ends_with('\r')) line.pop_back();
            lines.emplace_back(line);
        }
        ui->set_code_lines(std::make_shared<slint::VectorModel<slint::SharedString>>(lines));
        ui->set_syntax(true);
    });

    std::atomic_uint photo_epoch=0;
    files::ThumbCache thumbs(ui_test&&!preview_test?fs::path{}:config.parent_path()/"thumbnails");
    std::map<std::string,std::string> gallery_stamps;
    auto player_file=config.parent_path()/"players.json";
    if(!ui_test) try {
        auto p=files::load_json(player_file);
        ui->set_audio_player(std::clamp(p.value("audio",0),0,4));
        ui->set_video_player(std::clamp(p.value("video",0),0,4));
        ui->set_audio_path(slint::SharedString(p.value("audio_path","")));
        ui->set_video_path(slint::SharedString(p.value("video_path","")));
    } catch (...) {}
#ifdef _WIN32
    ui->set_player_picker(true);
    ui->on_browse_player([&](bool audio) {
        std::wstring path(32768,0);
        OPENFILENAMEW dialog{};
        dialog.lStructSize=sizeof(dialog); dialog.hwndOwner=ui->window().win32_hwnd();
        dialog.lpstrFilter=L"Windows (*.exe)\0*.exe\0\0";
        dialog.lpstrFile=path.data();dialog.nMaxFile=DWORD(path.size());
        dialog.Flags=OFN_EXPLORER|OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
        if(!GetOpenFileNameW(&dialog)) return;
        auto selected=slint::SharedString(utf8(fs::path(path.c_str())));
        if(audio) ui->set_audio_path(selected); else ui->set_video_path(selected);
        ui->invoke_save_players();
    });
#endif
    ui->on_save_players([&] {
        if(ui_test) return;
        try {
            auto audio=std::string(ui->get_audio_path()),video=std::string(ui->get_video_path());
            files::store_json(player_file,{{"audio",ui->get_audio_player()},{"video",ui->get_video_player()},
                {"audio_path",audio},{"video_path",video}});
            if ((ui->get_audio_player()==4 && !fs::u8path(audio).is_absolute()) ||
                (ui->get_video_player()==4 && !fs::u8path(video).is_absolute())) {
                ui->set_toast(ui->get_language()?"Enter the full player path and click Apply":"请输入播放器完整路径并点击应用");
                status(17);
            } else status(2);
        } catch (...) {status(3);}
    });
    ui->on_manage_mcp([&](int option) {
        if(ui_test && !fixture && option!=-1) return;
        const auto &list=access_log::tools();
        auto base=config.parent_path();
        access_log::Policy policy(base);
        if(option!=-1 && (!ui_test || fixture)) {
            if(!policy.valid || option==-2) for(auto &t:list) policy.denied.insert(t.first);
            if(option==-3) policy.denied.clear();
            else if(size_t(option)<list.size()) {
                auto &name=list[option].first;
                if(!policy.denied.erase(name)) policy.denied.insert(name);
            }
            try {files::store_json(base/"mcp-disabled.json",policy.denied);}
            catch (...) {status(3);}
            policy=access_log::Policy(base);
        }
        std::vector<AccessRow> rows;
        int enabled=0;
        for(auto &[name,note]:list) {
            bool allow=policy.allows(name);
            enabled+=allow;
            rows.push_back({.name=slint::SharedString(name),.note=slint::SharedString(note),.allowed=allow});
        }
        ui->set_policy_error(!policy.valid);
        ui->set_enabled_count(enabled);
        ui->set_access_rows(std::make_shared<slint::VectorModel<AccessRow>>(rows));
        if(ui->get_page()==7 && !ui_test) {
            std::string logs;
            for(auto &file:access_log::records(base)) {
                std::ifstream input(file);
                std::string line;
                if(std::getline(input,line) && line.size()<256) logs+=line+"\n";
            }
            ui->set_audit(slint::SharedString(logs));
        }
    });
#include "list_previews.inc"
    ui->on_clear_thumbs([&] {recent_previews.clear();reset_previews(left,preview_left);reset_previews(right,preview_right);++photo_epoch;ui->set_cache_size(slint::SharedString(files::volume(thumbs.trim(0))));});
    std::vector<files::BinRow> bin_entries;
    std::future<void> bin_worker;
    std::string bin_id;
    ui->on_settings_load([&] {
        ui->invoke_manage_mcp(-1);
        ui->set_cache_size(slint::SharedString(files::volume(thumbs.trim(cache_bytes()))));
    });
    ui->on_load_bin([&] {
        if(ui->get_bin_busy()) return;
        bin_id=serial;
        ui->set_bin_device(slint::SharedString(serial));
        bin_entries.clear();
        ui->set_bin_rows(std::make_shared<slint::VectorModel<TrashRow>>());
        ui->set_bin_size("0 B"); ui->set_bin_failed(false);
        if(ui_test || serial.empty() || ui->get_device_index()<0) return;
        ui->set_bin_busy(true);
        bin_worker=std::async(std::launch::async,[&,closing,id=serial] {
            std::vector<files::BinRow> data;
            bool error=false;
            try {data=files::measure_trash(id,trash.list(id),*closing);}
            catch (...) {error=true;}
            if(closing->load()) return;
            slint::invoke_from_event_loop([&,closing,id,error,data=std::move(data)]() mutable {
                if(closing->load()) return;
                ui->set_bin_busy(false);
                if(id!=serial || ui->get_device_index()<0) {
                    if(ui->get_page()==9) ui->invoke_load_bin();
                    return;
                }
                ui->set_bin_failed(error);
                bin_entries=std::move(data);
                uint64_t total=0;
                bool partial=false;
                std::vector<TrashRow> rows;
                for(auto &item:bin_entries) {
                    if(item.kib>=0) total+=uint64_t(item.kib)*1024;
                    else partial=true;
                    rows.push_back({.name=slint::SharedString(item.path.substr(item.path.rfind('/')+1)),.path=slint::SharedString(item.path),
                        .size=slint::SharedString(item.kib>=0?files::volume(uint64_t(item.kib)*1024):"—"),.folder=item.folder});
                }
                ui->set_bin_size(slint::SharedString((partial?"≥ ":"")+files::volume(total)));
                ui->set_bin_rows(std::make_shared<slint::VectorModel<TrashRow>>(rows));
            });
        });
    });
    std::vector<std::string> gallery;
    std::future<void> thumbnails;

    auto show_strip=[&] {
        ++photo_epoch;
        ui->set_thumbnails(std::make_shared<slint::VectorModel<slint::Image>>());
        if (gallery.size()<2 || ui_test) return;
        auto at=std::find(gallery.begin(),gallery.end(),editor.names.front());
        if (at==gallery.end()) return;
        int index=int(at-gallery.begin());
        std::vector<std::pair<int,std::string>> nearby;
        int start=std::max(0,index-3);
        for (int i=start;i<std::min(index+4,int(gallery.size()));++i)
            nearby.emplace_back(i-index,files::child(editor.folder,gallery[i]));
        auto epoch=photo_epoch.load();
        std::map<std::string,std::string> stamps;
        for(auto &[delta,path]:nearby) if (gallery_stamps.contains(path)) stamps[path]=gallery_stamps.at(path);
        thumbnails=std::async(std::launch::async,[&,closing,id=editor.device,epoch,nearby,cap=cache_bytes(),stamps=std::move(stamps),old=std::move(thumbnails)] {
            if (old.valid()) old.wait();
            std::vector<std::pair<int,std::string>> strip;
            for (auto &[delta,path]:nearby) {
                if (closing->load() || epoch!=photo_epoch) return;
                try {
                    std::string stamp=stamps.contains(path)?stamps.at(path):"";
                    auto png=thumbs.get(stamp);
                    if (png.empty()) {
                        files::Task img{};
                        auto raw=files::read(id,path,&img);
                        png=mcp::resize_png(raw,1,140);
                        thumbs.put(stamp,png);
                    }
                    strip.emplace_back(delta,std::move(png));
                } catch (...) {}
            }
            if (closing->load()) return;
            thumbs.trim(cap);
            slint::invoke_from_event_loop([&,closing,epoch,strip=std::move(strip)] {
                if (closing->load() || epoch!=photo_epoch || !ui->get_gallery()) return;
                std::vector<slint::Image> images;
                std::vector<int> offsets;
                for (const auto &[delta,png]:strip) {
                    auto bytes=std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(png.data()),png.size());
                    images.push_back(slint::Image::load_from_data(bytes,"png"));
                    offsets.push_back(delta);
                }
                ui->set_offsets(std::make_shared<slint::VectorModel<int>>(offsets));
                ui->set_thumbnails(std::make_shared<slint::VectorModel<slint::Image>>(images));
            });
        });
    };
    ui->on_close_image([&] { ++photo_epoch; ui->set_exif_details(""); ui->set_exif(""); ui->set_viewing(false); ui->set_photo(slint::Image()); });
    Live live;
    auto available = [&] {
        return ui->get_device_index() >= 0 && !ui->get_link_busy() && !ui->get_viewing() && !ui->get_transferring() &&
               std::string_view(ui->get_pending()).empty() && !left.busy && !right.busy;
    };
    auto storage=ui_test ? fs::path{} : config.parent_path();
    files::Jobs jobs(storage);
    bool restoring=false,auto_resume=false;
    auto bind_job=[&](files::Task &t){
        auto match=[&](std::string &id,std::string &saved){
            if(id.empty())return false;
            if(saved.empty()){
                if(!attached(id))return false;
                saved=key(id);
            }
            for(auto &candidate:{serial,second})if(!candidate.empty()&&identities.contains(candidate)&&key(candidate)==saved){
                id=candidate;return true;
            }
            return ui_test&&attached(id);
        };
        return match(t.device,t.source_id)&&(t.peer.empty()||match(t.peer,t.target_id));
    };
    if (!ui_test) try {
        remaining=files::resume(files::load_json(storage/"active.json"));
        auto_resume=!remaining.cancelled&&!remaining.overwrite && remaining.action!=files::Move &&
            (!remaining.stage.empty()||!remaining.tree.empty()) && !remaining.source_id.empty() &&
            remaining.source_id.find(':')==std::string::npos && remaining.target_id.find(':')==std::string::npos;
        remaining.overwrite=false;
        ui->set_can_retry(true);
    } catch (...) {}
    auto expiry=storage/"trash-clean.json";
    ui->set_expire(!ui_test && files::load_json(expiry)==true);
    ui->on_change_expiry([&] {
        try { if (!ui_test) files::store_json(expiry,ui->get_expire()); } catch (...) { ui->set_expire(false); }
    });
    auto save_queue=[&] {
        ui->set_queued(int(jobs.queue.size()));
        try { jobs.save(); return true; } catch (...) { status(3); return false; }
    };
    ui->set_queued(int(jobs.queue.size()));
    std::atomic_bool stop_batch=false,paused=false;
    ui->on_pause_transfer([&] {
        paused=!paused.load();
        ui->set_paused(paused.load());
    });
    ui->on_stop_batch([&] {
        if (ui->get_batch_transfer() && ui->get_transferring()) {
            stop_batch=true;
            ui->set_stopping(true);
        }
    });
    ui->on_cancel_search([&] {
        if (ui->get_searching()) { stop_batch=true; ui->set_stopping(true); }
    });
    auto results_page=[&](int page) {
        job.page=std::max(0,page);
        std::vector<slint::SharedString> values;
        for (size_t i=job.page*50;i<std::min(job.details.size(),job.page*50+50);++i)
            values.emplace_back(job.details[i]);
        ui->set_result_page(int(job.page));
        ui->set_result_total(int(job.details.size()));
        ui->set_details(std::make_shared<slint::VectorModel<slint::SharedString>>(values));
    };
    ui->on_result_step([&](int n) { results_page(int(job.page)+n); });
    auto execute = [&] {
        ui->set_searching(job.action==files::Search || (job.action==files::Edit && (job.jump || !job.argument.empty())));
        stop_batch=false;
        bool resumable=job.action==files::Copy || job.action==files::Move ||
                       job.action==files::Upload || job.action==files::Download;
        paused=false;
        ui->set_paused(false);
        ui->set_batch_transfer(resumable);
        ui->set_stopping(false);
        ui->set_rate("");
        if (resumable) {
            try {
                if (!restoring && !remaining.names.empty()) {
                    jobs.run=false;
                    jobs.queue.push_back(remaining);
                    if (!save_queue()) { jobs.queue.pop_back(); status(3); return; }
                }
                if(!ui_test&&!bind_job(job)){jobs.run=false;status(3);return;}
                job.cancelled=false;
                jobs.checkpoint(job,0);
            } catch (...) { status(3); jobs.run=false; return; }
            auto_resume=false; pairInterrupted=false; wait_peer=false; restoring=false; remaining={}; ui->set_can_retry(false);
        }
        ui->set_transferring(true);
        ui->set_total(job.action==files::Pack ? 1 : int(job.names.size()));
        ui->set_completed(0);
        ui->set_current("");
        ui->set_percent(-1);
        status(1);
        const bool external_edit=job.action==files::Edit && !ui_test && ui->get_use_lite() &&
            !ui->get_editing() && !job.offset && !job.jump && job.argument.empty() && bridge.available();
        transfer = std::async(std::launch::async, [&, task=job, closing,resumable,external_edit]() mutable {
            std::string editor_identity;
            size_t done = 0;
            bool stopped=false;
            try {
                if (task.action == files::DragOut) task.destination = utf8(files::temporary_folder(fs::temp_directory_path()));
                if (task.action==files::Pack || task.action==files::Unpack) {
                    files::archive(task,[&,closing](int value) {
                        slint::invoke_from_event_loop([&,closing,value] { if (!closing->load()) ui->set_percent(value); });
                    });
                    task.password.clear();
                    done=task.names.size();
                } else if (task.action==files::Search) {
                    task.details=files::search(task,&stop_batch,[&,closing](size_t count,const std::string &path){
                        slint::invoke_from_event_loop([&,closing,count,path]{
                            if(!closing->load() && ui->get_searching())ui->set_current(slint::SharedString(std::to_string(count)+"   "+path));
                        });
                    });
                    done=1;
                } else if (task.action==files::Trash) {
                    if (task.argument=="global") task.details=trash.list(task.device);
                    else {
                        task.details=files::trash_entries(task);
                        for (auto &entry:task.details) entry=(task.folder=="/"?"":task.folder)+"/"+entry;
                    }
                    done=1;
                } else if (task.action==files::Contents) {
                    task.details=files::archive_entries(task);
                    done=1;
                } else if (task.action==files::Checksum) {
                    task.argument=files::checksum(task);
                    done=1;
                } else for (const auto &name : task.names) {
                    if (stop_batch.load()) { stopped=true; break; }
                    if (task.action == files::Upload) task.argument = task.details.at(done);
                    if (closing->load()) break;
                    slint::invoke_from_event_loop([&, closing, done, name] {
                        if (closing->load()) return;
                        ui->set_percent(-1);
                        ui->set_rate("");
                        ui->set_completed(int(done));
                        ui->set_current(slint::SharedString(name));
                    });
                    auto progress=[&, closing](int percent,double speed,double seconds) {
                        if (resumable && (!task.stage.empty() || !task.tree.empty())) jobs.checkpoint(task,done);
                        std::ostringstream rate;
                        rate<<std::fixed<<std::setprecision(1);
                        if (speed>=1048576) rate<<speed/1048576<<" MiB/s";
                        else rate<<speed/1024<<" KiB/s";
                        rate<<"  ·  ~"<<std::setprecision(0)<<seconds<<" s   ";
                        slint::invoke_from_event_loop([&, closing, percent, text=rate.str()] {
                            if (closing->load()) return;
                            ui->set_percent(percent);
                            ui->set_rate(slint::SharedString(text));
                        });
                    };
                    if (task.action==files::PlayMedia) {
                        auto folder=files::temporary_folder(fs::temp_directory_path());
                        task.destination=utf8(folder);
                        auto src=files::child(task.folder,name);
                        auto q=adb::quote(src);
                        adb::root(task.device,"[ -f "+q+" ] && [ ! -L "+q+" ]");
                        files::fetch(task.device,src,files::local_child(folder,name),progress);
                    } else if (task.action == files::Edit)
                    {
                        if (external_edit && files::kind(name)!=1) editor_identity=lite::identity(task.device);
                        if (!files::read_page(task,stop_batch,!editor_identity.empty())) {
                            task.match=std::string::npos;
                            break;
                        }
                        if (!task.image_format.empty()) {
                            task.details={files::photo_info(task.original),files::photo_details(task.original)};
                            if (task.image_format=="jpe" || task.image_format=="jfif") task.image_format="jpg";
                        }
                        if (task.image_format=="heic" || task.image_format=="heif" || task.image_format=="avif" || task.image_format=="webp" || task.image_format=="hdr" || task.image_format=="pic" || task.image_format=="psd" || task.image_format=="ppm" || task.image_format=="pgm" || task.image_format=="tga") {
                            task.original=mcp::resize_png(task.original,1,32768);
                            task.image_format="png";
                        }
                    }
                    else if (resumable) {
                        for (int retry=0;;++retry) {
                            try {
                                task.backup=[&,id=task.peer.empty()?task.device:task.peer](auto p){trash.record(id,p);};
                                files::stream_file(task,name,progress,stop_batch,paused,[&](auto path){trash.record(task.device,path);});
                                break;
                            } catch (const std::exception &) {
                                jobs.checkpoint(task,done);
                                if (retry>=2 || stop_batch || task.action==files::Move || task.overwrite) throw;
                                for (int k=0;k<10*(1<<retry) && !stop_batch;++k)
                                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                            }
                        }
                    }
                    else if (task.action==files::Delete)
                        files::execute(task,name,[&](auto path){trash.record(task.device,path);});
                    else if (task.action==files::Restore || task.action==files::Purge) {
                        auto item=files::bin_item(task.device,name,task.action);
                        files::execute(item,item.names.at(0));
                        trash.record(task.device,name,true);
                    }
                    else if (task.action == files::DragOut)
                        files::download(task,name,progress);
                    else if (task.action == files::Inspect || task.action == files::ReadMode)
                        task.details = files::inspect(task.device, files::child(task.folder, name), task.action == files::Inspect);
                    else files::transfer(task,name,progress);
                    ++done;
                    if (resumable) jobs.checkpoint(task,done);
                    if (task.action==files::ReadMode) { done=task.names.size(); break; }
                }
            } catch (const std::exception &e) { std::cerr << e.what() << '\n'; }
            if (closing->load()) return;
            stopped=stop_batch.load();
            if(resumable && stopped && done<task.names.size()){
                task.cancelled=true;try{jobs.checkpoint(task,done);}catch(...){}
            }
            slint::invoke_from_event_loop([&, done, closing, resumable, stopped, editor_identity=std::move(editor_identity), task=std::move(task)]() mutable {
                if (closing->load()) return;
                ui->set_completed(int(done));
                ui->set_transferring(false);
                ui->set_rate("");
                ui->set_batch_transfer(false);
                ui->set_searching(false);
                if (ui->get_page()==9 && (task.action==files::Restore || task.action==files::Delete || task.action==files::Purge))
                    ui->invoke_load_bin();
                if (task.action==files::Search && stop_batch.load()) { status(23); return; }
                bool ok = done == task.names.size();
                if (resumable && !ok) {
                    jobs.run=false;
                    wait_peer=!stopped && !task.peer.empty() &&
                        (pairInterrupted || pairMissing || peerOffline || ui->get_device_index()<0);
                    review_peer=task.action==files::Move || task.overwrite;
                    remaining=task;
                    remaining.names.erase(remaining.names.begin(),remaining.names.begin()+done);
                    if (task.action==files::Upload)
                        remaining.details.erase(remaining.details.begin(),remaining.details.begin()+done);
                    auto_resume=!stopped&&!task.overwrite&&task.action!=files::Move&&ui->get_device_index()<0&&task.source_id.find(':')==std::string::npos&&task.target_id.find(':')==std::string::npos;
                    remaining.overwrite=false;
                    remaining.from_clipboard=false;
                    std::erase_if(remaining.renamed,[&](const auto &pair) {
                        return std::find(remaining.names.begin(),remaining.names.end(),pair.first)==remaining.names.end();
                    });
                    ui->set_can_retry(true);
                }
                if (task.action==files::Move && task.device==clipboard.device && task.folder==clipboard.folder && clipboard.action==files::Move) {
                    for (size_t i=0;i<done;++i) std::erase(clipboard.names,task.names[i]);
                    ui->set_clipboard_count(int(clipboard.names.size()));
                    if (clipboard.names.empty()) clear_clipboard();
                }
                if (task.action==files::Search || task.action==files::Checksum || task.action==files::Trash || task.action==files::Contents) {
                    if (!ok) { status(19); return; }
                    status(0);
                    job=std::move(task);
                    if (job.action!=files::Checksum) {
                        if (job.action==files::Search) job.action=files::Results;
                        results_page(0);
                        ui->set_pending(slint::SharedString(job.folder));
                    } else {
                        job.action=files::Digest;
                        std::vector<slint::SharedString> digests{slint::SharedString(job.argument.substr(4,32)),slint::SharedString(job.argument.substr(job.argument.size()-64))};
                        ui->set_details(std::make_shared<slint::VectorModel<slint::SharedString>>(digests));
                        ui->set_pending(slint::SharedString(job.argument));
                    }
                    ui->set_operation(job.action);
                    return;
                }
                if (!ok && (task.action==files::Pack || task.action==files::Unpack)) { status(20); return; }
                if (task.action == files::Inspect || task.action == files::ReadMode) {
                    if (!ok) { status(9); return; }
                    status(0);
                    std::vector<slint::SharedString> values;
                    for (const auto &v : task.details) values.emplace_back(v);
                    ui->set_details(std::make_shared<slint::VectorModel<slint::SharedString>>(values));
                    ui->set_filename(slint::SharedString(task.details.back()));
                    ui->set_uid(""); ui->set_gid(""); ui->set_recursive(false);
                    ui->set_mode_count(int(task.names.size()));
                    job.action = task.action == files::Inspect ? files::Properties : files::ChangeMode;
                    ui->set_operation(job.action);
                    std::string selected;
                    for (const auto &name:task.names) {
                        if (!selected.empty()) selected+="\n";
                        selected+=files::child(task.folder,name);
                    }
                    ui->set_pending(slint::SharedString(selected));
                    return;
                }
                if (task.action==files::PlayMedia) {
                    if (!task.destination.empty()) {
                        auto folder=fs::u8path(task.destination);
                        media_folders.push_back(folder);
                        int kind=files::kind(task.names.front());
                        int mode=kind==3?ui->get_audio_player():kind==2?ui->get_video_player():0;
                        auto program=std::string(kind==3?ui->get_audio_path():ui->get_video_path());
                        if (ok && media::open(folder/fs::u8path(task.names.front()),mode,program)) { status(0); return; }
                    }
                    status(27); return;
                }
                if (task.action == files::Download) { status(ok ? 2 : stopped ? 22 : 3); return; }
                if (task.action == files::DragOut) {
                    std::vector<fs::path> paths;
                    auto folder = fs::u8path(task.destination);
                    for (auto &name : task.names) paths.push_back(folder/fs::u8path(name));
#ifdef _WIN32
                    bool copied = ok && drop && drop->drag(paths);
#else
                    bool direct=ok && edge_drag && desktop::start_drag(paths);
                    edge_drag=false;
                    if (direct || (ok && desktop::show("Dny · "+std::to_string(paths.size()),
                        ui->get_language()?"Drag from here to a desktop folder. Keep Dny open until copying finishes.":
                        "从这里拖到电脑文件夹。复制完成前请勿退出 Dny。",paths,{}))) {
                        drag_folders.push_back(folder);
                        status(0);
                        return;
                    }
                    bool copied=false;
#endif
                    if (!folder.empty()) {
                        std::error_code ec;
                        fs::remove_all(folder,ec);
                    }
                    status(!ok ? 3 : copied ? 2 : 14);
                    return;
                }
                if (task.action == files::Restore && !ok) { status(26); return; }
                if (task.action == files::Symlink && !ok) { status(24); return; }
                if (task.action == files::ChangeMode && !ok) { status(10); return; }
                if (task.action == files::Edit) {
                    if (!ok && task.match==std::string::npos) {
                        status(0);
                        ui->set_find_label(stop_batch?"×":ui->get_language()?"No match":"未找到匹配项或行号");
                        return;
                    }
                    status(ok ? 0 : 7);
                    if (ok) {
                        if (!task.image_format.empty()) {
                            auto bytes = std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(task.original.data()),task.original.size());
                            auto image = slint::Image::load_from_data(bytes,task.image_format);
                            if (!image.size().width) { status(15); return; }
                            editor=std::move(task);
                            ui->set_editor_path(slint::SharedString(files::child(editor.folder, editor.names.front())));
                            ui->set_photo(image);
                            ui->set_gallery(gallery.size()>1);
                            ui->set_exif(slint::SharedString(editor.details.at(0)));
                            ui->set_exif_details(slint::SharedString(editor.details.at(1)));
                            show_strip();
                            ui->set_viewing(true);
                            editor.original.clear();
                            return;
                        }
                        if (!ui_test && ui->get_use_lite() && !ui->get_editing() && !task.truncated &&
                            !editor_identity.empty()) {
                            std::ostringstream appearance;
                            appearance << (ui->get_language()?"en":"zh") << " " << ui->get_dark();
                            for (auto c:{ui->get_editor_accent(),ui->get_editor_surface(),ui->get_editor_ink()})
                                appearance << " " << int(c.red()) << " " << int(c.green()) << " " << int(c.blue());
                            if (bridge.open(task,editor_identity,appearance.str())) return;
                        }
                        if(task.encoding==5){status(7);return;}
                        if (!ui->get_editing()) { pages={0}; ui->set_needle(""); ui->set_replacement(""); }
                        if (!task.scanned.empty() && !task.scanned.front()) pages=task.scanned;
                        else if (task.offset>pages.back()) pages.push_back(task.offset);
                        else while (pages.size()>1 && pages.back()>task.offset) pages.pop_back();
                        ui->set_text_page(int(pages.size()-1));
                        ui->set_more_text(task.has_more);
                        ui->set_syntax(false);
                        ui->set_find_label("");
                        find.reset();
                        editor=std::move(task);
                        ui->set_editor_path(slint::SharedString(files::child(editor.folder, editor.names.front())));
                        ui->set_chunk_edit(false);ui->set_readonly(editor.truncated);
                        before_edit=editor.original;
                        ui->set_draft(slint::SharedString(editor.original));
                        ui->set_editing(true);
                        ui->set_encoding(editor.encoding);
                        ui->invoke_highlight(int(editor.match),int(editor.match+editor.argument.size()));
                        if (!editor.argument.empty()) {
                            find.term=editor.argument; find.cursor=editor.match+editor.argument.size();
                        }
                    }
                    return;
                }
                if (task.action == files::Save) {
                    if (!ok) { status(8); return; }
                    ui->set_editing(false);
                }
                status(ok ? 2 : stopped ? 22 : 3);
                if (ok) ui->set_query("");
                ++generation; cache.clear();
                load(true, left.path);
                load(false, right.path);
            });
        });
    };
    ui->on_find_text([&](int mode) {
        if (!available() || !ui->get_editing()) return;
        if (!editor.truncated || ui->get_chunk_edit()) { if (mode!=3) find.run(*ui,mode); return; }
        job={files::Edit,editor.device,editor.folder,editor.folder,editor.names};
        if (mode==3) {
            auto line=std::string(ui->get_jump_line());
            if (line.empty() || line.size()>12 || line.find_first_not_of("0123456789")!=line.npos || !(job.jump=std::stoull(line))) return;
        } else {
            job.argument=std::string(ui->get_needle());
            if (job.argument.empty() || job.argument.size()>65536) return;
            job.transferred=find.term==job.argument?editor.offset+find.cursor:0;
        }
        execute();
    });
    ui->on_read_page([&](int direction) {
        if (!available() || !ui->get_editing() || !editor.truncated || !attached(editor.device) ||
            (direction<0 ? pages.size()<2 : !editor.has_more)) return;
        job={files::Edit,editor.device,editor.folder,editor.folder,editor.names};
        job.offset=direction<0 ? pages[pages.size()-2] : editor.offset+editor.original.size();
        execute();
    });
    ui->on_step_photo([&](int direction) {
        if (!ui->get_viewing() || ui->get_transferring() || gallery.size()<2 || !attached(editor.device)) return;
        auto at=std::find(gallery.begin(),gallery.end(),editor.names.front());
        if (at==gallery.end()) return;
        auto index=(size_t(at-gallery.begin())+gallery.size()+direction)%gallery.size();
        job={files::Edit,editor.device,editor.folder,editor.folder,{gallery[index]}};
        execute();
    });
    auto prompt = [&](const std::string &message) {
        status(0);
        ui->set_replacing(false);
        ui->set_conflicts(int(job.renamed.size()));
        ui->set_delete_count(int(job.names.size()));
        ui->set_operation(job.action);
        ui->set_filename(job.action == files::Rename ? slint::SharedString(job.names.front()) : slint::SharedString());
        ui->set_pending(slint::SharedString(second.empty() || !job.peer.empty() || job.action==files::Digest ? message : job.device+"\n"+message));
    };
    auto prepare_upload = [&](std::string id,std::string folder,const std::vector<fs::path> &paths) {
        if (paths.empty()) return false;
        files::Task batch{files::Upload,id,folder};
        std::string message;
        std::error_code ec;
        for (auto file : paths) {
            if (!file.is_absolute()) return false;
            if (!file.has_filename()) file = file.parent_path();
            auto name = utf8(file.filename());
            if (!files::valid_name(name) || fs::is_symlink(file,ec) ||
                (!fs::is_regular_file(file,ec) && !fs::is_directory(file,ec))) return false;
            batch.names.push_back(name);
            batch.details.push_back(utf8(file));
            if (!message.empty()) message += "\n";
            message += utf8(file) + "\n→ " + files::child(folder,name);
        }
        job = std::move(batch);
        prompt(message);
        return true;
    };
    ui->on_accepts_files([](const slint::DataTransfer &data) { return data.has_file_paths(); });
    ui->on_receive_files([&](bool first, const slint::DataTransfer &data) {
        if (!available() || ui->get_editing() || serial.empty() ||
            (first ? ui->get_left_failed() : ui->get_right_failed())) return false;
        auto paths=data.file_paths();
        if(paths && paths->size()==1 && (paths->front().extension()==".apk" || paths->front().extension()==".APK") && device(first)==serial) {
            ui->invoke_admin(60,slint::SharedString(utf8(paths->front())),ui->get_language()?"Install APK":"安装 APK");
            return true;
        }
        if (paths && prepare_upload(device(first),first ? left.path : right.path,*paths)) return true;
        status(5);
        return false;
    });
    bool search_left=true;
    auto command = [&](bool first, int action) {
        if (!available() || ui->get_editing() || (first ? ui->get_left_failed() : ui->get_right_failed())) return;
        if (action == files::SelectAll || action == files::Clear) {
            pick(first, -1, action == files::SelectAll ? 4 : 0);
            return;
        }
        restoring=false;
        auto &pane = first ? left : right;
#ifndef _WIN32
        if (action==29) {
            auto target=pane.path;
            bool opened=desktop::show("Dny · "+target,ui->get_language()?
                "Drop local files or folders here to review the upload.":"将电脑文件或文件夹拖到这里，核对后再上传。",{},
                [&,target,id=device(first)](desktop::Paths paths) {
                    if (!attached(id) || !available() || ui->get_editing() || !prepare_upload(id,target,paths)) status(5);
                });
            if (!opened) status(5);
            return;
        }
#endif
        if (action == files::InvertSelection || action == files::SelectFiles || action == files::SelectFolders) {
            for (size_t i = 0; i < pane.visible.size(); ++i)
                pane.marks[i] = action == files::InvertSelection ? !pane.marks[i]
                    : pane.visible[i].folder == (action == files::SelectFolders);
            pane.anchor = -1;
            update_selection(first);
            return;
        }
        if (action == files::MirrorDirectory) {
            ui->set_query("");
            load(!first, pane.path);
            return;
        }
        if (action == files::SelectExtension) {
            if (std::count(pane.marks.begin(), pane.marks.end(), true) != 1) return;
            auto index = std::find(pane.marks.begin(), pane.marks.end(), true) - pane.marks.begin();
            if (pane.visible[index].folder) return;
            auto extension = [](const Entry &entry) {
                std::string name(entry.name);
                auto dot = name.rfind('.');
                return dot == name.npos || dot == 0 || dot + 1 == name.size()
                    ? std::string{} : folded(name.substr(dot + 1));
            };
            auto suffix = extension(pane.visible[index]);
            for (size_t i = 0; i < pane.visible.size(); ++i)
                pane.marks[i] = !pane.visible[i].folder && extension(pane.visible[i]) == suffix;
            pane.anchor = int(index);
            update_selection(first);
            return;
        }
        if (action == files::OpenOpposite) {
            if (std::count(pane.marks.begin(), pane.marks.end(), true) != 1) return;
            auto index = std::find(pane.marks.begin(), pane.marks.end(), true) - pane.marks.begin();
            if (!pane.visible[index].folder) return;
            auto path = files::child(pane.path, std::string(pane.visible[index].name));
            ui->set_query("");
            load(!first, path);
            return;
        }
        if (action==41) {
            if (remaining.names.empty() || !attached(remaining.device) || (!remaining.peer.empty() && !attached(remaining.peer))) return;
            wait_peer=false; restoring=true; job=remaining;
            std::string message;
            for (size_t i=0;i<job.names.size();++i) {
                const auto &name=job.names[i];
                if (i) message+="\n";
                if (job.action==files::Upload)
                    message+=job.details[i]+"\n→ "+files::child(job.folder,name);
                else {
                    message+=files::child(job.folder,name)+"\n→ ";
                    if (job.action==files::Download) message+=utf8(fs::u8path(job.destination)/fs::u8path(name));
                    else message+=files::child(job.destination,job.target_name(name));
                }
            }
            prompt(message);
            return;
        }
        if (action==39) { clear_clipboard(); return; }
        if (action==40) {
            ui->set_show_hidden(!ui->get_show_hidden());
            present(true); present(false); return;
        }
        const bool paste=action==38;
        if (paste) {
            if (!attached(clipboard.device) || clipboard.names.empty()) return;
            if (clipboard.action==files::Move && clipboard.device==device(first) && clipboard.folder==pane.path) { status(21); return; }
            action=clipboard.action;
        }
        bool cross = action == files::Move || action == files::Copy;
        if (cross && !paste && (first ? ui->get_right_failed() : ui->get_left_failed())) { status(3); return; }
        job = {action, device(first), pane.path, cross ? (first ? right.path : left.path) : pane.path};
        if (paste) {
            job=clipboard;
            job.destination=pane.path;
            job.from_clipboard=true;
        }
        if (action==files::Trash || action==48) {
            job.action=files::Trash; job.argument=action==48?"global":"local";
            ui->set_global_bin(action==48); job.names={"."}; execute(); return;
        }
        if (action==47) {ui->set_page(8);ui->set_station(0);return;}
        if (action==files::Search) {
            ui->set_regex(false);
            search_left=first;
            ui->set_search_contents(false);
            job.names={"."};
            prompt(pane.path);
            ui->set_filename(ui->get_query());
            return;
        }
        if (action == files::NewFile || action == files::NewFolder || action == files::UploadPrompt) {
            prompt(pane.path);
            return;
        }
        std::string message;
        std::set<std::string> folders;
        if (paste) folders=clipboard_folders;
        else for (size_t i = 0; i < pane.visible.size(); ++i) {
            if (!pane.marks[i]) continue;
            job.names.emplace_back(std::string(pane.visible[i].name));
            if (pane.visible[i].folder) folders.insert(job.names.back());
        }
        if (action==files::Symlink) {
            if (job.names.size()!=1) return;
            auto target=files::child(job.folder,job.names.front());
            prompt(target);
            ui->set_filename(slint::SharedString(target+".link"));
            return;
        }
        if (action==36 || action==37) {
            if (job.names.empty()) return;
            clipboard=job;
            clipboard.action=action==36?files::Copy:files::Move;
            clipboard_folders=folders;
            ui->set_cutting(action==37);
            ui->set_clipboard_count(int(clipboard.names.size()));
            return;
        }
        if (cross) {
            if (device(paste?first:!first)!=job.device) {
                job.peer=device(paste?first:!first);

                message=job.device+" → "+job.peer;
            }
            std::set<std::string> existing;
            for (const auto &row : (paste ? pane : (first ? right : left)).rows) existing.emplace(std::string(row.name));
            files::plan_names(job, existing, folders);
        }
        for (const auto &name : job.names) {
            if (!message.empty()) message += "\n";
            message += files::child(job.folder, name);
            if (cross) message += "\n→ " + files::child(job.destination, job.target_name(name));
        }
        if (job.names.empty()) return;
        if (action==files::Contents) { if (job.names.size()==1) execute(); return; }
        if (action==files::Checksum || action==files::Unpack) {
            if (job.names.size()!=1 || !folders.empty()) return;
            if (action==files::Checksum) { execute(); return; }
        }
        if (action==files::Pack || action==files::Unpack) {
            ui->set_password("");
            auto name=job.names.size()==1?job.names.front():std::string("Archive");
            if (action==files::Pack) name+=".zip";
            else {
                auto suffix=folded(name);
                auto pos=suffix.ends_with(".tar.gz") ? name.size()-7 : name.rfind('.');
                if (pos!=name.npos && pos>0) name.resize(pos);
                else name+="-files";
            }
            prompt(message);
            ui->set_filename(slint::SharedString(name));
            return;
        }
        if (action==files::Edit && job.names.size()==1 && folders.empty() && media::playable(job.names.front())) {
            auto kind=files::kind(job.names.front());
            int mode=kind==3?ui->get_audio_player():kind==2?ui->get_video_player():0;
            if(!ui_test && mode>=1 && mode<=3)try{
                auto url=live.stream(job.device,files::child(job.folder,job.names.front()));
                if(!url.empty() && media::launch_player(fs::u8path(url),mode,"",true)){status(0);return;}
            }catch(...){}
            job.action=files::PlayMedia; job.destination.clear(); execute(); return;
        }
        if (action==files::Edit) {
            gallery.clear(); gallery_stamps.clear();
            for (auto &item:pane.visible) if (!item.folder && item.kind==1) {
                gallery.emplace_back(item.name);
                auto path=files::child(job.folder,gallery.back());
                if (!std::string_view(item.modified).empty() && !std::string_view(item.bytes).empty())
                    gallery_stamps[path]=files::Json::array({key(job.device),path,std::string(item.modified),std::string(item.bytes)}).dump();
            }
        }
        if (action == 28) { ui->invoke_copy_text(slint::SharedString(message)); status(2); return; }
        if ((action == files::Edit || action == files::Rename) && job.names.size() != 1) return;
        if (action >= files::Run && action < files::ReadMode && job.names.size() != 1) return;
        if (action == files::Download) {
            auto downloads=download_folder();
            job.destination = utf8(downloads);
            message = "→ " + job.destination + "\n" + message;
        }
        if (action == files::DragOut) {
            job.destination.clear();
#ifdef _WIN32
            if (folders.empty()) {
                ui->set_transferring(true);
                ui->set_current(slint::SharedString(job.names.front()));
                ui->set_total(int(job.names.size()));
                ui->set_completed(0);
                ui->set_percent(-1);
                slint::invoke_from_event_loop([&, task=job, closing] {
                    if (closing->load()) return;
                    bool copied = drop && drop->drag_files(task);
                    ui->set_transferring(false);
                    status(copied ? 2 : 14);
                });
                return;
            }
#endif
            execute();
            return;
        }
        if (action == files::Run && !terminal::supported(job)) { status(13); return; }
        if (action == files::Run) ui->set_run_root(false);
        if (action == files::Edit || action == files::Inspect || action == files::ReadMode) execute();
        else prompt(message);
    };
    ui->on_command([&](bool first,int action) {
#ifndef _WIN32
        edge_drag=false;
#endif
        command(first,action);
    });
    ui->on_drop_download([&](bool first,int i) {
        if (!available()) return;
        pick(first,i,3);
        command(first,files::Download);
    });
    ui->on_drag_out([&](bool first, int i) {
        if (!available() || !ui->get_desktop_drag() || size_t(i) >= (first ? left : right).visible.size()) return;
        pick(first,i,3);
#ifndef _WIN32
        desktop::capture_drag();
        edge_drag=true;
#endif
        command(first,files::DragOut);
    });
    auto dirty = [&] { return ui->get_editing() && (std::string_view(ui->get_draft()) != editor.original || ui->get_encoding()!=editor.encoding); };
    auto close_editor = [&] {
        if (!dirty()) { ui->set_editing(false); return; }
        job = editor;
        job.action = files::Discard;
        prompt(files::child(editor.folder, editor.names.front()));
    };
    ui->on_close_editor(close_editor);
    ui->window().on_close_requested([&] {
        if (ui->get_transferring()) return slint::CloseRequestResponse::KeepWindowShown;
        if (!dirty()) return slint::CloseRequestResponse::HideWindow;
        close_editor();
        return slint::CloseRequestResponse::KeepWindowShown;
    });
    ui->on_save_text([&](slint::SharedString value) {
        if (!available() || !ui->get_editing() || !attached(editor.device)) return;
        job = editor;
        job.action = files::Save;
        job.backup=[&,id=editor.device](auto path){trash.record(id,path);};
        if(editor.truncated){
            job.argument=std::string(value);
            prompt(files::child(job.folder,job.names.front())+"    @ "+std::to_string(editor.offset));
            return;
        }
        auto encoding=ui->get_encoding();
        try {
            job.original=files::convert_text(editor.original,job.encoding,true);
            job.argument=files::convert_text(std::string(value),encoding,true);
        } catch (...) { status(8); return; }
        prompt(files::child(job.folder, job.names.front()));
    });
    ui->on_copy_item([&](bool first, int i) {
        auto &pane = first ? left : right;
        if (size_t(i) >= pane.visible.size()) return;
        pick(first, i, 3);
        command(first, files::Copy);
    });
    ui->on_extract_entry([&](int i) {
        i+=int(job.page*50);
        if (job.action!=files::Contents || size_t(i)>=job.details.size()) return;
        job.action=files::Unpack;
        job.original=job.details[i];
        prompt(job.original);
        ui->set_password(""); ui->set_filename("Extracted");
    });
    ui->on_bin_action([&](int i,int action) {
        if(!available() || bin_id!=serial || size_t(i)>=bin_entries.size()) { status(3);return; }
        const auto &row=bin_entries[i];
        if(action==0) {
            auto slash=row.entry.rfind('/');
            job=files::Task{files::Inspect,serial,row.entry.substr(0,slash),"",{row.entry.substr(slash+1)}};
            execute();
            return;
        }
        if(action!=1 && action!=2)return;
        job=files::Task{action==2 ? files::Purge : files::Restore,serial,left.path,"",{row.entry}};
        prompt(row.path);
    });
    ui->on_trash_item([&](int i,bool purge) {
        if (job.action!=files::Trash || job.details.empty()) return;
        if (i<0 && !purge) job.names=job.details;
        else {
            i+=int(job.page*50);
            if (size_t(i)>=job.details.size()) return;
            job.names={job.details[i]};
        }
        job.action=purge ? files::Purge : files::Restore;
        std::string message;
        for (auto &entry:job.names) {
            auto part=files::bin_item(job.device,entry,job.action);
            message+=files::child(part.folder,part.names[0])+"\n";
        }
        prompt(message);
    });
    ui->on_show_result([&](int i) {
        i+=int(job.page*50);
        if (job.action!=files::Results || size_t(i)>=job.details.size() || !attached(job.device)) return;
        auto path=job.details[i];
        auto slash=path.rfind('/');
        if (slash==path.npos) return;
        ui->set_pending("");
        ui->set_query("");
        (search_left?left:right).locate=path.substr(slash+1);
        load(search_left,slash==0?"/":path.substr(0,slash));
    });
    ui->on_mode_bit([](slint::SharedString input,int bit) {
        std::string s(input);
        return bit>=0 && bit<9 && files::valid_mode(s) && (std::stoi(s,nullptr,8)&(1<<bit))!=0;
    });
    ui->on_toggle_bit([&](int bit) {
        if (bit<0 || bit>=9 || job.action!=files::ChangeMode) return;
        std::string s(ui->get_filename());
        if (!files::valid_mode(s)) { status(12); return; }
        ui->set_filename(slint::SharedString(files::format_mode(std::stoi(s,nullptr,8)^(1<<bit))));
        status(0);
    });
    ui->on_replace_conflicts([&] {
        if (job.renamed.empty() || (job.action!=files::Move && job.action!=files::Copy)) return;
        if (job.peer.empty() && job.folder==job.destination) { status(18); return; }
        std::string text;
        for (auto &name:job.names) {
            if (!text.empty()) text+="\n";
            text+=files::child(job.folder,name)+"\n→ "+files::child(job.destination,name);
        }
        job.overwrite=true;
        ui->set_replacing(true);
        ui->set_pending(slint::SharedString(text));
    });
    ui->on_skip_conflicts([&] {
        if (job.renamed.empty() || !attached(job.device) || std::string_view(ui->get_pending()).empty()) return;
        std::erase_if(job.names, [&](const auto &name) { return job.renamed.contains(name); });
        job.renamed.clear();
        ui->set_pending("");
        if (!job.names.empty()) execute();
    });
    ui->on_enqueue([&] {
        if (!files::transferable(job.action) || job.overwrite || job.names.empty() || restoring) return;
        if(!ui_test&&!bind_job(job)){status(3);return;}
        jobs.queue.push_back(job);
        if (save_queue()) ui->set_pending(""); else jobs.queue.pop_back();
    });
    ui->on_drop_queue([&] {
        if (job.action!=47 || jobs.queue.empty()) return;
        jobs.queue.erase(jobs.queue.begin()); save_queue(); ui->set_pending("");
    });
#include "hub.inc"
    slint::Timer queue_timer;
    std::future<void> cleanup_worker;
    std::map<std::string,Clock::time_point> cleaned;
    queue_timer.start(slint::TimerMode::Repeated,std::chrono::milliseconds(600),[&] {
        if (ui_test || !available() || ui->get_editing()) return;
        if(!remaining.names.empty()){
            bool ready=bind_job(remaining);
            ui->set_can_retry(ready);
            if(!ready&&(auto_resume||wait_peer))return;
        }
        if(auto_resume && !remaining.names.empty() && attached(remaining.device) && (remaining.peer.empty()||attached(remaining.peer))) {
            auto_resume=false; restoring=true;job=remaining;execute();return;
        }
        if (wait_peer && !pairMissing && !peerOffline && ui->get_device_index()>=0 &&
            attached(remaining.device) && attached(remaining.peer) && !remaining.names.empty()) {
            if (review_peer) {
                // A previous publish may have succeeded before the link dropped.
                // Show destinations again and require explicit overwrite consent.
                if (ui->get_page()!=0 || ui->get_left_failed() || ui->get_right_failed()) return;
                command(true,41);
                return;
            }
            wait_peer=false; restoring=true; job=remaining; execute(); return;
        }
        if (jobs.run) {
            if (jobs.queue.empty()) { jobs.run=false; return; }
            auto &next=jobs.queue.front();
            if(!bind_job(next))return;
            if (!next.peer.empty() && pairMissing) return;
            job=next; restoring=false;
            execute();
            if (ui->get_transferring()) { jobs.queue.erase(jobs.queue.begin()); save_queue(); }
            return;
        }
        if (!ui->get_expire() || serial.empty() ||
            (cleanup_worker.valid() && cleanup_worker.wait_for(std::chrono::seconds(0))!=std::future_status::ready)) return;
        if (cleaned.contains(serial) && Clock::now()-cleaned[serial]<std::chrono::hours(12)) return;
        cleaned[serial]=Clock::now();
        cleanup_worker=std::async(std::launch::async,[&,id=serial,closing] {
            for (auto &entry:trash.list(id,true)) try {
                if (closing->load()) return;
                auto t=files::bin_item(id,entry,files::Purge);
                auto bin=adb::quote(files::child(t.folder,t.argument));
                auto age=adb::root(id,"[ ! -L "+bin+" ] && stat -c %Y "+bin);
                if (std::stoll(age)>std::time(nullptr)-30*86400) continue;
                files::execute(t,t.names.at(0)); trash.record(id,entry,true);
            } catch (...) {}
        });
    });
    fs::path installed,previous,program=program_folder(argv[0])/
#ifdef _WIN32
        "dny.exe";
#else
        "dny";
#endif
    if(!ui_test)try{
        auto prior=files::load_json(storage/"previous.json");
        if(prior.is_string()){
            previous=fs::u8path(prior.get<std::string>());
            ui->set_rollback(previous!=program&&previous.filename()==program.filename()&&fs::is_regular_file(previous));
        }
    }catch(...){}
    ui->on_launch_tool([&](int tool){
        if(ui_test)return;
        if(serial.empty() || ui->get_device_index()<0){status(3);return;}
        try{terminal::console(terminal::tool_arguments(serial,tool,ui->get_language()==0));}
        catch(...){status(11);}
    });
    ui->on_display_settings([&](int action){
        if(ui_test)return;
        try{
            files::store_json(storage/"display.json",{{"font",ui->get_font_step()},{"scale",ui->get_scale_step()},{"tray",ui->get_tray()},{"external_tools",ui->get_external_tools()}});
#ifdef _WIN32
            if(drop)drop->enable_tray(ui->get_tray());
#endif
            if(!action)return;
            if(ui->get_transferring()||ui->get_editing()||ui->get_admin_busy()||jobs.run){status(3);return;}
            auto exe=action==1?program:action==2?installed:previous;
            if(exe.filename()!=program.filename()||!fs::is_regular_file(exe)||!exe.is_absolute()){status(3);return;}
            if(action!=1)files::store_json(storage/"previous.json",utf8(program));
            persist_profiles();save_settings();
#ifdef _WIN32
            if(reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",exe.c_str(),nullptr,exe.parent_path().c_str(),SW_SHOWNORMAL))<=32){status(3);return;}
#else
            if(!terminal::launch({exe.string()})){status(3);return;}
#endif
            slint::quit_event_loop();
        }catch(...){status(3);}
    });
    std::future<void> admin_worker;
    ui->on_admin([&](int op,slint::SharedString value,slint::SharedString title) {
        if (op<60 || op>70 || ui->get_admin_busy() || ui->get_transferring() || ui->get_tool_busy() ||
            !std::string_view(ui->get_pending()).empty() || ((op<67||op>68) && (serial.empty() || ui->get_device_index()<0))) return;
        ui->set_live(false);
        job={op,serial};
        job.argument=std::string(value);
        if (op==65) {
            std::istringstream rows(std::string{ui->get_tool_output()});
            for (std::string line;std::getline(rows,line);) {
                std::istringstream fields(line);std::string pid,user,rss,cpu,name;
                if (fields>>pid>>user>>rss>>cpu>>name && pid==job.argument) job.original=name;
            }
            if (job.original.empty()) { ui->set_admin_status(ui->get_language()?"Query an exact PID first":"请先查询准确的 PID"); return; }
        }
        if (op==66) job.original=std::string(ui->get_tool_output());
        ui->set_admin_title(title);
        ui->set_operation(op);
        ui->set_pending(slint::SharedString((op==67||op==68)?release.name:serial+"\n"+job.argument+
            (op==65?"  "+job.original:op>=69?(ui->get_language()?"\nStops app. Restoring replaces files, databases and shared_prefs.":"\n将强制停止应用。恢复会替换 files、databases 和 shared_prefs。"):"")));
    });
    ui->on_confirm([&](bool confirmed) {
        if (std::string_view(ui->get_pending()).empty()) return;
        if (job.action>=60 && job.action<=70) {
            ui->set_pending("");
            if (!confirmed || ui_test || ui->get_admin_busy() || ((job.action<67||job.action>68) && (job.device!=serial || ui->get_device_index()<0))) return;
            ui->set_admin_busy(true);
            ui->set_admin_status("…");
            admin_worker=std::async(std::launch::async,[&,closing,task=job,r=release] {
                std::string message;
                try {
                    if(task.action==69||task.action==70) message=admin::app_data(task.action,task.device,task.argument);
                    else if (task.action>=67) message=preferences::update(r,storage,task.action==68);
                    else if (task.action==66) {
                        auto out=download_folder()/("Dny-logcat-"+std::to_string(std::chrono::system_clock::now().time_since_epoch().count())+".txt");
                        std::ofstream stream(out,std::ios::binary);
                        stream.exceptions(std::ios::failbit|std::ios::badbit);
                        stream<<task.original; stream.close();
                        message=utf8(out);
                    } else message=admin::run(task.action,task.device,task.argument,task.original);
                } catch (...) {}
                if (closing->load()) return;
                slint::invoke_from_event_loop([&,closing,op=task.action,id=task.device,message] {
                    if (closing->load()) return;
                    ui->set_admin_busy(false);
                    if (id!=serial && (op<67||op>68)) return;
                    ui->set_admin_status(slint::SharedString(message.empty()?(ui->get_language()?"Operation failed":"操作失败，请检查文件、权限和设备"):message));
                    if(!message.empty()&&op==68){installed=fs::u8path(message);ui->set_upgraded(true);}
                    if (!message.empty() && (op==67||op==68)) ui->set_update_state(op==67?2:3);
                    if (!message.empty() && op<=65 && ui->get_page()==6)
                        ui->invoke_query_tool(ui->get_tool_index(),ui->get_tool_filter());
                });
            });
            return;
        }
        if (std::string_view(ui->get_pending()).empty()) return;
        if (job.action==47) { jobs.run=confirmed; ui->set_pending(""); return; }
        if (job.action == files::Properties || job.action==files::Results || job.action==files::Trash || job.action==files::Contents || job.action==files::Digest) {
            ui->set_pending("");
            return;
        }
        if (!confirmed || !attached(job.device)) { ui->set_password(""); ui->set_pending(""); return; }
        if (job.action==files::Symlink) {
            job.argument=std::string(ui->get_filename());
            if (job.argument=="/" || job.argument.empty() || job.argument!=normalize(job.argument) ||
                job.argument==files::child(job.folder,job.names.front()) ||
                !files::valid_name(job.argument.substr(job.argument.rfind('/')+1))) { status(18); return; }
        }
        if (job.action==files::Pack || job.action==files::Unpack || job.action==files::Search) {
            job.argument=std::string(ui->get_filename());
            auto lower=folded(job.argument);
            if (job.action!=files::Search) {
                job.password=std::string(ui->get_password());
                if (job.action==files::Pack && !job.password.empty() && !lower.ends_with(".zip")) { status(18); return; }
            }
            job.search_contents=job.action==files::Search && ui->get_search_contents();
            job.indexed=ui->get_indexed();
            job.regex=job.action==files::Search && ui->get_regex();
            bool valid=job.search_contents || job.regex ? !job.argument.empty() && job.argument.size()<=4096 &&
                job.argument.find_first_of("\r\n")==std::string::npos : files::valid_name(job.argument);
            if (!valid ||
                (job.action==files::Pack && !(lower.ends_with(".zip") || lower.ends_with(".tar") ||
                lower.ends_with(".tar.gz") || lower.ends_with(".tgz")))) { status(18); return; }
        }
        if (job.action == files::Discard) { ui->set_pending(""); ui->set_editing(false); return; }
        if (job.action == files::Run) {
            job.argument = ui->get_run_root() ? "root" : "shell";
            ui->set_pending("");
            try { terminal::open(job, ui->get_language() == 0); }
            catch (const std::exception &e) { std::cerr << e.what() << '\n'; status(11); }
            return;
        }
        if (job.action == files::UploadPrompt) {
            std::istringstream lines{std::string(ui->get_filename())};
            std::vector<fs::path> paths;
            std::string line;
            while (std::getline(lines,line)) {
                if (line.ends_with('\r')) line.pop_back();
                if (line.size()>1 && line.front()=='"' && line.back()=='"') line=line.substr(1,line.size()-2);
                if (!line.empty()) paths.push_back(fs::u8path(line));
            }
            if (!prepare_upload(job.device,job.folder,paths)) status(16);
            return;
        }
        if (job.action == files::ChangeMode) {
            job.argument = std::string(ui->get_filename());
            job.recursive=ui->get_recursive();
            job.uid=std::string(ui->get_uid()); job.gid=std::string(ui->get_gid());
            if (!files::valid_mode(job.argument)) { status(12); return; }
        }
        if (job.action <= files::Rename) {
            job.argument = std::string(ui->get_filename());
            if (!files::valid_name(job.argument)) { status(6); return; }
            if (job.action != files::Rename) job.names = {job.argument};
        }
        ui->set_pending("");
        execute();
        job.password.clear(); ui->set_password("");
    });
    refresh();
#ifdef _WIN32
    slint::Timer attach;
    // The native window may be created after the first event-loop turn.
    attach.start(slint::TimerMode::Repeated, std::chrono::milliseconds(50), [&] {
        auto hwnd = ui->window().win32_hwnd();
        if (!hwnd) return;
        attach.stop();
        ui->set_has_tray(true);
        drop = std::make_unique<FileDrop>(hwnd, [&](int x, int y, std::vector<fs::path> paths) {
            float scale = ui->window().scale_factor();
            int pane = ui->invoke_pane_at(x / scale, y / scale);
            if (!available()) return;
            if(pane && paths.size()==1 && (paths.front().extension()==".apk"||paths.front().extension()==".APK") && device(pane==1)==serial){
                ui->invoke_admin(60,slint::SharedString(utf8(paths.front())),ui->get_language()?"Install APK":"安装 APK");return;
            }
            if (!pane || !prepare_upload(device(pane==1),pane == 1 ? left.path : right.path,paths)) status(5);
        });
        drop->enable_tray(ui->get_tray());
    });
#endif
    bool test_passed = false;
    slint::Timer timer;
    using Json = McpHost::Json;
    slint::Timer rpc, stop_server;
    McpHost::Handler handle_ui = [&](const std::string &tool,const Json &args)->Json {
        auto panel=args.value("panel","active");
        if (panel.empty()) panel="active";
        if (panel!="active" && panel!="left" && panel!="right") throw std::runtime_error("Invalid panel");
        bool first=panel=="active"?active_left:panel=="left";
        auto &pane=first?left:right;
        auto path=normalize(args.value("path",""));
        if (args.contains("path") && path.empty()) throw std::runtime_error("Absolute path required");
        if (tool=="ui_panels") {
            auto describe=[&](const PaneState &p,float offset) {
                std::vector<std::string> selected;
                for (size_t i=0;i<p.visible.size();++i) if (p.marks[i]) selected.emplace_back(p.visible[i].name);
                return Json{{"device",device(&p==&left)},{"path",p.path},{"count",p.visible.size()},{"selected",selected},{"scroll",offset},{"busy",p.busy}};
            };
            return {{"active",active_left?"left":"right"},{"left",describe(left,ui->get_left_scroll())},
                    {"right",describe(right,ui->get_right_scroll())}};
        }
        if (tool=="ui_memory") return {{"memory",std::string(ui->get_memory())}};
        if (tool=="ui_history") return history[key(device(first))];
        if (tool=="ui_mcp_status") return {{"running",true},{"url","http://127.0.0.1:8744/mcp"},{"device",serial}};
        if (tool=="ui_mcp_toggle") {
            stop_server.start(slint::TimerMode::SingleShot,std::chrono::milliseconds(300),[&] {
                if (host.poll()==2) ui->invoke_toggle_mcp();
            });
            return "Stopping";
        }
        if (tool=="ui_toast") {
            ui->set_toast(slint::SharedString(args.at("message").get<std::string>()));
            status(17);
            return "OK";
        }
        if (tool=="ui_theme") {
            auto mode=args.value("theme","");
            if (mode=="dark" || mode=="light") ui->set_dark(mode=="dark");
            else if (!mode.empty()) throw std::runtime_error("Expected dark or light");
            return ui->get_dark()?"dark":"light";
        }
        if (tool=="ui_bookmarks") {
            Json list=Json::array();
            for (auto &b:saved) if (b.device==key(serial))
                list.push_back({{"path",b.path},{"note",b.note},{"group",b.category}});
            return list;
        }
        if (!available() || ui->get_editing() || ui->get_link_busy()) throw std::runtime_error("UI busy");
        if (tool=="ui_bookmark_add" || tool=="ui_bookmark_remove") {
            SavedFolder b{key(serial),path,args.value("group",""),args.value("note","")};
            std::erase(saved,b);
            if (tool=="ui_bookmark_add") saved.push_back(b);
            modified=true;
            update_bookmarks();
            return "OK";
        }
        if (tool=="ui_bookmark_goto" || tool=="ui_navigate") {
            if (tool=="ui_bookmark_goto" && std::find(saved.begin(),saved.end(),SavedFolder{key(serial),path})==saved.end())
                throw std::runtime_error("Bookmark not found");
            ui->set_page(0);
            ui->invoke_edit_path(first,slint::SharedString(path));
            return "OK";
        }
        if (tool=="ui_set_active") { active_left=first; return panel; }
        if (tool=="ui_refresh") {
            ++generation; cache.clear();
            if (first || args.value("panel","").empty()) load(true,left.path);
            if (!first || args.value("panel","").empty()) load(false,right.path);
            return "OK";
        }
        if (tool=="ui_clear_selection") {
            if (first || args.value("panel","").empty()) pick(true,-1,0);
            if (!first || args.value("panel","").empty()) pick(false,-1,0);
            return "OK";
        }
        if (tool=="ui_select") {
            auto names=args.at("names").get<std::set<std::string>>();
            for (size_t i=0;i<pane.visible.size();++i) pane.marks[i]=names.contains(std::string(pane.visible[i].name));
            pane.anchor=-1;
            active_left=first;
            update_selection(first);
            ui->set_page(0);
            return std::count(pane.marks.begin(),pane.marks.end(),true);
        }
        if (tool=="ui_open_file" || tool=="ui_run_file") {
            for (bool side:{first,!first}) {
                if (device(side)!=serial) continue;
                auto &p=side?left:right;
                for (size_t i=0;i<p.visible.size();++i) {
                    auto &item=p.visible[i];
                    if (item.folder || files::child(p.path,std::string(item.name))!=path) continue;
                    ui->set_page(0);
                    pick(side,int(i),0);
                    command(side,tool=="ui_open_file"?files::Edit:files::Run);
                    if (tool=="ui_run_file") {
                        if (std::string_view(ui->get_pending()).empty()) throw std::runtime_error("Unsupported file");
                        ui->set_run_root(args.value("as_root",false));
                        return "Waiting for confirmation in Dny";
                    }
                    return "Opening";
                }
            }
            throw std::runtime_error("Navigate to the file first");
        }
        throw std::runtime_error("Unknown UI action");
    };
    rpc.start(slint::TimerMode::Repeated,std::chrono::milliseconds(40),[&] { host.dispatch(handle_ui); });
    std::future<void> test_input;
    slint::Timer start_test;
    if (mcp_test) {
        start_test.start(slint::TimerMode::Repeated,std::chrono::milliseconds(100),[&] {
            if (ui->get_left_busy() || ui->get_right_busy()) return;
            start_test.stop();
            if (serial!="ci-phone" || !host.start(serial)) { ui->hide(); return; }
            while (host.poll()==1) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (host.poll()!=2) { ui->hide(); return; }
            ui->set_mcp_state(2);
            std::cout<<"READY"<<std::endl;
            test_input=std::async(std::launch::async,[&] {
                std::cin.get();
                slint::invoke_from_event_loop([&] { test_passed=true; ui->hide(); });
            });
        });
    }
    if (ui_test && !mcp_test) {
        if (argc > 3) ui->set_page(std::atoi(argv[3]));
        if (argc > 4) { change_language(1); ui->set_dark(true); ui->set_theme(2); }
        if (argc > 4 && std::string_view(argv[4]) == "compact") {
            ui->window().set_size(slint::LogicalSize({800, 560}));
        }
        if (argc > 4 && std::string_view(argv[4]) == "monet") { change_language(0); ui->set_monet(true); }
        timer.start(slint::TimerMode::Repeated, std::chrono::milliseconds(250), [&, attempts=0, gesture=0, tool_step=0, pressed_at=0, navigation=false, editing=false]() mutable {
            if (++attempts < 60 && (ui->get_left_busy() || ui->get_right_busy() || attempts < 4)) return;
            if(check_directory){
                if(!tool_step++){load(true,argv[3]);return;}
                int count=0,ready=0;
                for(size_t i=0;i<left.visible.size()&&i<size_t(ui->get_viewport_rows()+2);++i)
                    if(left.visible[i].kind==1){
                        ++count;
                        if(left.model->row_data(i)->preview.size().width)++ready;
                    }
                if(attempts<55 && (!count || ready<count))return;
                test_passed=count && ready==count && ui->get_left_media() && ui->window().take_snapshot().has_value();
                std::cout<<"List thumbnails: "<<ready<<"/"<<count<<std::endl;
                timer.stop();ui->hide();return;
            }
            if (fixture && gesture < 15) {
                auto &window = ui->window();
                using Button = slint::PointerEventButton;
                auto start = slint::LogicalPosition({220, 256});
                auto end = slint::LogicalPosition({760, 256});
                switch (gesture++) {
                case 0:
                    if (left.rows.size() != 3) { timer.stop(); ui->hide(); return; }
                    test_passed = window.take_snapshot().has_value();
                    window.dispatch_pointer_move_event(start);
                    pressed_at=attempts;
                    window.dispatch_pointer_press_event(start, Button::Right);
                    return;
                case 1:
                    // Slint starts the long-press timer when its event loop processes the press.
                    // On slow renderers this can be later than the synthetic event timestamp.
                    if (std::string_view(ui->get_dragging()).empty() && attempts-pressed_at<12) gesture=1;
                    return;
                case 3: return;
                case 2:
                    window.dispatch_pointer_move_event(end);
                    window.dispatch_pointer_release_event(end, Button::Right);
                    if (std::string(ui->get_pending()) != "/sdcard/Download\n→ /data/Download") {
                        std::cerr << "Right hold drag failed, pending: " << ui->get_pending() << ", status: " << ui->get_status() << "\n";
                        test_passed = false;
                    }
                    ui->invoke_confirm(false);
                    ui->invoke_command(true, files::Clear);
                    left.rows.resize(60, Entry(left.rows.back()));
                    present(true);
                    test_passed &= window.take_snapshot().has_value();
                    window.dispatch_pointer_move_event(slint::LogicalPosition({220, 476}));
                    window.dispatch_pointer_press_event(slint::LogicalPosition({220, 476}), Button::Left);
                    return;
                case 4: {
                    window.dispatch_pointer_move_event(slint::LogicalPosition({230, 370}));
                    window.dispatch_pointer_move_event(start);
                    window.dispatch_pointer_release_event(start, Button::Left);
                    test_passed &= window.take_snapshot().has_value();
                    window.dispatch_pointer_press_event(start, Button::Left);
                    window.dispatch_pointer_release_event(start, Button::Left);
                    if (!left.marks[5] || ui->get_left_count() != 1 || left.busy) {
                        std::cerr << "Long press did not scroll five rows\n";
                        test_passed = false;
                    }
                    window.dispatch_pointer_scroll_event(start, 0, 88);
                    test_passed &= window.take_snapshot().has_value();
                    window.dispatch_pointer_press_event(start, Button::Right);
                    window.dispatch_pointer_release_event(start, Button::Right);
                    if (!left.marks[3] || ui->get_left_count() != 1) {
                        std::cerr << "Expected row 3 after wheel and right click, got " << left.anchor << '\n';
                        test_passed = false;
                    }
                    auto outside = slint::LogicalPosition({60, 60});
                    window.dispatch_pointer_press_event(outside, Button::Left);
                    window.dispatch_pointer_release_event(outside, Button::Left);
                    window.dispatch_pointer_move_event(slint::LogicalPosition({220, 476}));
                    window.dispatch_pointer_press_event(slint::LogicalPosition({220, 476}), Button::Left);
                    window.dispatch_pointer_move_event(slint::LogicalPosition({220, 366}));
                    window.dispatch_pointer_move_event(start);
                    window.dispatch_pointer_release_event(start, Button::Left);
                    return;
                }
                case 5: {
                    // The second swipe ends at row 8. Let momentum run for 250 ms.
                    window.dispatch_pointer_press_event(start, Button::Left);
                    window.dispatch_pointer_release_event(start, Button::Left);
                    if (left.anchor <= 8 || left.anchor >= 50) {
                        std::cerr << "Unexpected row after inertial scroll: " << left.anchor << '\n';
                        test_passed = false;
                    }
                    left.rows[3].name = "REPORT.TXT";
                    left.rows[4].name = "other.jpg";
                    left.rows.resize(5);
                    present(true);
                    ui->invoke_pick(true, 2, 0);
                    ui->invoke_command(true, files::SelectExtension);
                    test_passed &= ui->get_left_count() == 2 && left.marks[2] && left.marks[3];
                    left.rows.resize(3);
                    left.rows[2].bytes="5";
                    auto other=left.rows.back();
                    other.name="other.jpg"; other.bytes="1200"; other.extension="JPG"; other.modified="2027-01-01";
                    left.rows.push_back(other);
                    other.name=".hidden";
                    left.rows.push_back(other);
                    present(true);
                    ui->invoke_command(true,40);
                    test_passed &= left.visible.size()==4;
                    ui->invoke_pick(true,2,0);
                    for (int key:{1,2,3}) {
                        ui->invoke_sort(true,key!=3,key);
                        test_passed &= std::string_view(left.visible[2].name)=="other.jpg" && left.marks[3];
                    }
                    ui->invoke_sort(true,false,0);
                    ui->invoke_command(true,40);
                    test_passed &= left.visible.size()==5;
                    left.rows.resize(3);
                    present(true);
                    ui->invoke_command(true, files::MirrorDirectory);
                    return;
                }
                case 6:
                    test_passed &= right.path == "/sdcard" && !ui->get_right_failed();
                    ui->invoke_browse(false, -4);
                    return;
                case 7:
                    test_passed &= right.path == "/data" && !history[serial].empty();
                    ui->invoke_forget_path(0);
                    test_passed &= ui->get_history()->row_count() == history[serial].size() &&
                                   std::find(history[serial].begin(), history[serial].end(), "/data") == history[serial].end();
                    ui->set_monet(true);
                    ui->invoke_edit_path(true,"/scroll-demo");
                    return;
                case 8:
                    test_passed &= window.take_snapshot().has_value();
                    window.dispatch_pointer_scroll_event(start,0,-264);
                    test_passed &= window.take_snapshot().has_value() && ui->get_left_scroll() < -250;
                    ui->invoke_edit_path(true,"/sdcard");
                    return;
                case 9:
                    test_passed &= window.take_snapshot().has_value();
                    {
                        auto started=Clock::now();
                        ui->invoke_browse(true,-4);
                        if (left.busy || left.rows.size()!=60) {
                            std::cerr<<"Recent directory was not restored synchronously\n";
                            test_passed=false;
                        }
                        std::cout<<"Cached back navigation (us): "
                                 <<std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-started).count()<<'\n';
                    }
                    return;
                case 10:
                    test_passed &= window.take_snapshot().has_value();
                    if (std::abs(ui->get_left_scroll()+264)>2) {
                        std::cerr<<"Scroll restore failed: "<<ui->get_left_scroll()<<'\n';
                        test_passed=false;
                    }
                    ui->invoke_browse(true,-5);
                    return;
                case 11:
                    if (!cached_colors() || ui->get_color_source()!=3 || ui->get_dynamic_colors()->row_count()!=22) {
                        std::cerr<<"Palette cache failed\n";
                        test_passed=false;
                    }
                    ui->set_monet(false);
                    return;
                case 12:
                    if (!test_passed || serial!="ci-phone") { test_passed=false; timer.stop(); ui->hide(); return; }
                    job={files::Copy,serial,"/fixture-source","/fixture-target",{"first.test","second.test"}};
                    execute();
                    ui->invoke_stop_batch();
                    return;
                case 13:
                    if (ui->get_transferring() && attempts<60) { gesture=13; return; }
                    if (!ui->get_can_retry() || ui->get_completed()!=0 || ui->get_status()!=22) {
                        std::cerr<<"Batch stop failed, status "<<ui->get_status()<<" completed "<<ui->get_completed()<<'\n';
                        test_passed=false;
                    }
                    ui->invoke_command(true,41);
                    test_passed &= std::string_view(ui->get_pending())=="/fixture-source/first.test\n→ /fixture-target/first.test\n/fixture-source/second.test\n→ /fixture-target/second.test";
                    ui->invoke_confirm(false);
                    remaining={};
                    ui->set_can_retry(false);
                    status(0);
                    ui->invoke_pick(true,2,0);
                    ui->invoke_command(true,files::Symlink);
                    test_passed &= std::string_view(ui->get_filename())=="/sdcard/notes.txt.link";
                    ui->set_filename("relative");
                    ui->invoke_confirm(true);
                    test_passed &= ui->get_status()==18 && !ui->get_transferring();
                    {
                        auto &w=ui->window();
                        w.take_snapshot();
                        auto click=[&](float x,float y){
                            auto point=slint::LogicalPosition({x,y});
                            w.dispatch_pointer_press_event(point,slint::PointerEventButton::Left);
                            w.dispatch_pointer_release_event(point,slint::PointerEventButton::Left);
                        };
                        click(w.size().width/w.scale_factor()/2,w.size().height/w.scale_factor()/2-40);
                        test_passed &= !std::string_view(ui->get_pending()).empty();
                        click(20,20);
                        test_passed &= std::string_view(ui->get_pending()).empty() && !ui->get_transferring();
                    }
                    ui->invoke_command(true,files::Clear);
                    status(0);
                    ui->set_page(6);
                    return;
                case 14: {
                    if (attempts>=60) { timer.stop(); test_passed=false; ui->hide(); return; }
                    gesture=14;
                    if (ui->get_tool_busy()) return;
                    if (tool_step>0 && tool_step%2==0) {
                        int prev=tool_step/2-1;
                        if (ui->get_tool_state()!=(prev==6?4:1) ||
                            (prev==3 && ui->get_capture().size().width!=8) ||
                            (prev!=3 && std::string_view(ui->get_tool_output()).empty()) ||
                            (prev==0 && ui->get_package_list()->row_count()!=1) ||
                            !window.take_snapshot()) {
                            test_passed=false;
                            std::cerr<<"Tool failed "<<prev<<'\n';
                        }
                        if (prev==3) {
                            ui->invoke_save_capture();
                            auto path=fs::u8path(std::string(ui->get_tool_output()));
                            std::ifstream file(path,std::ios::binary);
                            std::string data((std::istreambuf_iterator<char>(file)),{});
                            test_passed &= path.parent_path()==config.parent_path()/"Downloads" &&
                                           !data.empty() && data==screenshot;
                        }
                    }
                    if (tool_step==13 && (!ui->get_package_list()->row_count() || ui->get_tool_state()!=1)) {
                        std::cerr<<"Tool cache did not restore the package list\n";
                        test_passed=false;
                    }
                    if (tool_step%2==0 && tool_step<14) {
                        ui->set_tool_index(tool_step/2==6 ? 0 : tool_step/2);
                    } else if (tool_step%2==1) {
                        int tool=tool_step/2;
                        ui->invoke_query_tool(tool,tool==6 || tool==0?"com.demo.notes":"");
                    }
                    if (++tool_step>14) {
                        clear_tool();
                        test_passed &= screenshot.empty() && std::string_view(ui->get_tool_output()).empty() &&
                                       ui->get_package_list()->row_count()==0 && ui->get_capture().size().width==0;
                        ui->set_page(0);
                        gesture=15;
                        if (!test_passed) { timer.stop(); ui->hide(); }
                    }
                    return;
                }
                }
            }
            if (navigation && !editing && attempts < 60) {
                if (!test_passed) std::cerr<<"File/setting checks failed before navigation\n";
                if (left.path!="/" || right.path!="/data/local/tmp")
                    std::cerr<<"Typed path failed: "<<left.path<<" / "<<right.path<<"\n";
                test_passed &= left.path == "/" && right.path == "/data/local/tmp";
                test_passed &= ui->get_left_back() && !ui->get_left_forward() && history[serial].size()>=3;
                std::ifstream values(config);
                std::string locale;
                int night, choice, dynamic;
                test_passed &= bool(values >> locale >> night >> choice >> dynamic) && choice == 3 && dynamic == 0;
                ui->set_theme(0);
                restore_settings();
                test_passed &= ui->get_theme() == 3 && !monet;
                ui->invoke_browse(true,-4);
                test_passed &= ui->get_left_forward() && left.path=="/sdcard";
                editing = true;
                return;
            }
            if (navigation && editing && attempts < 60 && editor.names.empty()) {
                if (ui->get_transferring()) return;
                if (ui->get_status() != 7) {
                    ui->invoke_filter("");
                    ui->invoke_pick(true, 2, 0);
                    ui->invoke_command(true, files::Edit);
                    return;
                }
            }
            if (navigation) {
                timer.stop();
                test_passed &= ui->get_editing() && std::string(ui->get_draft()) == "hello" &&
                    !ui->get_left_failed() && !ui->get_right_failed() &&
                    !ui->get_left_busy() && !ui->get_right_busy();
                if (ui->get_editing()) {
                    ui->set_draft("中文 hello hello");
                    ui->set_needle("hello");
                    ui->set_replacement("OK");
                    ui->invoke_find_text(0);
                    ui->invoke_find_text(1);
                    test_passed &= std::string_view(ui->get_draft())=="中文 OK hello";
                    ui->invoke_find_text(2);
                    test_passed &= std::string_view(ui->get_draft())=="中文 OK OK";
                    ui->invoke_preview_code();
                    test_passed &= ui->window().take_snapshot().has_value();
                    ui->set_syntax(false);
                    ui->set_draft("new text");
                    ui->invoke_close_editor();
                    test_passed &= ui->get_operation() == 12;
                    ui->invoke_confirm(false);
                    test_passed &= ui->get_editing();
                    ui->invoke_save_text(ui->get_draft());
                    test_passed &= ui->get_operation() == files::Save;
                    ui->invoke_confirm(false);
                    ui->set_editing(false);
                    ui->invoke_sort(true, false,0);
                    ui->invoke_pick(true, 0, 0);
                    ui->invoke_command(true, files::OpenOpposite);
                    test_passed &= right.path == "/sdcard/Download" && left.path == "/sdcard";
                    if (auto image_file = std::getenv("DNY_FIXTURE_IMAGE")) {
                        std::ifstream jpg(fs::u8path(image_file), std::ios::binary);
                        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(jpg)), {});
                        auto image = slint::Image::load_from_data(bytes,"jpg");
                        test_passed &= image.size().width>0;
                        ui->set_photo(image);
                        ui->set_viewing(true);
                        test_passed &= ui->window().take_snapshot().has_value();
                        ui->window().dispatch_pointer_scroll_event(slint::LogicalPosition({460,280}),0,120);
                        auto cx=ui->window().size().width/ui->window().scale_factor()/2.f;
                        auto cy=ui->window().size().height/ui->window().scale_factor()/2.f+27;
                        test_passed &= ui->get_zoom()>1 &&
                            std::abs(ui->get_pan_x()-(460-cx)*(1-ui->get_zoom()))<0.5 &&
                            std::abs(ui->get_pan_y()-(280-cy)*(1-ui->get_zoom()))<0.5;
                        ui->window().dispatch_pointer_scroll_event(slint::LogicalPosition({460,280}),0,-120);
                        test_passed &= std::abs(ui->get_pan_x())<0.5 && std::abs(ui->get_pan_y())<0.5;
                        ui->invoke_close_image();
                    }
                }
                if (!test_passed) std::cerr << "Navigation: " << left.path << " | " << right.path << '\n';
                ui->hide();
                return;
            }
            if (argc > 3 && (std::string_view(argv[3]) == "info" || std::string_view(argv[3]) == "mode")) {
                if (attempts == 4 && !left.visible.empty()) {
                    auto row=std::find_if(left.visible.begin(),left.visible.end(),[](const auto &item){return !item.folder;});
                    ui->invoke_pick(true, row==left.visible.end()?0:int(row-left.visible.begin()), 0);
                    ui->invoke_command(true, std::string_view(argv[3]) == "info" ? files::Inspect : files::ReadMode);
                    return;
                }
                if (ui->get_transferring() && attempts < 60) return;
            }
            if (argc>3 && std::string_view(argv[3])=="purge" && serial=="ci-phone") {
                ui->set_operation(files::Purge);
                ui->set_delete_count(1);
                ui->set_pending("/sdcard/notes.txt");
            }
            if (argc>3 && std::string_view(argv[3])=="delete" && serial=="ci-phone") {
                ui->invoke_command(true,files::SelectAll);
                ui->invoke_command(true,files::Delete);
            }
            if (argc>3 && std::string_view(argv[3])=="long-path")
                ui->set_left_path("/sdcard/Android/data/com.example.longname/files/Documents/2026/December/Camera");
            if (argc > 3 && std::string_view(argv[3]) == "bookmarks") {
                ui->invoke_mark(true); ui->invoke_mark(false);
                ui->invoke_annotate(0,"Android","SD");
                ui->invoke_filter_group(0);
                ui->set_page(1);
            }
            if (argc > 3 && std::string_view(argv[3]) == "image") {
                ui->set_photo(slint::Image::load_from_path("img/dfy.jpg"));
                ui->set_viewing(true);
                ui->set_editor_path("dfy.jpg");
            }
            if (argc>3 && std::string_view(argv[3])=="icons") {
                using namespace std::string_literals;
                left.rows=parse_listing("DCIM/\0app.apk\0backup.zip\0config.json\0image.png\0lib.so\0music.mp3\0notes.txt\0report.pdf\0run.sh\0"s);
                present(true);
            }
            if (argc>3 && std::string_view(argv[3])=="text") {
                ui->set_editing(true);
                ui->set_editor_path("/sdcard/Download/example.txt");
                ui->set_draft(slint::SharedString("device_name = Dny\n# 中文注释\n\n"+std::string(200,'x')+"\nlast line"));
            }
            if (argc>3 && std::string_view(argv[3])=="editor") {
                ui->set_editing(true);
                ui->set_editor_path("/sdcard/example.py");
                ui->set_draft("def hello():\n    # demo\n    return 42");
                ui->invoke_preview_code();
            }
            if (argc > 3 && std::string_view(argv[3]) == "rename") {
                ui->invoke_pick(true, 0, 0);
                ui->invoke_command(true, files::Rename);
            }
            if (argc > 3 && std::string_view(argv[3]) == "link") {
                ui->set_page(2);
                ui->set_link_message(link_manager::message(link_manager::OnlyUSB,ui->get_language()));
                auto &window=ui->window();
                window.take_snapshot();
                auto point=slint::LogicalPosition({window.size().width/window.scale_factor()-210,123});
                window.dispatch_pointer_press_event(point,slint::PointerEventButton::Left);
                window.dispatch_pointer_release_event(point,slint::PointerEventButton::Left);
            }
            if (argc>3 && std::string_view(argv[3])=="symlink") {
                ui->invoke_pick(true,2,0);
                ui->invoke_command(true,files::Symlink);
                ui->set_filename("/sdcard/Download/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/visible-end.txt");
                auto &w=ui->window();
                w.take_snapshot();
                auto at=slint::LogicalPosition({490,446});
                w.dispatch_pointer_press_event(at,slint::PointerEventButton::Left);
                w.dispatch_pointer_release_event(at,slint::PointerEventButton::Left);
                w.dispatch_key_press_event(slint::platform::key_codes::End);
                w.dispatch_key_release_event(slint::platform::key_codes::End);
            }
            if (argc>3 && std::string_view(argv[3])=="processes" && serial=="ci-phone") {
                ui->set_page(6);ui->set_tool_index(1);
            }
            if(argc>3 && std::string_view(argv[3])=="trash-list" && serial=="ci-phone"){
                if(!tool_step++){ui->set_page(9);return;}
                std::vector<TrashRow> rows;
                for(int n=0;n<30;++n){
                    auto name=(n%2?"Album-":"report-")+std::to_string(n)+(n%2?"":".txt");
                    rows.push_back({.name=slint::SharedString(name),.path=slint::SharedString("/sdcard/Download/"+name),.size=n%2?"16 MiB":"4 KiB",.folder=n%2!=0});
                }
                ui->set_bin_device("ci-phone");ui->set_bin_size("240 MiB");
                ui->set_bin_rows(std::make_shared<slint::VectorModel<TrashRow>>(rows));
                auto &w=ui->window();
                w.take_snapshot();
                w.dispatch_pointer_press_event(slint::LogicalPosition({280,470}),slint::PointerEventButton::Left);
                for(int y=460;y>=326;y-=10)w.dispatch_pointer_move_event(slint::LogicalPosition({280,float(y)}));
                w.dispatch_pointer_release_event(slint::LogicalPosition({280,326}),slint::PointerEventButton::Left);
            }
            if (argc>3 && std::string_view(argv[3])=="settings-media" && serial=="ci-phone") {
                if(!tool_step) {
                    ui->set_page(3);
                    tool_step=1;
                    return;
                }
                if(tool_step++==1) {
                    ui->window().take_snapshot();
                    ui->window().dispatch_pointer_scroll_event(slint::LogicalPosition({460,280}),0,-490);
                    return;
                }
            }
            if (argc>3 && std::string_view(argv[3])=="packages" && serial=="ci-phone") {
                if (!tool_step) {
                    ui->set_page(6);
                    ui->invoke_query_tool(0,"");
                    tool_step=1;
                    return;
                }
                if (ui->get_tool_busy() && attempts<60) return;
            }
            if(preview_test) {
                if(serial!="ci-phone"||attempts>40){test_passed=false;timer.stop();ui->hide();return;}
                if(tool_step==0){
                    ui->set_video_previews(true);
                    for(auto side:{true,false}){
                        auto &pane=side?left:right;
                        using namespace std::string_literals;
                        auto samples=parse_listing("DNY4\0./Camera.jpg\0./Artwork.png\0./Animation.gif\0./Clip.mp4\0./Travel.heic\0./Sample.avif\0\0"
                            "75331|2026-01-02 03:06:00|-rw-r--r--\n215676|2026-01-02 03:07:00|-rw-r--r--\n"
                            "268503|2026-01-02 03:08:00|-rw-r--r--\n177860|2026-01-02 03:09:00|-rw-r--r--\n"
                            "718114|2026-01-02 03:10:00|-rw-r--r--\n113604|2026-01-02 03:11:00|-rw-r--r--\0"s);
                        pane.rows.insert(pane.rows.end(),samples.begin(),samples.end());
                        for(int i=0;i<90;++i){
                            Entry filler{};filler.name=slint::SharedString("scroll-"+std::to_string(i)+".txt");
                            pane.rows.push_back(filler);
                        }
                        present(side);
                    }
                    ++tool_step;return;
                }
                auto ready=[&](const auto &pane){
                    size_t end=pane.visible.size()-(tool_step==1?90:0);
                    for(size_t i=end-6;i<end;++i)
                        if(!pane.model->row_data(i)->preview.size().width)return false;
                    return true;
                };
                if(!ready(left)||!ready(right))return;
                if(tool_step==1){
                    // Scroll outside the viewport, then beyond row retention. Both
                    // returns must be synchronous, without disk or Android decoding.
                    android_bridge::dex.clear();
                    auto scroll=[&](int row){ui->set_left_scroll(-44.f*row);update_previews(true,preview_left);};
                    scroll(25);
                    bool retained=ready(left);
                    scroll(78);
                    bool evicted=!ready(left);
                    scroll(0);
                    if(!retained || !evicted || !ready(left)){test_passed=false;timer.stop();ui->hide();return;}
                    recent_previews.clear();
                    left.rows.resize(left.rows.size()-90);right.rows.resize(right.rows.size()-90);
                    present(true);present(false);++tool_step;return;
                }
            }
            if(argc>3 && std::string_view(argv[3])=="packages-scroll"){
                ui->set_page(6);ui->set_tool_index(0);ui->set_tool_state(1);
                std::vector<slint::SharedString> rows;
                for(int i=0;i<40;++i)rows.emplace_back("com.example.test"+std::to_string(i));
                ui->set_package_list(std::make_shared<slint::VectorModel<slint::SharedString>>(rows));
                auto &w=ui->window();
                w.take_snapshot();
                auto start=slint::LogicalPosition({280,550});
                w.dispatch_pointer_press_event(start,slint::PointerEventButton::Left);
                for(int y=540;y>=406;y-=10)w.dispatch_pointer_move_event(slint::LogicalPosition({280,float(y)}));
                w.dispatch_pointer_release_event(slint::LogicalPosition({280,410}),slint::PointerEventButton::Left);
            }
            if(argc>3 && std::string_view(argv[3])=="terminal"){ui->set_page(8);ui->set_station(1);}
            if(argc>3 && std::string_view(argv[3])=="digest"){
                ui->set_operation(35);
                ui->set_pending("digest");
                ui->set_details(std::make_shared<slint::VectorModel<slint::SharedString>>(std::vector<slint::SharedString>{slint::SharedString(std::string(32,'a')),slint::SharedString(std::string(64,'b'))}));
            }
            if (argc>3 && std::string_view(argv[3])=="more") {
                auto &w=ui->window();
                auto point=slint::LogicalPosition({220,344});
                w.dispatch_pointer_press_event(point,slint::PointerEventButton::Right);
                w.dispatch_pointer_release_event(point,slint::PointerEventButton::Right);
                auto more=slint::LogicalPosition({265,573});
                w.dispatch_pointer_press_event(more,slint::PointerEventButton::Left);
                w.dispatch_pointer_release_event(more,slint::PointerEventButton::Left);
            }
            if (argc > 3 && std::string_view(argv[3]) == "run-menu") {
                left.rows[2].name="example.sh";
                left.rows[2].kind=files::kind("example.sh");
                left.rows[2].extension="SH";
                present(true);
            }
            if (argc > 3 && (std::string_view(argv[3]) == "menu" || std::string_view(argv[3])=="run-menu")) {
                auto &window = ui->window();
                auto point = slint::LogicalPosition({220, 344});
                window.dispatch_pointer_press_event(point, slint::PointerEventButton::Right);
                window.dispatch_pointer_release_event(point, slint::PointerEventButton::Right);
            }
            auto pixels = ui->window().take_snapshot();
            std::cout << "Android entries: " << left.rows.size()
                      << ", right entries: " << right.rows.size() << std::endl;
            test_passed = pixels.has_value() && !ui->get_left_failed()
                         && !ui->get_right_failed() && !ui->get_left_busy() && !ui->get_right_busy();
            if (std::getenv("DNY_EXPECT_FIXTURE")) {
                test_passed = test_passed && serial == "ci-phone" && left.rows.size() == 3
                              && left.rows[0].folder && !left.rows[2].folder && !right.rows.empty();
            }
            if (pixels && argc > 2) {
                std::ofstream ppm(argv[2], std::ios::binary);
                ppm << "P6\n" << pixels->width() << " " << pixels->height() << "\n255\n";
                for (auto px : *pixels) ppm.put(px.r).put(px.g).put(px.b);
            }
            if (test_passed && std::getenv("DNY_EXPECT_FIXTURE")) {
                auto &window = ui->window();
                auto swipe = [&](float x, float dx, float dy, float end_x, float end_y) {
                    auto start = slint::LogicalPosition({x, 256});
                    window.dispatch_pointer_move_event(start);
                    window.dispatch_pointer_press_event(start, slint::PointerEventButton::Left);
                    window.dispatch_pointer_move_event(slint::LogicalPosition({x + dx, 256 + dy}));
                    auto end = slint::LogicalPosition({end_x, end_y});
                    window.dispatch_pointer_move_event(end);
                    window.dispatch_pointer_release_event(end, slint::PointerEventButton::Left);
                };
                // A deliberately horizontal drag can now start on the filename.
                swipe(200, 30, 0, 760, 256);
                test_passed &= std::string(ui->get_pending())=="/sdcard/Download\n→ /data/Download";
                ui->invoke_confirm(false);
                ui->invoke_command(true,files::Clear);
                swipe(144, 8, 22, 760, 256);
                test_passed &= std::string_view(ui->get_pending()).empty() && !left.busy && !ui->get_left_count();
                swipe(144, 30, 0, 760, 256);
                if (std::string(ui->get_pending()) != "/sdcard/Download\n→ /data/Download") {
                    std::cerr << "Unexpected drag result: " << ui->get_pending() << '\n';
                    test_passed = false;
                }
                ui->invoke_confirm(false);
                swipe(144, -30, 0, 46, 172);
                if (ui->get_operation() != files::Download || job.names.size() != 1 || job.names[0] != "Download") {
                    std::cerr << "Download target test failed\n";
                    test_passed = false;
                }
                ui->invoke_confirm(false);
                right.rows.push_back(left.rows.front());
                ui->invoke_copy_item(true, 0);
                test_passed &= ui->get_conflicts() == 1 &&
                    std::string(ui->get_pending()) == "/sdcard/Download\n→ /data/Download (1)";
                ui->invoke_skip_conflicts();
                test_passed &= job.names.empty() && !ui->get_transferring() && std::string_view(ui->get_pending()).empty();
                right.rows.pop_back();
#ifdef _WIN32
                // Act as a Windows drop target. Request metadata, then stream the mocked phone file.
                auto *source = new PhoneFiles({files::DragOut,serial,"/sdcard","",{"notes.txt"}});
                source->prepare();
                FORMATETC descriptor{CLIPFORMAT(RegisterClipboardFormatW(L"FileGroupDescriptorW")),
                                     nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
                FORMATETC content{CLIPFORMAT(RegisterClipboardFormatW(L"FileContents")),
                                  nullptr,DVASPECT_CONTENT,0,TYMED_ISTREAM};
                STGMEDIUM medium{};
                if (SUCCEEDED(source->GetData(&descriptor, &medium))) {
                    auto *group = static_cast<FILEGROUPDESCRIPTORW *>(GlobalLock(medium.hGlobal));
                    test_passed &= group && group->cItems == 1 && std::wstring_view(group->fgd[0].cFileName) == L"notes.txt";
                    if (group) GlobalUnlock(medium.hGlobal);
                    ReleaseStgMedium(&medium);
                } else test_passed = false;
                if (SUCCEEDED(source->GetData(&content, &medium))) {
                    char bytes[8]{};
                    ULONG count = 0;
                    test_passed &= SUCCEEDED(medium.pstm->Read(bytes,sizeof(bytes),&count)) &&
                                   std::string_view(bytes,count) == "hello";
                    ReleaseStgMedium(&medium);
                } else {
                    std::cerr << "Windows file stream failed\n";
                    test_passed = false;
                }
                source->Release();
                // Exercise WM_DROPFILES with the running executable. Cancel before any upload.
                auto sample = fs::absolute(argv[0]).wstring();
                auto parent = fs::absolute(argv[0]).parent_path().wstring();
                sample.push_back(L'\0');
                sample += parent;
                auto data = GlobalAlloc(GHND, sizeof(DROPFILES) + (sample.size() + 2) * sizeof(wchar_t));
                auto files = static_cast<DROPFILES *>(GlobalLock(data));
                files->pFiles = sizeof(DROPFILES);
                files->fWide = TRUE;
                files->pt = {LONG(760 * window.scale_factor()), LONG(256 * window.scale_factor())};
                std::copy(sample.begin(), sample.end(), reinterpret_cast<wchar_t *>(files + 1));
                GlobalUnlock(data);
                SendMessageW(window.win32_hwnd(), WM_DROPFILES, reinterpret_cast<WPARAM>(data), 0);
                if (job.names.size()!=2 || std::string(ui->get_pending()).find("→ /data/dny.exe") == std::string::npos) {
                    std::cerr << "Unexpected desktop drop: " << ui->get_pending() << '\n';
                    test_passed = false;
                }
                ui->invoke_confirm(false);
#endif
                slint::DataTransfer payload;
                test_passed &= !ui->invoke_accepts_files(payload);
                payload.set_file_paths(std::vector<fs::path>{fs::absolute(argv[0])});
                test_passed &= ui->invoke_accepts_files(payload) && ui->invoke_receive_files(true,payload);
                test_passed &= job.names.size()==1 && job.folder=="/sdcard";
                ui->invoke_confirm(false);
                ui->invoke_pick(true, 0, 0);
                ui->invoke_pick(true, 2, 1);
                test_passed &= ui->get_left_count() == 2;
                ui->invoke_command(true,36);
                test_passed &= ui->get_clipboard_count()==2 && !ui->get_cutting();
                ui->invoke_command(false,38);
                test_passed &= job.folder=="/sdcard" && job.destination=="/data" &&
                               job.action==files::Copy && job.names.size()==2;
                ui->invoke_confirm(false);
                ui->invoke_command(true,37);
                ui->invoke_command(true,38);
                test_passed &= ui->get_status()==21 && ui->get_cutting();
                ui->invoke_command(false,38);
                test_passed &= job.action==files::Move && job.from_clipboard;
                ui->invoke_confirm(false);
                ui->invoke_command(true,39);
                test_passed &= ui->get_clipboard_count()==0;
                ui->invoke_command(true, files::Delete);
                test_passed &= ui->get_delete_count()==2 && std::string(ui->get_pending()) == "/sdcard/Download\n/sdcard/notes.txt";
                ui->invoke_confirm(false);
                ui->invoke_pick(true, 0, 2);
                test_passed &= ui->get_left_count() == 3;
                ui->invoke_command(true, files::Clear);
                test_passed &= ui->get_left_count() == 0;
                ui->invoke_command(true, files::SelectFolders);
                test_passed &= ui->get_left_count() == 2 && !left.marks[2];
                ui->invoke_command(true, files::InvertSelection);
                test_passed &= ui->get_left_count() == 1 && left.marks[2];
                ui->invoke_command(true, files::SelectAll);
                ui->invoke_command(true, files::SelectFiles);
                test_passed &= ui->get_left_count() == 1 && left.marks[2];
                ui->invoke_command(true, files::Clear);
                auto click = [&](float x, float y) {
                    slint::LogicalPosition pos({x,y});
                    window.dispatch_pointer_move_event(pos);
                    window.dispatch_pointer_press_event(pos, slint::PointerEventButton::Left);
                    window.dispatch_pointer_release_event(pos, slint::PointerEventButton::Left);
                };
                test_passed &= window.take_snapshot().has_value();
                click(220,344);
                namespace keys=slint::platform::key_codes;
                window.dispatch_key_press_event(keys::Control);
                window.dispatch_key_press_event("c");
                window.dispatch_key_release_event("c");
                window.dispatch_key_release_event(keys::Control);
                if (ui->get_clipboard_count()!=1) {
                    std::cerr<<"Copy shortcut failed, selection "<<ui->get_left_count()<<'\n';
                    test_passed=false;
                }
                ui->invoke_command(true,39);
                window.dispatch_key_press_event(keys::F2);
                window.dispatch_key_release_event(keys::F2);
                if (std::string_view(ui->get_filename())!="notes.txt" || ui->get_operation()!=files::Rename) {
                    std::cerr<<"F2 shortcut failed\n";
                    test_passed=false;
                }
                ui->invoke_confirm(false);
                ui->invoke_command(true,files::Clear);
                ui->invoke_command(true, files::NewFolder);
                test_passed &= window.take_snapshot().has_value();
                // The newly created name field takes focus regardless of window scale and font metrics.
                for (const char *key : {"f","o","l","d","e","r"}) {
                    window.dispatch_key_press_event(key);
                    window.dispatch_key_release_event(key);
                }
                if (std::string_view(ui->get_filename()) != "folder") {
                    std::cerr << "Themed input did not accept text: " << ui->get_filename() << "\n";
                    test_passed = false;
                }
                ui->set_filename("../bad");
                ui->invoke_confirm(true);
                test_passed &= !ui->get_transferring() && ui->get_status() == 6;
                ui->invoke_confirm(false);
                ui->invoke_sort(true, true,0);
                test_passed &= std::string_view(left.visible.front().name) == "Music"
                           && !left.visible.back().folder;
                ui->invoke_filter("MUS");
                test_passed &= left.visible.size() == 1 && left.visible[0].folder;
                if (!test_passed) std::cerr<<"File gesture or shortcut check failed\n";
                ui->invoke_mark(true);
                ui->invoke_mark(false);
                ui->set_keys("Q X V A H +N"); ui->invoke_apply_keys();
                test_passed &= ui->invoke_binding("q",false)==36 && ui->invoke_binding("c",false)==0;
                ui->set_keys("X X V A H +N"); ui->invoke_apply_keys();
                test_passed &= ui->get_key_state()==-1 && ui->invoke_binding("q",false)==36;
                ui->set_keys(preferences::defaults); ui->invoke_apply_keys();
                if (shown.size()==2) {
                    auto original=saved[shown[0]].path;
                    ui->invoke_reorder(0,1);
                    test_passed &= saved[shown[1]].path==original;
                    ui->invoke_reorder(1,-1);
                    ui->invoke_filter_group(0);
                    ui->invoke_fold(0);
                    test_passed &= shown.size()==1;
                    ui->invoke_fold(0);
                }
                test_passed &= ui->get_left_saved() && ui->get_right_saved() && shown.size() == 2;
                ui->invoke_annotate(0,"A","test note");
                test_passed &= saved.size() == 2 && saved.back().note == "test note";
                ui->invoke_filter_group(2);
                test_passed &= shown.size()==1 && saved[shown[0]].note=="test note";
                ui->invoke_filter_group(0);
                ui->invoke_annotate(1,"","test note");
                auto left_index = saved.front().path == left.path ? 0 : 1;
                ui->invoke_remove_bookmark(left_index);
                test_passed &= !ui->get_left_saved() && ui->get_right_saved();
                test_passed &= ui->invoke_create_group("empty group") && shown.empty();
                test_passed &= !ui->invoke_create_group("empty group");
                ui->invoke_filter_group(1);
                if (!test_passed) std::cerr<<"Bookmark checks failed, visible="<<shown.size()<<"\n";
                if (fixture) {
                    history["alias"]={"/test"};
                    saved.push_back({"alias","/test","demo","note"});
                    bind_profile("alias","physical");
                    persist_profiles();
                    auto persisted=files::load_json(profiles/(link_manager::digest("physical")+".json"));
                    test_passed &= persisted.at("bookmarks").size()==1 && persisted.at("history").at(0)=="/test";
                    ui->set_page(7);
                    ui->invoke_manage_mcp(-1);
                    test_passed &= window.take_snapshot().has_value();
                    auto count=ui->get_enabled_count();
                    auto width=window.size().width/window.scale_factor();
                    click(width-78,302);
                    if (ui->get_enabled_count()!=count-1 || access_log::Policy(config.parent_path()).allows("device_info")) {
                        test_passed=false;
                        std::cerr<<"Permission switch failed\n";
                    }
                    ui->invoke_manage_mcp(-3);
                }
                for (int page : {1, 2, 3, 4, 0}) {
                    ui->set_page(page);
                    ui->invoke_change_language(page % 2);
                    ui->set_dark(page % 2);
                    test_passed &= ui->window().take_snapshot().has_value();
                    if (page == 3) {
                        auto width = window.size().width / window.scale_factor();
                        click(width - 86, 292);
                        if (ui->get_dark()) {
                            std::cerr << "Themed switch did not toggle\n";
                            test_passed = false;
                        }
                        click(width - 250, 244);
                        if (ui->get_language() != 0) {
                            std::cerr << "Language segment did not select Chinese\n";
                            test_passed = false;
                        }
                    }
                }
                ui->invoke_copy_item(true, 0);
                test_passed &= std::string(ui->get_pending()) == "/sdcard/Music\n→ /data/Music";
                ui->invoke_confirm(false);
                auto point = slint::LogicalPosition({800, 166});
                window.dispatch_pointer_press_event(point, slint::PointerEventButton::Left);
                window.dispatch_pointer_release_event(point, slint::PointerEventButton::Left);
                for (auto key : {"/local/tmp/", "\n"}) {
                    window.dispatch_key_press_event(key);
                    window.dispatch_key_release_event(key);
                }
                ui->set_theme(3);
                ui->set_monet(false);
                ui->invoke_browse(true, -1);
                navigation = true;
                return;
            }
            timer.stop();
            ui->hide();
        });
    }
    ui->run();
#ifndef _WIN32
    desktop::close();
    for (const auto &folder:drag_folders) {
        std::error_code ec;
        fs::remove_all(folder,ec);
    }
#endif
    host.stop();
    closing->store(true);
    preview_timer.stop();
    preview_left.stop=true;preview_right.stop=true;
    for(auto state:{&preview_left,&preview_right})if(state->worker.valid())state->worker.wait();
    if(report.valid())report.wait();
    if(watch_folder.valid())watch_folder.wait();
    stop_wallpaper=true; if (wallpaper.valid()) wallpaper.wait();
    if (discovery.valid()) discovery.wait();
    if (transfer.valid()) transfer.wait();
    for (const auto &folder:media_folders) {
        std::error_code ec;
        fs::remove_all(folder,ec);
    }
    if (tool_worker.valid()) tool_worker.wait();
    if (thumbnails.valid()) thumbnails.wait();
    if (admin_worker.valid()) admin_worker.wait();
    if (bin_worker.valid()) bin_worker.wait();
    if (cleanup_worker.valid()) cleanup_worker.wait();
    if (prefetch.valid()) prefetch.wait();
    if (left.worker.valid()) left.worker.wait();
    if (right.worker.valid()) right.worker.wait();
    if (fixture||preview_test) {
        std::error_code cleanup;
        fs::remove_all(config.parent_path(),cleanup);
    }
    if (ui_test) return test_passed ? 0 : 1;
    std::error_code ec;
    fs::create_directories(config.parent_path(), ec);
    try {persist_profiles();} catch (...) {std::cerr<<"Cannot save profiles\n";}
    save_settings();
}
