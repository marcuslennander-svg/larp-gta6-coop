#include "util/log.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <mutex>

namespace coop::log {
namespace {

std::mutex g_mu;
FILE* g_file = nullptr;
LogLevel g_level = LogLevel::Info;
std::chrono::steady_clock::time_point g_start = std::chrono::steady_clock::now();

const char* tag(LogLevel l) {
    switch (l) {
        case LogLevel::Error: return "ERROR";
        case LogLevel::Warn: return "WARN ";
        case LogLevel::Info: return "INFO ";
        default: return "DEBUG";
    }
}

}  // namespace

std::string vformat(const char* fmt, va_list ap) {
    char stack[1024];
    va_list cp;
    va_copy(cp, ap);
    int n = std::vsnprintf(stack, sizeof stack, fmt, cp);
    va_end(cp);
    if (n < 0) return {};
    if (static_cast<size_t>(n) < sizeof stack) return std::string(stack, static_cast<size_t>(n));
    std::string big(static_cast<size_t>(n) + 1, '\0');
    std::vsnprintf(big.data(), big.size(), fmt, ap);
    big.resize(static_cast<size_t>(n));
    return big;
}

std::string format(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    auto s = vformat(fmt, ap);
    va_end(ap);
    return s;
}

void open(const std::filesystem::path& path, LogLevel level) {
    std::lock_guard lk(g_mu);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (g_file) std::fclose(g_file);
    g_file = _wfopen(path.c_str(), L"wb");
    g_level = level;
    g_start = std::chrono::steady_clock::now();
}

void set_level(LogLevel level) {
    std::lock_guard lk(g_mu);
    g_level = level;
}

void write(LogLevel lvl, const std::string& msg) {
    std::lock_guard lk(g_mu);
    if (static_cast<int>(lvl) > static_cast<int>(g_level)) return;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - g_start)
                  .count();
    char head[48];
    std::snprintf(head, sizeof head, "[%6lld.%03llds] [%s] ", static_cast<long long>(ms / 1000),
                  static_cast<long long>(ms % 1000), tag(lvl));
    if (g_file) {
        std::fputs(head, g_file);
        std::fwrite(msg.data(), 1, msg.size(), g_file);
        std::fputs("\r\n", g_file);
        std::fflush(g_file);
    }
    if (lvl <= LogLevel::Warn) {
        std::string d = "[gta6coop] " + msg;
        OutputDebugStringA(d.c_str());
    }
}

#define COOP_LOG_FN(name, level)          \
    void name(const char* fmt, ...) {     \
        va_list ap;                       \
        va_start(ap, fmt);                \
        auto s = vformat(fmt, ap);        \
        va_end(ap);                       \
        write(level, s);                  \
    }

COOP_LOG_FN(error, LogLevel::Error)
COOP_LOG_FN(warn, LogLevel::Warn)
COOP_LOG_FN(info, LogLevel::Info)
COOP_LOG_FN(debug, LogLevel::Debug)

}  // namespace coop::log
