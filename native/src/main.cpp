#include "app.h"
#include "operations.hpp"
#include "terminal.hpp"
#include "download.hpp"
#include "file_tools.hpp"
#include "editor.hpp"
#include "phone_status.hpp"
#include "mcp_host.hpp"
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
        if (line.empty() || line == "." || line == ".." || line.find('/') != std::string::npos) return;
        auto a=meta.find('|'), b=meta.rfind('|');
        if (a!=meta.npos && b>a+16 && meta.size()>=b+11) {
            modified=meta.substr(a+1,b-a-1);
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
                             .bytes=slint::SharedString(byte_key), .modified=slint::SharedString(modified)});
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

fs::path settings_file() {
#ifdef _WIN32
    if (auto dir = _wgetenv(L"LOCALAPPDATA")) return fs::path(dir) / "DnyManager/preferences";
#elif defined(__APPLE__)
    return user_home() / "Library/Application Support/DnyManager/preferences";
#else
    if (auto dir = std::getenv("XDG_CONFIG_HOME"); dir && *dir)
        return fs::path(dir) / "DnyManager/preferences";
#endif
    return user_home() / ".config/DnyManager/preferences";
}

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

std::vector<fs::path> legacy_locations(const char *program) {
    std::error_code ec;
    auto exe=fs::absolute(program,ec);
#ifdef _WIN32
    std::wstring buffer(32768,0);
    auto n=GetModuleFileNameW(nullptr,buffer.data(),DWORD(buffer.size()));
    if (n && n<buffer.size()) exe=buffer.substr(0,n);
#elif defined(__linux__)
    auto actual=fs::read_symlink("/proc/self/exe",ec);
    if (!ec) exe=actual;
#endif
    std::vector<fs::path> dirs{settings_file().parent_path(),exe.parent_path()};
#ifdef __linux__
    auto xdg=std::getenv("XDG_DATA_HOME");
    dirs.push_back((xdg && *xdg?fs::path(xdg):user_home()/".local/share")/"DnyManager");
#endif
    // Source checkout and the 2.0 Windows package.
    auto cwd=fs::current_path(ec);
    if (!ec && fs::exists(cwd/"qml_model.py",ec)) dirs.push_back(cwd);
    return dirs;
}

