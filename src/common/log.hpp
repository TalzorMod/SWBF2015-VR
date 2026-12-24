#pragma once

#include <filesystem>

namespace swbfvr::log {

void init(const std::filesystem::path& path);
void write(const char* fmt, ...);
void shutdown();

}  // namespace swbfvr::log
