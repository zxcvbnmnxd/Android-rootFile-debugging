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

inline std::vector<std::string> tool_arguments(const std::string &device,int tool,bool chinese) {
    if(device.empty())throw std::invalid_argument("device unavailable");
    std::vector<std::string> args={"-s",device,"shell","-tt"};
    if(tool==1)return args; // Normal interactive adb shell; no automatic elevation.
    std::string script;
    switch(tool){
    case 2: script=R"sh(
while :; do
    printf '\033[2J\033[H'
    echo 'Dny | Monitor   (Ctrl+C to stop)'
    top -b -n 1 -m 8
    echo 'Memory'; head -3 /proc/meminfo
    echo 'GPU'; for f in /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage /sys/class/kgsl/kgsl-3d0/devfreq/cur_freq /sys/class/devfreq/*gpu*/cur_freq /sys/kernel/ged/hal/gpu_utilization; do
        if [ -r "$f" ];then echo "$f  $(cat "$f")";fi
    done
    dumpsys battery | grep temperature
    for d in /sys/class/thermal/thermal_zone*;do
        if [ -r "$d/temp" ];then echo "$(cat "$d/type")   $(cat "$d/temp")";fi
    done | head -8
    sleep 2
done)sh";break;
    case 3: script=R"sh(
df -h /data /sdcard
while :; do
    printf '\nScan storage: 1 /sdcard   2 /data   Enter to finish > '
    IFS= read -r choice || break
    case "$choice" in 1) dir=/sdcard;; 2) dir=/data;; *)break;; esac
    echo "Scanning $dir ..."
    (cd "$dir" && du -kx -d 1 . 2>/dev/null | sort -nr | head -51 | awk '{printf "%9.1f MiB  ",$1/1024; $1=""; print}')
done)sh";break;
    case 5: script="id; getprop ro.product.model; getprop ro.build.version.release; echo TCP; getprop service.adb.tcp.port; ip -4 addr; ip route";break;
    case 12: script="exec logcat -v threadtime -v color -T 500";break;
    case 14: script="ip addr show; ip route show; if command -v ss >/dev/null; then ss -lntu; fi";break;
    case 15: script="df -h; cat /proc/partitions";break;
    default: throw std::invalid_argument("unknown tool");
    }
    auto command="su -c "+adb::quote(script);
    if(tool!=3)command+=chinese?"\nprintf '\\n按回车键关闭…'; IFS= read -r answer":"\nprintf '\\nPress Enter to close...'; IFS= read -r answer";
    args.push_back(command);
    return args;
}
inline void console(std::vector<std::string> args) {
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
            {"konsole", "-e"},
            // The existing Xfce terminal server uses its own PATH, which may
            // not include the platform-tools directory supplied by Dny's launcher.
            {"xfce4-terminal", "--disable-server", "--window", "-x"},
            {"x-terminal-emulator", "-e"}, {"xterm", "-e"}}) {
        launcher.push_back("adb");
        launcher.insert(launcher.end(), args.begin(), args.end());
        if (launch(std::move(launcher))) return;
    }
    throw std::runtime_error("no terminal emulator found");
#endif
}
inline void open(const files::Task &task,bool chinese){
    console(arguments(task,chinese));
}
} // namespace terminal
