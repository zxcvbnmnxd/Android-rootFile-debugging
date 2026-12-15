// Opt-in integration test. Only creates and removes its own temporary entries.
#include "terminal.hpp"
#include "file_tools.hpp"
#include "phone_status.hpp"
#include <iostream>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    using namespace files;
    std::string id = argv[1];
    auto dir = adb::run({"-s", id, "shell", "-T", "mktemp -d /data/local/tmp/dny.XXXXXXXX"});
    while (!dir.empty() && (dir.back() == '\n' || dir.back() == '\r')) dir.pop_back();
    if (dir.size() != 28 || !dir.starts_with("/data/local/tmp/dny.") ||
        dir.substr(20).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != dir.npos)
        return 3;
    try {
        const std::string file = "hello '中文.txt";
        Task task{NewFolder, id, dir, dir};
        execute(task, "sub");
        task.action = NewFile;
        execute(task, file);
        auto reject = [&](const std::string &name) {
            try { execute(task, name); }
            catch (const std::exception &) { return; }
            throw std::runtime_error("expected refusal");
        };
        reject(file);
        task.action = Save;
        task.argument = "Dny 你好\n第二行\n";
        execute(task, file);
        auto actual = read(id, child(dir, file));
        if (actual != task.argument) {
            std::cerr << "expected " << task.argument.size() << " got " << actual.size() << " [" << actual << "]\n";
            throw std::runtime_error("round trip");
        }
        Task find{Search,id,dir};
        find.argument="第二行";
        find.search_contents=true;
        auto matches=files::search(find);
        if (matches.size()!=1 || matches.front()!=child(dir,file)) throw std::runtime_error("content search");
        find.search_contents=false;
        find.argument="*.txt";
        if (files::search(find)!=matches) throw std::runtime_error("filename search");
        reject(file); // stale editor
        task.action = Rename;
        task.argument = "renamed";
        execute(task, file);
        task.destination = child(dir, "sub");
        task.action = Copy;
        transfer(task, "renamed", [](int,double,double) {});
        reject("renamed");
        task.action = Delete;
        execute(task, "renamed");
        task.folder = child(dir, "sub");
        task.destination = dir;
        task.action = Move;
        transfer(task, "renamed", [](int,double,double) {});
        task.folder = dir;
        auto folder = inspect(id, child(dir, "sub"), true);
        if (folder[1] == "—" || folder[0] != "directory") throw std::runtime_error("directory info");
        task.action = Rename;
        task.argument = "hello 'test.sh";
        execute(task, "renamed");
        const std::string script = task.argument;
        auto path = child(dir, script);
        task.action = Save;
        task.original = actual;
        const std::string contents = "read -r value\nprintf 'dny-check:%s\\n' \"$value\"\nexit 7\n";
        task.argument = contents;
        execute(task, script);
        task.action = ChangeMode;
        task.argument = "888";
        reject(script);
        task.argument = "755";
        execute(task, script);
        auto info = inspect(id, path, true);
        if (info[7] != "755" || info[1] != std::to_string(contents.size()) + " B")
            throw std::runtime_error("file info");
        for (auto mode : {"shell", "root"}) {
            task.argument = mode;
            task.names = {script};
            auto args = terminal::arguments(task, false);
            // Simulate two lines of keyboard input: one for the script and one to dismiss.
            args.back() = "printf 'interactive\\n\\n' | /system/bin/sh -c " + adb::quote(args.back())
                          + "; test $? = 7";
            auto output = adb::run(args);
            if (output.find("dny-check:interactive") == output.npos ||
                output.find("Exit code 7") == output.npos)
                throw std::runtime_error("script execution");
        }
        task.names = {script};
        if (!terminal::supported(task)) throw std::runtime_error("shell not supported");
        task.folder="/system/bin"; task.names={"toybox"};
        if (!terminal::supported(task)) throw std::runtime_error("ELF not detected");
        task.folder = dir;
        task.action = Delete;
        execute(task, script);
        auto local = temporary_folder(fs::temp_directory_path());
        auto upload = local / "input";
        fs::create_directory(upload);
        const std::string text(limit+22, 'x');
        const std::string binary("a\0b\n\r\n",6);
        std::ofstream(upload/"large.txt",std::ios::binary) << text;
        std::ofstream(upload/"binary.bin",std::ios::binary) << binary;
        auto bytes = upload.u8string();
        task.action = Upload;
        task.argument.assign(reinterpret_cast<const char *>(bytes.data()),bytes.size());
        transfer(task,"tree",[](int,double,double){});
        task.folder = child(dir,"tree");
        task.names = {"large.txt"};
        if (terminal::supported(task)) throw std::runtime_error("non-ELF allowed");
        if (read(id,child(task.folder,"large.txt"),&task).size()!=limit || !task.truncated)
            throw std::runtime_error("preview");
        task.folder = dir;
        task.action = Download;
        auto target = local.u8string();
        task.destination.assign(reinterpret_cast<const char *>(target.data()),target.size());
        download(task,"tree");
        auto check = [&](const char *name,const std::string &expected) {
            std::ifstream stream(local/"tree"/name,std::ios::binary);
            std::string value((std::istreambuf_iterator<char>(stream)),{});
            if (value!=expected) throw std::runtime_error("download mismatch");
        };
        check("large.txt",text);
        check("binary.bin",binary);
        fs::remove_all(local);
        task.action = Delete;
        execute(task,"tree");
        if (phone_status::memory(id).find("/data")==std::string::npos) throw std::runtime_error("no memory info");
        adb::root(id, "rmdir " + adb::quote(child(dir, "sub")) + " " + adb::quote(dir));
        std::cout << "File operations passed; temporary directory removed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << " in " << dir << '\n';
        return 1;
    }
}
