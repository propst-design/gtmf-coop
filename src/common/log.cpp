#include "log.h"
#include <windows.h>
#include <cstdio>
#include <share.h>
#include <mutex>
#include <string>

namespace gtmf::log {

static std::mutex g_log_mtx;
static FILE* g_log_file = nullptr;

void init(const char* prefix, int slot) {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    if (g_log_file) return;

    char mod_path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, mod_path, MAX_PATH);
    std::string dir(mod_path);
    auto slash = dir.find_last_of("\\/");
    if (slash != std::string::npos) dir.resize(slash);

    std::string log_dir = dir + "\\gtmf_coop\\logs";
    CreateDirectoryA((dir + "\\gtmf_coop").c_str(), nullptr);
    CreateDirectoryA(log_dir.c_str(), nullptr);

    char filename[MAX_PATH] = {};
    snprintf(filename, sizeof(filename), "%s\\%s_slot%d_pid%lu.log",
             log_dir.c_str(), prefix, slot, GetCurrentProcessId());
    g_log_file = _fsopen(filename, "w", _SH_DENYNO);
    if (g_log_file) {
        setvbuf(g_log_file, nullptr, _IONBF, 0);
    }
}

void shutdown() {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    if (g_log_file) {
        fclose(g_log_file);
        g_log_file = nullptr;
    }
}

void write(const char* level, const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mtx);
    SYSTEMTIME st;
    GetLocalTime(&st);

    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[2200];
    snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] [%s] [T%lu] %s\n",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             level, GetCurrentThreadId(), msg);

    if (g_log_file) {
        fputs(line, g_log_file);
        fflush(g_log_file);
    }
    OutputDebugStringA(line);
}

} // namespace gtmf::log
