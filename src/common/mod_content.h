#pragma once
// Fingerprints of what each player's mods contain (unit-tested in tests/mod_content_test.cpp).
// Folder names and order alone miss two cases: different files under one addon name, and DLL mods.
#include "protocol.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace gtmf::content {

namespace fs = std::filesystem;

struct Item {
    std::string name;
    uint32_t    hash = 0;
    bool        dll = false;
};

struct CachedFile {
    uint64_t size = 0, mtime = 0, hash = 0;
};
using Cache = std::map<std::wstring, CachedFile>;

constexpr uint64_t kSeed = 0x9E3779B97F4A7C15ull;

inline uint64_t mix(uint64_t h, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    uint64_t tail = n;
    for (size_t i = 0; i < n; ++i) tail = (tail << 8) | p[i];
    h = (h ^ tail) * 0x100000001B3ull;
    return h ^ (h >> 32);
}

inline std::wstring lower(std::wstring s) {
    for (auto& c : s) c = c == L'/' ? L'\\' : static_cast<wchar_t>(towlower(c));
    return s;
}

inline std::string utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Unchanged files (same size and time) come from the cache. Returns false when cancelled.
inline bool hash_file(const fs::path& path, Cache& cache, const std::atomic<bool>& running, uint64_t& out) {
    out = 0;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    LARGE_INTEGER sz{};
    FILETIME ft{};
    GetFileSizeEx(h, &sz);
    GetFileTime(h, nullptr, nullptr, &ft);
    const uint64_t size = static_cast<uint64_t>(sz.QuadPart);
    const uint64_t mtime = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    auto it = cache.find(path.native());
    if (it != cache.end() && it->second.size == size && it->second.mtime == mtime) {
        out = it->second.hash;
        CloseHandle(h);
        return true;
    }
    std::vector<uint8_t> buf(1u << 20);
    uint64_t v = mix(kSeed, &size, sizeof(size));
    uint64_t total = 0;
    DWORD got = 0;
    bool alive = true, ok = true;
    while ((alive = running.load()) && (ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) != 0) && got > 0) {
        v = mix(v, buf.data(), got);
        total += got;
    }
    CloseHandle(h);
    if (!alive) return false;
    if (!ok || total != size) return true; // unreadable or being written: leave 0 and do not cache
    out = v;
    cache[path.native()] = {size, mtime, v};
    return true;
}

inline uint32_t fold(uint64_t h) {
    uint32_t v = static_cast<uint32_t>(h ^ (h >> 32));
    return v ? v : 1u;
}

// Files that cannot change a battle: notes, translations, and descriptors the game or installer may rewrite.
inline bool ignored_addon_file(const std::wstring& rel) {
    if (rel.rfind(L"loc_", 0) == 0) return true;
    if (rel.rfind(L"desc.", 0) == 0) return true;
    const std::wstring ext = fs::path(rel).extension().wstring();
    for (const wchar_t* e : {L".txt", L".md", L".json", L".log", L".url", L".pdf", L".rtf", L".bak", L".db"}) {
        if (ext == e) return true;
    }
    return false;
}

inline bool hash_addon(const fs::path& dir, Cache& cache, const std::atomic<bool>& running, uint32_t& out) {
    std::map<std::wstring, fs::path> files; // sorted, so both PCs hash in the same order
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        std::wstring rel = lower(it->path().lexically_relative(dir).wstring());
        if (!ignored_addon_file(rel)) files.emplace(std::move(rel), it->path());
    }
    uint64_t h = kSeed;
    for (const auto& [rel, path] : files) {
        uint64_t fh = 0;
        if (!hash_file(path, cache, running, fh)) return false;
        h = mix(h, rel.data(), rel.size() * sizeof(wchar_t));
        h = mix(h, &fh, sizeof(fh));
    }
    out = fold(h);
    return true;
}

