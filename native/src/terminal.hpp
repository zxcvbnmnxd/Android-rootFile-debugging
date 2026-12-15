#pragma once
#include "operations.hpp"
#include <thread>

namespace terminal {
// No local command interpreter parses the device name or the Android path.
// Keep the pause outside su: a completed command must not leave a root prompt.
inline std::vector<std::string> arguments(const files::Task &task, bool chinese) {
    const auto path = files::child(task.folder, task.names.at(0));
    std::string script = "cd " + adb::quote(task.folder) + " || exit 1\nf=" + adb::quote(path) +
        "\n[ -f \"$f\" ] && [ ! -L \"$f\" ] || exit 1\n";
    if (path.ends_with(".sh")) script += "exec /system/bin/sh \"$f\"";
    else script += R"check([ -x "$f" ] && [ "$(od -An -tx1 -N4 "$f" | tr -d '[:space:]')" = 7f454c46 ] || exit 126
exec "$f")check";
    auto cmd = (task.argument == "root" ? "su -c " : "/system/bin/sh -c ") + adb::quote(script);
    cmd += "\nrc=$?\n";
    cmd += chinese ? "printf '\\n退出码 %d，请按回车键关闭…' \"$rc\""
                   : "printf '\\nExit code %d. Press Enter to close…' \"$rc\"";
    cmd += "\nIFS= read -r answer\nexit \"$rc\"";
    return {"-s", task.device, "shell", "-tt", cmd};
}

#ifndef _WIN32
inline bool launch(std::vector<std::string> args) {
    std::vector<char *> argv;
    for (auto &arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid, argv.front(), nullptr, nullptr, argv.data(), environ)) return false;
    std::thread([pid] {
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }).detach();
    return true;
}
#endif

inline bool supported(const files::Task &task) {
    auto path = files::child(task.folder, task.names.at(0));
    if (path.ends_with(".sh")) return true;
    auto cmd = "f=" + adb::quote(path) + R"check(; [ -f "$f" ] && [ ! -L "$f" ] && [ -x "$f" ] &&
        [ "$(od -An -tx1 -N4 "$f" | tr -d '[:space:]')" = 7f454c46 ] && echo ELF)check";
    try { return adb::root(task.device, cmd).starts_with("ELF"); }
    catch (...) { return false; }
}

inline void open(const files::Task &task, bool chinese) {
    auto args = arguments(task, chinese);
#ifdef _WIN32
    auto [exe, command] = adb::windows_command(args);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    wchar_t title[] = L"Dny · Android";
    si.lpTitle = title;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi))
        throw std::runtime_error("cannot open ADB console");
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#elif defined(__APPLE__)
    // Terminal.app receives a single command string. Quote each argument in AppleScript.
    std::vector<std::string> launcher{"/usr/bin/osascript", "-e", R"apple(on run args
    set cmd to "adb"
    repeat with arg in args
        set cmd to cmd & " " & quoted form of (contents of arg)
    end repeat
    tell application "Terminal"
        activate
        do script cmd
    end tell
end run)apple", "--"};
    launcher.insert(launcher.end(), args.begin(), args.end());
    if (!launch(std::move(launcher))) throw std::runtime_error("cannot open Terminal.app");
#else
    for (std::vector<std::string> launcher : {
            std::vector<std::string>{"gnome-terminal", "--window", "--"},
            {"konsole", "-e"}, {"xfce4-terminal", "--window", "-x"},
            {"x-terminal-emulator", "-e"}, {"xterm", "-e"}}) {
        launcher.push_back("adb");
        launcher.insert(launcher.end(), args.begin(), args.end());
        if (launch(std::move(launcher))) return;
    }
    throw std::runtime_error("no terminal emulator found");
#endif
}
} // namespace terminal
