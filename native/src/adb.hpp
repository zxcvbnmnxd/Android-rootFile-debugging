#pragma once
#include <array>
#include <atomic>
#include <algorithm>
#include <ostream>
#include <memory>
#include <functional>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
#include <chrono>
#include <thread>
#include <condition_variable>
#include <mutex>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace adb {
// Bound short connection probes without applying a transfer deadline to large files.
class Deadline {
    std::mutex mutex;
    std::condition_variable signal;
    bool done=false;
    std::thread watcher;
public:
    Deadline(int seconds, std::function<void()> cancel,const std::atomic_bool *stop=nullptr) {
        if (seconds>0) watcher=std::thread([this,seconds,cancel,stop] {
            std::unique_lock lock(mutex);
            const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);
            while (!done) {
                auto now=std::chrono::steady_clock::now();
                if (now>=end || (stop && stop->load())) { cancel(); break; }
                signal.wait_until(lock,stop?std::min(end,now+std::chrono::milliseconds(100)):end);
            }
        });
    }
    void finish() {
        if (!watcher.joinable()) return;
        { std::lock_guard lock(mutex); done=true; }
        signal.notify_one();
        watcher.join();
    }
    ~Deadline() { finish(); }
};
#ifdef _WIN32
inline std::pair<std::wstring, std::wstring> windows_command(const std::vector<std::string> &args) {
    wchar_t exe[32768];
    auto len = SearchPathW(nullptr, L"adb.exe", nullptr, 32768, exe, nullptr);
    if (!len || len >= 32768) throw std::runtime_error("adb not found");
    std::wstring cmd = L"adb.exe";
    for (const auto &arg : args) {
        auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, arg.c_str(), -1, nullptr, 0);
        if (!count) throw std::runtime_error("invalid UTF-8");
        std::wstring wide(count, 0);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, arg.c_str(), -1, wide.data(), count);
        wide.pop_back();
        cmd += L" \"";
        size_t slashes = 0;
        for (auto ch : wide) {
            if (ch == L'\\') { ++slashes; continue; }
            cmd.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
            slashes = 0;
            cmd += ch;
        }
        cmd.append(2 * slashes, L'\\');
        cmd += L'"';
    }
    return {exe, std::move(cmd)};
}
#endif

