#pragma once
// Thread-safe log file: logs\coop-mod.log, same line format as the Rust mod
// ("[   12.345s] [INFO ] message") so the existing research scripts can read it.
#include <cstdarg>
#include <filesystem>
#include <string>

#include "proto/config.h"

namespace coop::log {

void open(const std::filesystem::path& path, LogLevel level);
void set_level(LogLevel level);
void write(LogLevel lvl, const std::string& msg);

void error(const char* fmt, ...);
void warn(const char* fmt, ...);
void info(const char* fmt, ...);
void debug(const char* fmt, ...);

std::string format(const char* fmt, ...);
std::string vformat(const char* fmt, va_list ap);

}  // namespace coop::log
