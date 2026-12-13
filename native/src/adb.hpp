#pragma once
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace adb {
// Pass arguments directly to adb. File names must never be interpreted by the host shell.
inline std::string run(std::vector<std::string> args) {
    std::string result;
    std::array<char, 8192> buf;
#ifdef _WIN32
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
    PROCESS_INFORMATION pi{};
    auto ok = CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); throw std::runtime_error("adb start"); }
    DWORD n;
    while (ReadFile(rd, buf.data(), DWORD(buf.size()), &n, nullptr) && n)
        result.append(buf.data(), n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD status = 1;
    GetExitCodeProcess(pi.hProcess, &status);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#else
    std::vector<char*> argv{const_cast<char*>("adb")};
    for (auto &arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    int fds[2];
    if (pipe(fds)) throw std::runtime_error("pipe");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, fds[0]);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    pid_t pid;
    int error = posix_spawnp(&pid, "adb", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (error) { close(fds[0]); throw std::runtime_error("adb start"); }
    for (;;) {
        auto n = read(fds[0], buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        result.append(buf.data(), n);
    }
    close(fds[0]);
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) throw std::runtime_error("waitpid");
#endif
    if (status) throw std::runtime_error("adb failed");
    return result;
}

inline std::string list(const std::string &serial, const std::string &path) {
    std::string quoted = "'";
    for (char c : path) {
        if (c == '\'') quoted += "'\\''";
        else quoted += c;
    }
    return run({"-s", serial, "shell", "-T", "ls -1Ap " + quoted + "'/"});
}
} // namespace adb