int main(int argc, char **argv) {
    const bool mcp_test=argc==2 && std::string_view(argv[1])=="--mcp-test" && std::getenv("DNY_EXPECT_FIXTURE");
    auto ui = App::create();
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
    const auto config = fixture ? files::temporary_folder(fs::temp_directory_path()) / "preferences" : settings_file();
    bool monet = !ui_test;
    auto restore_settings = [&] {
        std::string language;
        bool dark = false;
        std::ifstream preferences(config);
        if (!(preferences >> language >> dark)) return;
        int theme = 0;
        if (preferences >> theme && theme >= 0 && theme < 5) ui->set_theme(theme);
        // Keep existing non-default themes when upgrading three-field preferences.
        if (!(preferences >> monet)) monet = theme == 0;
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
                     << ui->get_dark() << ' ' << ui->get_theme() << ' ' << ui->get_monet()))
            std::cerr << "Cannot save preferences\n";
    };
    PaneState right{"/data"}, left{"/sdcard"};
    std::vector<slint::SharedString> devices;
    std::string serial;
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
    slint::Timer telemetry;
    telemetry.start(slint::TimerMode::Repeated,std::chrono::milliseconds(250),[&] {
        using namespace std::chrono_literals;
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
    std::string query;
    auto update_selection = [&](bool first) {
        auto &pane = first ? left : right;
        int count = int(std::count(pane.marks.begin(), pane.marks.end(), true));
        auto index = std::find(pane.marks.begin(), pane.marks.end(), true) - pane.marks.begin();
        bool file = count == 1 && !pane.visible[index].folder;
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
    const auto history_file = config.parent_path() / "history";
    if (!ui_test) {
        std::ifstream input(history_file);
        std::string id, path;
        while (input >> std::quoted(id) >> std::quoted(path))
            if (!normalize(path).empty() && history[id].size()<100) history[id].push_back(path);
    }
    auto show_history = [&] {
        std::vector<slint::SharedString> list;
        for (const auto &path : history[serial]) list.emplace_back(path);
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
    int group_index = 0;
    auto update_bookmarks = [&] {
        if (!ui_test && !imported && !serial.empty() && ui->get_device_index()>=0) {
            for (const auto &dir:legacy_locations(argv[0])) {
                std::ifstream input(dir/"bookmarks.json");
                if (!input) continue;
                auto data=nlohmann::json::parse(input,nullptr,false);
                if (import_bookmarks(data,serial,saved)) {
                    imported=modified=true;
                    break;
                }
            }
        }
        auto previous = group_index > 0 && size_t(group_index) <= categories.size() ?
            categories[group_index-1] : std::string{};
        categories.clear();
        std::stable_sort(saved.begin(),saved.end(),[](const auto &a,const auto &b) { return a.category < b.category; });
        std::vector<slint::SharedString> groups{ui->get_language() ? "All groups" : "全部分组"};
        for (const auto &item : saved) {
            if (item.device != serial || (!categories.empty() && categories.back() == item.category)) continue;
            categories.push_back(item.category);
            groups.emplace_back(item.category.empty() ? (ui->get_language() ? "Default" : "默认") : item.category);
        }
        auto match = std::find(categories.begin(),categories.end(),previous);
        group_index = group_index > 0 && match != categories.end() ? int(match-categories.begin()) + 1 : 0;
        ui->set_groups(std::make_shared<slint::VectorModel<slint::SharedString>>(groups));
        ui->set_group_index(group_index);
        std::vector<Bookmark> items;
        shown.clear();
        bool left_saved = false, right_saved = false;
        for (size_t i = 0; i < saved.size(); ++i) {
            const auto &item = saved[i];
            if (item.device != serial || ui->get_device_index() < 0) continue;
            left_saved |= item.path == left.path;
            right_saved |= item.path == right.path;
            if (group_index && categories[group_index-1] != item.category) continue;
            shown.push_back(i);
            items.push_back(Bookmark{.path=slint::SharedString(item.path), .category=slint::SharedString(item.category), .note=slint::SharedString(item.note)});
        }
        ui->set_left_saved(left_saved);
        ui->set_right_saved(right_saved);
        ui->set_bookmarks(std::make_shared<slint::VectorModel<Bookmark>>(items));
    };
    ui->on_filter_group([&](int index) {
        group_index = index;
        update_bookmarks();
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
        SavedFolder item{serial, first ? left.path : right.path};
        if (!std::erase(saved, item)) saved.push_back(item);
        modified = true;
        update_bookmarks();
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
    auto publish = [&](bool first,bool failed,Rows rows) {
        auto &state=first ? left : right;
        if (!failed) {
            auto &recent = history[serial];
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
            return item.id!=serial || now-item.created>=std::chrono::seconds(4) ||
                   (!revisit && item.path==path);
        });
        if (revisit) {
            for (auto it=cache.rbegin();it!=cache.rend();++it) {
                if (it->path!=path) continue;
                publish(first,false,it->rows);
                return;
            }
        }
        pane.busy = true;
        if (first) ui->set_left_busy(true);
        else ui->set_right_busy(true);
        pane.worker = std::async(std::launch::async, [&, first, path, id=serial, closing] {
            Rows rows;
            bool failed = true;
            try {
                if (!id.empty()) {
                    rows = parse_listing(adb::detailed_list(id, path));
                    failed = false;
                }
            } catch (const std::exception &e) { std::cerr << e.what() << '\n'; }
            if (closing->load()) return;
            slint::invoke_from_event_loop([&, first, closing, failed, id, path, rows=std::move(rows)]() mutable {
                if (closing->load()) return;
                auto &state = first ? left : right;
                if (state.path!=path || serial!=id) failed=true;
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
        discovery=std::async(std::launch::async,[&,closing,action,force,current=serial,
            allowRestart=!left.busy && !right.busy && !ui->get_transferring() && !ui->get_editing(),
            ip=std::string(ui->get_phone_ip()),port=std::string(ui->get_phone_port()),trust=ui->get_trusted()] {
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
            if (closing->load()) return;
            slint::invoke_from_event_loop([&,closing,current,action,force,r=std::move(r)] {
                if (closing->load()) return;
                scanning=false;
                ui->set_link_busy(false);
                if (force) { ui->set_left_busy(false); ui->set_right_busy(false); }
                if (current!=serial) return;
                bool online=!r.selected.empty();
                bool changed=(online != (ui->get_device_index()>=0)) || (online && serial!=r.selected);
                if (changed && !force && (left.busy || right.busy || ui->get_transferring() ||
                    ui->get_editing() || ui->get_viewing() || !std::string_view(ui->get_pending()).empty())) {
                    host.bind_device(r.selected);
                    ui->set_dual(false);
                    return;
                }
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
                if (!force && !changed) return;
                if (changed) { clear_clipboard(); remaining={}; ui->set_can_retry(false); }
                cache.clear();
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
    ui->on_edit_path([&](bool first, slint::SharedString path) {
        active_left=first;
        ui->set_query("");
        load(first, std::string(path));
    });
    ui->on_forget_path([&](int i) {
        auto &recent = history[serial];
        if (size_t(i) >= recent.size()) return;
        recent.erase(recent.begin() + i);
        show_history();
    });
    ui->on_revisit([&](int i,bool first) {
        if (size_t(i)>=history[serial].size() || (first ? left : right).busy) return;
        ui->set_query(""); ui->set_page(0);
        load(first,history[serial][i]);
    });
    ui->on_open_bookmark([&](int i, bool first) {
        if (size_t(i) >= shown.size()) return;
        ui->set_page(0);
        ui->set_query("");
        load(first, saved[shown[i]].path);
    });
    ui->on_choose_device([&](int i) {
        if (ui->get_link_busy() || ui->get_mcp_state() > 0 || i < 0 || size_t(i) >= devices.size() || ui->get_transferring()) return;
        cache.clear();
        clear_clipboard(); remaining={}; ui->set_can_retry(false);
        serial = std::string(devices[i]);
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
    ui->set_desktop_drag(true);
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
    ui->on_find_text([&](int mode) { find.run(*ui,mode); });
    std::vector<std::string> gallery;
    ui->on_close_image([&] { ui->set_viewing(false); ui->set_photo(slint::Image()); });
    auto available = [&] {
        return ui->get_device_index() >= 0 && !ui->get_link_busy() && !ui->get_viewing() && !ui->get_transferring() &&
               std::string_view(ui->get_pending()).empty() && !left.busy && !right.busy;
    };
    std::atomic_bool stop_batch=false;
    ui->on_stop_batch([&] {
        if (ui->get_batch_transfer() && ui->get_transferring()) {
            stop_batch=true;
            ui->set_stopping(true);
        }
    });
    ui->on_cancel_search([&] {
        if (ui->get_searching()) { stop_batch=true; ui->set_stopping(true); }
    });
    auto execute = [&] {
        ui->set_searching(job.action==files::Search);
        stop_batch=false;
        bool resumable=job.action==files::Copy || job.action==files::Move ||
                       job.action==files::Upload || job.action==files::Download;
        ui->set_batch_transfer(resumable && job.names.size()>1);
        ui->set_stopping(false);
        ui->set_rate("");
        if (resumable) { remaining={}; ui->set_can_retry(false); }
        ui->set_transferring(true);
        ui->set_total(job.action==files::Pack ? 1 : int(job.names.size()));
        ui->set_completed(0);
        ui->set_current("");
        ui->set_percent(-1);
        status(1);
        transfer = std::async(std::launch::async, [&, task=job, closing,resumable]() mutable {
            size_t done = 0;
            bool stopped=false;
            try {
                if (task.action == files::DragOut) task.destination = utf8(files::temporary_folder(fs::temp_directory_path()));
                if (task.action==files::Pack || task.action==files::Unpack) {
                    files::archive(task);
                    done=task.names.size();
                } else if (task.action==files::Search) {
                    task.details=files::search(task,&stop_batch);
                    if (task.details.size()>500) task.details.resize(500);
                    done=1;
                } else if (task.action==files::Checksum) {
                    task.argument=files::checksum(task);
                    done=1;
                } else for (const auto &name : task.names) {
                    if (done && stop_batch.load()) { stopped=true; break; }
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
                    if (task.action == files::Edit)
                        task.original = files::read(task.device, files::child(task.folder, name), &task);
                    else if (task.action == files::Download || task.action == files::DragOut)
                        files::download(task,name,progress);
                    else if (task.action == files::Inspect || task.action == files::ReadMode)
                        task.details = files::inspect(task.device, files::child(task.folder, name), task.action == files::Inspect);
                    else files::transfer(task,name,progress);
                    ++done;
                }
            } catch (const std::exception &e) { std::cerr << e.what() << '\n'; }
            if (closing->load()) return;
            slint::invoke_from_event_loop([&, done, closing, resumable, stopped, task=std::move(task)]() mutable {
                if (closing->load()) return;
                ui->set_completed(int(done));
                ui->set_transferring(false);
                ui->set_rate("");
                ui->set_batch_transfer(false);
                ui->set_searching(false);
                if (task.action==files::Search && stop_batch.load()) { status(23); return; }
                bool ok = done == task.names.size();
                if (resumable && !ok && serial==task.device) {
                    remaining=task;
                    remaining.names.erase(remaining.names.begin(),remaining.names.begin()+done);
                    if (task.action==files::Upload)
                        remaining.details.erase(remaining.details.begin(),remaining.details.begin()+done);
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
                if (task.action==files::Search || task.action==files::Checksum) {
                    if (!ok) { status(19); return; }
                    status(0);
                    job=std::move(task);
                    if (job.action==files::Search) {
                        job.action=files::Results;
                        std::vector<slint::SharedString> values;
                        for (auto &path:job.details) values.emplace_back(path);
                        ui->set_details(std::make_shared<slint::VectorModel<slint::SharedString>>(values));
                        ui->set_pending(slint::SharedString(job.folder));
                    } else {
                        job.action=files::Digest;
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
                    job.action = task.action == files::Inspect ? files::Properties : files::ChangeMode;
                    ui->set_operation(job.action);
                    ui->set_pending(slint::SharedString(files::child(task.folder, task.names.front())));
                    return;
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
                if (task.action == files::ChangeMode && !ok) { status(10); return; }
                if (task.action == files::Edit) {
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
                            ui->set_viewing(true);
                            editor.original.clear();
                            return;
                        }
                        if (!ui->get_editing()) { pages={0}; ui->set_needle(""); ui->set_replacement(""); }
                        if (task.offset>pages.back()) pages.push_back(task.offset);
                        else while (pages.size()>1 && pages.back()>task.offset) pages.pop_back();
                        ui->set_text_page(int(pages.size()-1));
                        ui->set_more_text(task.has_more);
                        ui->set_syntax(false);
                        ui->set_find_label("");
                        find.reset();
                        editor=std::move(task);
                        ui->set_editor_path(slint::SharedString(files::child(editor.folder, editor.names.front())));
                        ui->set_readonly(editor.truncated);
                        ui->set_draft(slint::SharedString(editor.original));
                        ui->set_editing(true);
                        ui->invoke_highlight(0,0);
                    }
                    return;
                }
                if (task.action == files::Save) {
                    if (!ok) { status(8); return; }
                    ui->set_editing(false);
                }
                status(ok ? 2 : stopped ? 22 : 3);
                if (ok) ui->set_query("");
                cache.clear();
                load(true, left.path);
                load(false, right.path);
            });
        });
    };
    ui->on_read_page([&](int direction) {
        if (!available() || !ui->get_editing() || !editor.truncated || editor.device!=serial ||
            (direction<0 ? pages.size()<2 : !editor.has_more)) return;
        job={files::Edit,serial,editor.folder,editor.folder,editor.names};
        job.offset=direction<0 ? pages[pages.size()-2] : editor.offset+editor.original.size();
        execute();
    });
    ui->on_step_photo([&](int direction) {
        if (!ui->get_viewing() || ui->get_transferring() || gallery.size()<2 || serial!=editor.device) return;
        auto at=std::find(gallery.begin(),gallery.end(),editor.names.front());
        if (at==gallery.end()) return;
        auto index=(size_t(at-gallery.begin())+gallery.size()+(direction<0 ? -1 : 1))%gallery.size();
        job={files::Edit,serial,editor.folder,editor.folder,{gallery[index]}};
        execute();
    });
    auto prompt = [&](const std::string &message) {
        status(0);
        ui->set_replacing(false);
        ui->set_conflicts(int(job.renamed.size()));
        ui->set_operation(job.action);
        ui->set_filename(job.action == files::Rename ? slint::SharedString(job.names.front()) : slint::SharedString());
        ui->set_pending(slint::SharedString(message));
    };
    auto prepare_upload = [&](std::string folder,const std::vector<fs::path> &paths) {
        if (paths.empty()) return false;
        files::Task batch{files::Upload,serial,folder};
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
        if (paths && prepare_upload(first ? left.path : right.path,*paths)) return true;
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
        auto &pane = first ? left : right;
#ifndef _WIN32
        if (action==29) {
            auto target=pane.path;
            bool opened=desktop::show("Dny · "+target,ui->get_language()?
                "Drop local files or folders here to review the upload.":"将电脑文件或文件夹拖到这里，核对后再上传。",{},
                [&,target,id=serial](desktop::Paths paths) {
                    if (serial!=id || !available() || ui->get_editing() || !prepare_upload(target,paths)) status(5);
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
            if (remaining.names.empty() || remaining.device!=serial) return;
            job=remaining;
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
            if (clipboard.device!=serial || clipboard.names.empty()) return;
            if (clipboard.action==files::Move && clipboard.folder==pane.path) { status(21); return; }
            action=clipboard.action;
        }
        bool cross = action == files::Move || action == files::Copy;
        if (cross && !paste && (first ? ui->get_right_failed() : ui->get_left_failed())) { status(3); return; }
        job = {action, serial, pane.path, cross ? (first ? right.path : left.path) : pane.path};
        if (paste) {
            job=clipboard;
            job.destination=pane.path;
            job.from_clipboard=true;
        }
        if (action==files::Search) {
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
        if (action==files::Checksum || action==files::Unpack) {
            if (job.names.size()!=1 || !folders.empty()) return;
            if (action==files::Checksum) { execute(); return; }
        }
        if (action==files::Pack || action==files::Unpack) {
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
        if (action==files::Edit) {
            gallery.clear();
            for (auto &item:pane.visible) if (!item.folder && item.kind==1)
                gallery.emplace_back(item.name);
        }
        if (action == 28) { ui->invoke_copy_text(slint::SharedString(message)); status(2); return; }
        if ((action == files::Edit || action == files::Rename) && job.names.size() != 1) return;
        if (action >= files::Run && action <= files::ReadMode && job.names.size() != 1) return;
        if (action == files::Download) {
            auto downloads = user_home()/"Downloads";
#ifdef _WIN32
            PWSTR location = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads,0,nullptr,&location))) {
                downloads = location;
                CoTaskMemFree(location);
            }
#endif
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
    auto dirty = [&] { return ui->get_editing() && std::string_view(ui->get_draft()) != editor.original; };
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
        if (!available() || editor.truncated || !ui->get_editing() || editor.device != serial) return;
        job = editor;
        job.action = files::Save;
        job.argument = std::string(value);
        prompt(files::child(job.folder, job.names.front()));
    });
    ui->on_copy_item([&](bool first, int i) {
        auto &pane = first ? left : right;
        if (size_t(i) >= pane.visible.size()) return;
        pick(first, i, 3);
        command(first, files::Copy);
    });
    ui->on_show_result([&](int i) {
        if (job.action!=files::Results || size_t(i)>=job.details.size() || job.device!=serial) return;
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
        if (job.folder==job.destination) { status(18); return; }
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
        if (job.renamed.empty() || serial != job.device || std::string_view(ui->get_pending()).empty()) return;
        std::erase_if(job.names, [&](const auto &name) { return job.renamed.contains(name); });
        job.renamed.clear();
        ui->set_pending("");
        if (!job.names.empty()) execute();
    });
    ui->on_confirm([&](bool confirmed) {
        if (std::string_view(ui->get_pending()).empty()) return;
        if (job.action == files::Properties || job.action==files::Results || job.action==files::Digest) {
            ui->set_pending("");
            return;
        }
        if (!confirmed || serial != job.device) { ui->set_pending(""); return; }
        if (job.action==files::Pack || job.action==files::Unpack || job.action==files::Search) {
            job.argument=std::string(ui->get_filename());
            auto lower=folded(job.argument);
            job.search_contents=job.action==files::Search && ui->get_search_contents();
            bool valid=job.search_contents ? !job.argument.empty() && job.argument.size()<=4096 &&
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
            if (!prepare_upload(job.folder,paths)) status(16);
            return;
        }
        if (job.action == files::ChangeMode) {
            job.argument = std::string(ui->get_filename());
            if (!files::valid_mode(job.argument)) { status(12); return; }
        }
        if (job.action <= files::Rename) {
            job.argument = std::string(ui->get_filename());
            if (!files::valid_name(job.argument)) { status(6); return; }
            if (job.action != files::Rename) job.names = {job.argument};
        }
        ui->set_pending("");
        execute();
    });
    refresh();
#ifdef _WIN32
    slint::Timer attach;
    // The native window may be created after the first event-loop turn.
    attach.start(slint::TimerMode::Repeated, std::chrono::milliseconds(50), [&] {
        auto hwnd = ui->window().win32_hwnd();
        if (!hwnd) return;
        attach.stop();
        drop = std::make_unique<FileDrop>(hwnd, [&](int x, int y, std::vector<fs::path> paths) {
            float scale = ui->window().scale_factor();
            int pane = ui->invoke_pane_at(x / scale, y / scale);
            if (!available()) return;
            if (!pane || !prepare_upload(pane == 1 ? left.path : right.path,paths)) status(5);
        });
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
            auto describe=[](const PaneState &p,float offset) {
                std::vector<std::string> selected;
                for (size_t i=0;i<p.visible.size();++i) if (p.marks[i]) selected.emplace_back(p.visible[i].name);
                return Json{{"path",p.path},{"count",p.visible.size()},{"selected",selected},{"scroll",offset},{"busy",p.busy}};
            };
            return {{"active",active_left?"left":"right"},{"left",describe(left,ui->get_left_scroll())},
                    {"right",describe(right,ui->get_right_scroll())}};
        }
        if (tool=="ui_memory") return {{"memory",std::string(ui->get_memory())}};
        if (tool=="ui_history") return history[serial];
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
            for (auto &b:saved) if (b.device==serial)
                list.push_back({{"path",b.path},{"note",b.note},{"group",b.category}});
            return list;
        }
        if (!available() || ui->get_editing() || ui->get_link_busy()) throw std::runtime_error("UI busy");
        if (tool=="ui_bookmark_add" || tool=="ui_bookmark_remove") {
            SavedFolder b{serial,path,args.value("group",""),args.value("note","")};
            std::erase(saved,b);
            if (tool=="ui_bookmark_add") saved.push_back(b);
            modified=true;
            update_bookmarks();
            return "OK";
        }
        if (tool=="ui_bookmark_goto" || tool=="ui_navigate") {
            if (tool=="ui_bookmark_goto" && std::find(saved.begin(),saved.end(),SavedFolder{serial,path})==saved.end())
                throw std::runtime_error("Bookmark not found");
            ui->set_page(0);
            ui->invoke_edit_path(first,slint::SharedString(path));
            return "OK";
        }
        if (tool=="ui_set_active") { active_left=first; return panel; }
        if (tool=="ui_refresh") {
            cache.clear();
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
        if (argc > 4 && std::string_view(argv[4]) == "monet") { change_language(0); ui->set_monet(true); }
        timer.start(slint::TimerMode::Repeated, std::chrono::milliseconds(250), [&, attempts=0, gesture=0, pressed_at=0, navigation=false, editing=false]() mutable {
            if (++attempts < 60 && (ui->get_left_busy() || ui->get_right_busy() || attempts < 4)) return;
            if (fixture && gesture < 14) {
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
                    if (!ui->get_can_retry() || ui->get_completed()!=1 || ui->get_status()!=22) {
                        std::cerr<<"Batch stop failed, status "<<ui->get_status()<<" completed "<<ui->get_completed()<<'\n';
                        test_passed=false;
                    }
                    ui->invoke_command(true,41);
                    test_passed &= std::string_view(ui->get_pending())=="/fixture-source/second.test\n→ /fixture-target/second.test";
                    ui->invoke_confirm(false);
                    remaining={};
                    ui->set_can_retry(false);
                    status(0);
                    if (!test_passed) { timer.stop(); ui->hide(); }
                    return;
                }
            }
            if (navigation && !editing && attempts < 60) {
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
                    ui->invoke_pick(true, 0, 0);
                    ui->invoke_command(true, std::string_view(argv[3]) == "info" ? files::Inspect : files::ReadMode);
                    return;
                }
                if (ui->get_transferring() && attempts < 60) return;
            }
            if (argc > 3 && std::string_view(argv[3]) == "bookmarks") {
                ui->invoke_mark(true); ui->invoke_mark(false);
                ui->invoke_annotate(0,"Android","SD");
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
            if (argc > 3 && std::string_view(argv[3]) == "menu") {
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
                swipe(200, 30, 0, 760, 256);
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
                test_passed &= std::string(ui->get_pending()) == "/sdcard/Download\n/sdcard/notes.txt";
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
                ui->invoke_mark(true);
                ui->invoke_mark(false);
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
                for (int page : {1, 2, 3, 4, 0}) {
                    ui->set_page(page);
                    ui->invoke_change_language(page % 2);
                    ui->set_dark(page % 2);
                    test_passed &= ui->window().take_snapshot().has_value();
                    if (page == 3) {
                        auto width = window.size().width / window.scale_factor();
                        click(width - 60, 274);
                        if (ui->get_dark()) {
                            std::cerr << "Themed switch did not toggle\n";
                            test_passed = false;
                        }
                        click(width - 100, 200);
                        test_passed &= window.take_snapshot().has_value();
                        click(width - 95, 258);
                        if (ui->get_language() != 0) {
                            std::cerr << "Themed language menu did not select Chinese\n";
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
    if (discovery.valid()) discovery.wait();
    if (transfer.valid()) transfer.wait();
    if (left.worker.valid()) left.worker.wait();
    if (right.worker.valid()) right.worker.wait();
    if (fixture) {
        std::error_code cleanup;
        fs::remove_all(config.parent_path(),cleanup);
    }
    if (ui_test) return test_passed ? 0 : 1;
    std::error_code ec;
    fs::create_directories(config.parent_path(), ec);
    if (modified && !ec) {
        std::ofstream output(bookmarks);
        output << (imported?"#3\n":"#2\n");
        for (const auto &item : saved)
            output << std::quoted(item.device) << ' ' << std::quoted(item.path) << ' '
                   << std::quoted(item.category) << ' ' << std::quoted(item.note) << '\n';
        if (!output) std::cerr << "Cannot save bookmarks\n";
    }
    std::ofstream history_output(history_file);
    for (const auto &[id, paths] : history)
        for (const auto &path : paths) history_output << std::quoted(id) << ' ' << std::quoted(path) << '\n';
    save_settings();
}