// DLL mods the game will load. The co-op mod itself is covered by PROTOCOL_VERSION, and dbghelp.dll is
// only a loader: the plugins behind it are listed instead.
inline std::vector<std::pair<std::string, fs::path>> find_dll_mods(const fs::path& game) {
    std::vector<std::pair<std::string, fs::path>> out;
    std::error_code ec;
    for (const wchar_t* n : {L"winmm.dll", L"version.dll", L"winhttp.dll", L"wininet.dll", L"dsound.dll",
                             L"xinput1_3.dll", L"xinput1_4.dll", L"xinput9_1_0.dll"}) {
        if (fs::is_regular_file(game / n, ec)) out.emplace_back(utf8(n), game / n);
    }
    if (fs::is_regular_file(game / L"dbghelp.dll", ec)) {
        auto scan = [&](const fs::path& dir) {
            std::error_code dec;
            for (fs::directory_iterator it(dir, dec), end; !dec && it != end; it.increment(dec)) {
                const std::wstring name = lower(it->path().filename().wstring());
                const std::wstring ext = fs::path(name).extension().wstring();
                std::error_code fec;
                if ((ext != L".dll" && ext != L".asi") || !it->is_regular_file(fec)) continue;
                if (name == L"gtmf_tactical_qol.dll") continue; // display only; fine on one PC
                out.emplace_back(utf8(name), it->path());
            }
        };
        const fs::path plugins = game / L"gtmf_plugins";
        scan(plugins);
        for (fs::directory_iterator it(plugins, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fec;
            if (it->is_directory(fec)) scan(it->path());
        }
        scan(game / L"modkit" / L"mods");
    }
    std::sort(out.begin(), out.end());
    return out;
}

// addons: folder names under data\addons, in load order. Returns false when cancelled.
inline bool collect(const fs::path& game, const std::vector<std::string>& addons, Cache& cache,
                    const std::atomic<bool>& running, std::vector<Item>& out) {
    out.clear();
    for (const auto& a : addons) {
        Item it{a, 0, false};
        if (!hash_addon(game / L"data" / L"addons" / fs::path(a), cache, running, it.hash)) return false;
        out.push_back(std::move(it));
    }
    for (const auto& [name, path] : find_dll_mods(game)) {
        uint64_t h = 0;
        if (!hash_file(path, cache, running, h)) return false;
        out.push_back({name, fold(h), true});
    }
    return true;
}

inline void to_wire(const std::vector<Item>& items, proto::ModContentPayload& w) {
    memset(&w, 0, sizeof(w));
    w.ready = 1;
    uint64_t h = kSeed;
    for (const auto& it : items) {
        h = mix(h, it.name.data(), it.name.size());
        h = mix(h, &it.hash, sizeof(it.hash));
        if (w.count >= proto::MAX_MOD_PRINTS) continue; // still part of the total
        auto& p = w.items[w.count++];
        strncpy_s(p.name, it.name.c_str(), _TRUNCATE);
        p.dll = it.dll ? 1 : 0;
        p.hash = it.hash;
    }
    w.total = fold(h);
}

// One line for the PRE-BATTLE tab. Empty when the contents match.
inline std::string describe_diff(const proto::ModContentPayload& host, const proto::ModContentPayload& client) {
    if (!host.ready || !client.ready || host.total == client.total) return {};
    auto name = [](const proto::ModPrint& p) { return std::string(p.name, strnlen(p.name, sizeof(p.name))); };
    auto count = [](const proto::ModContentPayload& w) { return (std::min)(static_cast<size_t>(w.count), proto::MAX_MOD_PRINTS); };
    auto find = [&](const proto::ModContentPayload& w, const proto::ModPrint& p) -> const proto::ModPrint* {
        for (size_t i = 0; i < count(w); ++i) {
            if (w.items[i].dll == p.dll && name(w.items[i]) == name(p)) return &w.items[i];
        }
        return nullptr;
    };
    std::string different, host_only, client_only;
    auto add = [](std::string& s, const std::string& n) { s += (s.empty() ? "" : ", ") + n; };
    for (size_t i = 0; i < count(host); ++i) {
        const auto* c = find(client, host.items[i]);
        if (!c) add(host_only, name(host.items[i]));
        else if (c->hash != host.items[i].hash) add(different, name(host.items[i]));
    }
    for (size_t i = 0; i < count(client); ++i) {
        if (!find(host, client.items[i])) add(client_only, name(client.items[i]));
    }
    std::string out;
    auto part = [&](const char* label, const std::string& names) {
        if (!names.empty()) out += (out.empty() ? "" : " | ") + std::string(label) + names;
    };
    part("DIFFERENT FILES: ", different);
    part("HOST ONLY: ", host_only);
    part("CLIENT ONLY: ", client_only);
    return out.empty() ? "SAME MODS IN A DIFFERENT ORDER, OR TOO MANY MODS TO LIST" : out;
}

} // namespace gtmf::content
