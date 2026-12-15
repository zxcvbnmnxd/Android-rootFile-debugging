#pragma once
#include <filesystem>
#include <functional>
#include <vector>
#include <string>

namespace desktop {
using Paths=std::vector<std::filesystem::path>;
using Receiver=std::function<void(Paths)>;
bool show(const std::string &title, const std::string &message, const Paths &files, Receiver receive);
void capture_drag();
bool start_drag(const Paths &files);
void pump();
void close();
}
