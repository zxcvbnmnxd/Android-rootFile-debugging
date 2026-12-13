#include "app.h"
#include "adb.hpp"
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <future>
#include <atomic>
#include <cstdlib>
#include <fstream>

namespace fs = std::filesystem;
using Rows = std::vector<Entry>;

std::string utf8(const fs::path &path) {
    auto bytes = path.u8string();
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

struct Listing {
    Rows rows;
    std::vector<slint::SharedString> devices;
    int selected = -1;
    bool failed = false;
};

Rows parse_listing(const std::string &output) {
    Rows rows;
    std::istringstream entries(output);
    std::string line;
    while (std::getline(entries, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        bool folder = line.back() == '/';
        if (folder) line.pop_back();
        if (line.empty() || line == "." || line == "..") continue;
        rows.push_back(Entry{.name=slint::SharedString(line), .folder=folder, .size=""});
    }
    return rows;
}

Listing scan(bool phone, std::string path, std::string serial) {
    Listing out;
    try {
        if (phone) {
            std::istringstream devices(adb::run({"devices"}));
            std::string line;
            while (std::getline(devices, line)) {
                std::istringstream row(line);
                std::string id, state;
                if (row >> id >> state && state == "device") {
                    if (id == serial) out.selected = int(out.devices.size());
                    out.devices.emplace_back(id);
                }
            }
            if (out.devices.empty()) throw std::runtime_error("No device");
            if (serial.empty()) { out.selected = 0; serial = std::string(out.devices.front()); }
            if (out.selected < 0) throw std::runtime_error("Device offline");
            out.rows = parse_listing(adb::list(serial, path));
        } else {
            for (const auto &item : fs::directory_iterator(fs::u8path(path))) {
                std::error_code ec;
                bool folder = item.is_directory(ec);
                std::string size;
                if (!folder && item.is_regular_file(ec)) {
                    auto bytes = item.file_size(ec);
                    if (!ec) size = std::to_string(bytes / 1024 + (bytes % 1024 != 0)) + " KiB";
                }
                out.rows.push_back(Entry{.name=slint::SharedString(utf8(item.path().filename())), .folder=folder, .size=slint::SharedString(size)});
            }
        }
        std::sort(out.rows.begin(), out.rows.end(), [](const Entry &a, const Entry &b) {
            if (a.folder != b.folder) return a.folder;
            return std::string_view(a.name) < std::string_view(b.name);
        });
    } catch (const std::exception &e) {
        out.failed = true;
        out.rows.clear();
        std::cerr << e.what() << '\n';
    }
    return out;
}

struct PaneState {
    std::string path;
    Rows rows;
    unsigned generation = 0;
    std::future<void> worker;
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

int main(int argc, char **argv) {
    auto ui = App::create();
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
            if (std::string_view(ui->get_heading()) != (lang ? "This computer" : "本机")) return 1;
        }
        auto rows = parse_listing("中文目录/\r\nnotes.txt\r\nMusic/\n");
        if (rows.size() != 3 || !rows[0].folder || rows[1].folder || !rows[2].folder
            || std::string_view(rows[0].name) != "中文目录") return 2;
        auto local = scan(false, utf8(fs::current_path()), "");
        return local.failed || local.rows.empty();
    }
    const bool ui_test = argc > 1 && std::string_view(argv[1]) == "--ui-test";
    const auto config = settings_file();
    std::string language;
    bool dark = false;
    if (!ui_test && std::ifstream(config) >> language >> dark) {
        change_language(language == "en" ? 1 : 0);
        ui->set_dark(dark);
    }
    PaneState local{utf8(user_home())}, phone{"/sdcard"};
    std::vector<slint::SharedString> devices;
    std::string serial;
    auto closing = std::make_shared<std::atomic_bool>(false);
    auto browse = [&](bool remote, int index) {
        auto &pane = remote ? phone : local;
        if (index == -1) {
            if (remote) {
                if (pane.path != "/sdcard") pane.path.resize(pane.path.rfind('/'));
            } else pane.path = utf8(fs::u8path(pane.path).parent_path());
        } else if (index >= 0) {
            if (size_t(index) >= pane.rows.size() || !pane.rows[index].folder) return;
            std::string name(pane.rows[index].name);
            if (name == "." || name == ".." || name.find('/') != std::string::npos) return;
            if (remote) pane.path += "/" + name;
            else pane.path = utf8(fs::u8path(pane.path) / fs::u8path(name));
        }
        if (remote) {
            ui->set_phone_path(slint::SharedString(pane.path));
            ui->set_phone_busy(true);
        } else {
            ui->set_local_path(slint::SharedString(pane.path));
            ui->set_local_busy(true);
        }
        auto generation = ++pane.generation;
        pane.worker = std::async(std::launch::async, [&, remote, generation, path=pane.path, id=serial, closing] {
            auto data = scan(remote, path, id);
            if (closing->load()) return;
            slint::invoke_from_event_loop([&, remote, generation, closing, result=std::move(data)]() mutable {
                if (closing->load()) return;
                auto &state = remote ? phone : local;
                if (generation != state.generation) return;
                state.rows = std::move(result.rows);
                auto model = std::make_shared<slint::VectorModel<Entry>>(state.rows);
                if (remote) {
                    devices = std::move(result.devices);
                    if (serial.empty() && !devices.empty()) serial = std::string(devices.front());
                    ui->set_devices(std::make_shared<slint::VectorModel<slint::SharedString>>(devices));
                    ui->set_device_index(result.selected);
                    ui->set_phone_rows(model);
                    ui->set_phone_failed(result.failed);
                    ui->set_phone_busy(false);
                } else {
                    ui->set_local_rows(model);
                    ui->set_local_failed(result.failed);
                    ui->set_local_busy(false);
                }
            });
        });
    };
    ui->on_browse(browse);
    ui->on_choose_device([&](int i) {
        if (i < 0 || size_t(i) >= devices.size()) return;
        serial = std::string(devices[i]);
        phone.path = "/sdcard";
        browse(true, -2);
    });
    browse(false, -2);
    browse(true, -2);
    bool test_passed = false;
    slint::Timer timer;
    if (ui_test) {
        timer.start(slint::TimerMode::SingleShot, std::chrono::milliseconds(1800), [&] {
            auto pixels = ui->window().take_snapshot();
            std::cout << "Android entries: " << phone.rows.size()
                      << ", local entries: " << local.rows.size() << std::endl;
            test_passed = pixels.has_value() && !ui->get_phone_failed()
                         && !ui->get_local_failed() && !ui->get_phone_busy() && !ui->get_local_busy();
            if (std::getenv("DNY_EXPECT_FIXTURE")) {
                test_passed = test_passed && serial == "ci-phone" && phone.rows.size() == 3
                              && phone.rows[0].folder && !phone.rows[2].folder && !local.rows.empty();
            }
            if (pixels && argc > 2) {
                std::ofstream ppm(argv[2], std::ios::binary);
                ppm << "P6\n" << pixels->width() << " " << pixels->height() << "\n255\n";
                for (auto px : *pixels) ppm.put(px.r).put(px.g).put(px.b);
            }
            ui->hide();
        });
    }
    ui->run();
    closing->store(true);
    if (phone.worker.valid()) phone.worker.wait();
    if (local.worker.valid()) local.worker.wait();
    if (ui_test) return test_passed ? 0 : 1;
    std::error_code ec;
    fs::create_directories(config.parent_path(), ec);
    if (ec || !(std::ofstream(config) << (ui->get_language() == 1 ? "en" : "zh_CN")
                                      << ' ' << ui->get_dark()))
        std::cerr << "Cannot save preferences\n";
}
