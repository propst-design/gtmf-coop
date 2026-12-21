#pragma once
#include <cstdarg>

namespace gtmf::log {

void init(const char* prefix, int slot);
void shutdown();
void write(const char* level, const char* fmt, ...);

#define LOG_INFO(fmt, ...)  ::gtmf::log::write("INFO ", fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)  ::gtmf::log::write("WARN ", fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) ::gtmf::log::write("ERROR", fmt, ##__VA_ARGS__)
#define LOG_DEBUG(fmt, ...) ::gtmf::log::write("DEBUG", fmt, ##__VA_ARGS__)

} // namespace gtmf::log