// Pass arguments directly to adb. File names must never be interpreted by the host shell.
inline std::string run(std::vector<std::string> args, const std::string *input = nullptr, std::ostream *sink = nullptr,
                       int timeout_seconds=0, const std::function<void(size_t)> &on_chunk={},
                       const std::atomic_bool *stop=nullptr) {
    std::string result;
    std::array<char, 8192> buf;
    auto consume=[&](size_t n) {
        if (sink) sink->write(buf.data(),n);
        else result.append(buf.data(),n);
        if (on_chunk) on_chunk(n);
    };
#ifdef _WIN32
    auto [exe, cmd] = windows_command(args);
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) throw std::runtime_error("pipe");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE stream = INVALID_HANDLE_VALUE;
    if (input) {
        wchar_t dir[MAX_PATH + 1]{};
        auto n = GetTempPathW(MAX_PATH, dir);
        if (n && n < MAX_PATH) {
            auto file = std::wstring(dir) + L"dny-" + std::to_wstring(GetCurrentProcessId())
                        + L"-" + std::to_wstring(GetTickCount64()) + L".tmp";
            stream = CreateFileW(file.c_str(), GENERIC_WRITE | GENERIC_READ, 0, &sa, CREATE_NEW,
                                 FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        }
        DWORD bytes = 0;
        if (stream == INVALID_HANDLE_VALUE ||
            !WriteFile(stream, input->data(), DWORD(input->size()), &bytes, nullptr) ||
            bytes != input->size() || SetFilePointer(stream, 0, nullptr, FILE_BEGIN) != 0) {
            if (stream != INVALID_HANDLE_VALUE) CloseHandle(stream);
            CloseHandle(rd);
            CloseHandle(wr);
            throw std::runtime_error("temporary input");
        }
        si.hStdInput = stream;
    }
    PROCESS_INFORMATION pi{};
    auto ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &si, &pi);
    if (stream != INVALID_HANDLE_VALUE) CloseHandle(stream);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); throw std::runtime_error("adb start"); }
    Deadline deadline(timeout_seconds,[handle=pi.hProcess] { TerminateProcess(handle,124); },stop);
    DWORD n;
    while (ReadFile(rd, buf.data(), DWORD(buf.size()), &n, nullptr) && n)
        consume(n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    deadline.finish();
    DWORD status = 1;
    GetExitCodeProcess(pi.hProcess, &status);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#else
    std::vector<char*> argv{const_cast<char*>("adb")};
    for (auto &arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    std::unique_ptr<FILE, decltype(&fclose)> stream(input ? std::tmpfile() : nullptr, fclose);
    if (input) {
        if (!stream || fwrite(input->data(), 1, input->size(), stream.get()) != input->size()
            || fseek(stream.get(), 0, SEEK_SET)) throw std::runtime_error("temporary input");
    }
    int fds[2];
    if (pipe(fds)) throw std::runtime_error("pipe");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (stream) posix_spawn_file_actions_adddup2(&actions, fileno(stream.get()), STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    pid_t pid;
    int error = posix_spawnp(&pid, "adb", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (error) { close(fds[0]); throw std::runtime_error("adb start"); }
    Deadline deadline(timeout_seconds,[pid] { kill(pid,SIGKILL); },stop);
    for (;;) {
        auto n = read(fds[0], buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        consume(n);
    }
    close(fds[0]);
    deadline.finish();
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) throw std::runtime_error("waitpid");
#endif
    if (status) throw std::runtime_error("adb failed");
    return result;
}

inline std::string quote(const std::string &path) {
    std::string quoted = "'";
    for (char c : path) {
        if (!c) throw std::runtime_error("invalid path");
        quoted += c == '\'' ? "'\\''" : std::string(1, c);
    }
    return quoted + "'";
}

// Some su implementations allocate a PTY when stdout is a terminal, even
// under adb exec-out. Pipe on the Android side so ONLCR never touches the bytes.
// Callers require an end marker because exec-out does not report exit status.
inline std::string binary_output(const std::string &command) {
    return "su -c "+quote(command)+" | cat";
}

inline std::string root(const std::string &serial, const std::string &command) {
    return run({"-s", serial, "shell", "-T", "su -c " + quote(command)});
}

// Android may spawn /system/bin/printf on every invocation. Send a whole
// batch of NUL-delimited names, an empty sentinel, and a single stat block.
// ././ identifies directories without dereferencing symlinks for stat.
inline std::string listing_script(const std::string &path) {
    return "cd "+quote(path)+R"sh( && [ -r . ] || exit 1
export LC_ALL=C
batch() {
    info=$(stat -c '%s|%y|%A' "$@" 2>/dev/null) || info=
    printf '%s\000' DNY4 "$@" '' "$info"
}
set --
for f in ./.[!.]* ./..?* ./*; do
    [ -e "$f" ] || [ -L "$f" ] || continue
    if [ -d "$f" ]; then f="./$f"; fi
    set -- "$@" "$f"
    if [ "$#" -ge 256 ]; then batch "$@" || exit 1; set --; fi
done
if [ "$#" -gt 0 ]; then batch "$@"; fi)sh";
}
inline std::string detailed_list(const std::string &serial,const std::string &path) {
    return root(serial,listing_script(path));
}

inline std::string list(const std::string &serial, const std::string &path) {
    // NUL records keep filenames containing line breaks intact. Follow directory links for browsing.
    return root(serial, "cd " + quote(path) + R"( && [ -r . ] || exit 1
if find . -maxdepth 0 -printf '' >/dev/null 2>&1; then
    exec find -L . -maxdepth 1 -mindepth 1 -type d -printf '%f/\000' -o -printf '%f\000'
fi
for f in .[!.]* ..?* *; do
    [ -e "$f" ] || [ -L "$f" ] || continue
    if [ -d "$f" ]; then printf '%s/\000' "$f"; else printf '%s\000' "$f"; fi
done)");
}

inline void copy(const std::string &serial, const std::string &source,
                 const std::string &folder, const std::string &name) {
    if (name.empty() || name == "." || name == ".." || name.find('/') != std::string::npos)
        throw std::runtime_error("invalid name");
    root(serial, "src=" + quote(source) + "\ndir=" + quote(folder) + "\nname=" + quote(name) + R"(
[ -d "$dir" ] && [ ! -L "$src" ] && { [ -f "$src" ] || [ -d "$src" ]; } || exit 1
dst="$dir/$name"
[ ! -e "$dst" ] && [ ! -L "$dst" ] || exit 1
if [ -d "$src" ]; then
    a=$(realpath "$src") && b=$(realpath "$dir") || exit 1
    case "$b/" in "$a/"*) exit 1;; esac
fi
cp -RnP "$src" "$dst")");
}

inline void upload(const std::string &serial, const std::string &file,
                   const std::string &folder, const std::string &name,
                   const std::function<void(const std::string &)> &staging,
                   const std::function<void(const std::string &)> &commit = {}) {
    auto tmp = run({"-s", serial, "shell", "-T", "mktemp -d /data/local/tmp/dny.XXXXXXXX"});
    while (!tmp.empty() && (tmp.back() == '\r' || tmp.back() == '\n')) tmp.pop_back();
    if (tmp.size() != 28 || !tmp.starts_with("/data/local/tmp/dny.") || tmp.substr(20).find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos)
        throw std::runtime_error("invalid staging path");
    auto cleanup = [&] { run({"-s", serial, "shell", "-T", "rm -rf " + quote(tmp)}); };
    try {
        auto payload = tmp + "/item";
        staging(payload);
        run({"-s", serial, "push", file, payload});
        if (commit) commit(payload);
        else copy(serial, payload, folder, name);
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
}
} // namespace adb
