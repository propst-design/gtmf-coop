#pragma once
#include "protocol.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

namespace gtmf::azcf {

// Exact GRAVITECH3 AZCF (v6.00) Type-1 KV block reader & in-place value patcher.
//
// Verified binary layout (see docs/HANDBOOK.md Section 5.2 & tiger2_mod/tools/azcf.py):
//   Header (0x40 bytes):
//     +0x00: char magic[4] ("AZCF")
//     +0x04: uint32_t nblocks
//     +0x08: uint32_t blk_off (0x40)
//   Block header (0x80 bytes each, starting at blk_off):
//     +0x00: char name[32] (NUL-terminated block name, e.g. "i_aicolonel:aicolonel")
//     +0x20: uint32_t btype (0=container, 1=KV 64B records, 2=table)
//     +0x24: uint32_t ncols
//     +0x28: uint32_t nrows
//     +0x2C: uint32_t fmt_off
//     +0x30: uint32_t rec_off
//   Type-1 KV record (64 bytes each, starting at rec_off + r * 64):
//     +0x00..0x1F: 32-byte value cell (scalar u32/i32/b/f at +0x00, ctype at +0x10)
//                  ctype: 0='f', 1='v', 2='s', 3='i', 4='u', 5='b', 6='a'
//     +0x20..0x3F: char key[32] (NUL-terminated key name)
//
// CRITICAL: The value cell is BEFORE the key name (record + 0), NOT after (record + 64)!
// Plain-C, zero-allocation, SEH-safe so it can be called directly inside __try/__except.

inline bool is_scalar_ctype(uint32_t ctype) {
    return ctype == 0u || ctype == 3u || ctype == 4u || ctype == 5u; // f, i, u, b
}

inline int match_sim_opt_index(const char* blk_name, const char* key_name) {
    if (!blk_name || !key_name) return -1;
    for (size_t k = 0; k < proto::SIM_OPT_COUNT; ++k) {
        if (strcmp(key_name, proto::kSimOptNames[k]) == 0 &&
            strcmp(blk_name, proto::kSimOptBlocks[k]) == 0) {
            return static_cast<int>(k);
        }
    }
    return -1;
}

inline proto::SimOptsPayload read_sim_opts_from_buffer(const uint8_t* data, size_t sz) {
    proto::SimOptsPayload out{};
    if (!data || sz < 0x40 || sz > 4u * 1024u * 1024u) return out;
    if (memcmp(data, "AZCF", 4) != 0) return out;

    uint32_t nblocks = 0, blk_off = 0;
    memcpy(&nblocks, data + 0x04, 4);
    memcpy(&blk_off, data + 0x08, 4);
    if (nblocks == 0 || nblocks > 4096u) return out;
    if (static_cast<uint64_t>(blk_off) + static_cast<uint64_t>(nblocks) * 0x80u > sz) return out;

    for (uint32_t bi = 0; bi < nblocks; ++bi) {
        size_t bo = static_cast<size_t>(blk_off) + static_cast<size_t>(bi) * 0x80u;
        uint32_t btype = 0, nrows = 0, rec_off = 0;
        memcpy(&btype,   data + bo + 0x20, 4);
        memcpy(&nrows,   data + bo + 0x28, 4);
        memcpy(&rec_off, data + bo + 0x30, 4);
        if (btype != 1u || nrows == 0 || nrows > 4096u) continue;
        if (static_cast<uint64_t>(rec_off) + static_cast<uint64_t>(nrows) * 64u > sz) continue;

        char bname[33];
        memcpy(bname, data + bo, 32);
        bname[32] = '\0';

        for (uint32_t r = 0; r < nrows; ++r) {
            size_t ro = static_cast<size_t>(rec_off) + static_cast<size_t>(r) * 64u;
            char kname[33];
            memcpy(kname, data + ro + 32, 32);
            kname[32] = '\0';

            int idx = match_sim_opt_index(bname, kname);
            if (idx < 0) continue;

            uint32_t ctype = 0;
            memcpy(&ctype, data + ro + 16, 4);
            if (!is_scalar_ctype(ctype)) continue;

            uint32_t val = 0;
            memcpy(&val, data + ro + 0, 4);
            out.valid_mask |= (1u << idx);
            out.values[idx] = val;
        }
    }
    return out;
}

inline int patch_sim_opts_in_buffer(uint8_t* data, size_t sz, const proto::SimOptsPayload* host_opts,
                                    int* out_found, int* out_missing,
                                    uint32_t* out_changed_mask, uint32_t* out_old_values) {
    int found = 0;
    int patched = 0;
    int missing = 0;
    uint32_t found_mask = 0;
    uint32_t changed_mask = 0;
    if (out_old_values) {
        memset(out_old_values, 0, sizeof(uint32_t) * proto::SIM_OPT_COUNT);
    }
    if (!data || !host_opts || host_opts->valid_mask == 0 || sz < 0x40 || sz > 4u * 1024u * 1024u) {
        if (out_found) *out_found = 0;
        if (out_missing) *out_missing = 0;
        if (out_changed_mask) *out_changed_mask = 0;
        return 0;
    }
    if (memcmp(data, "AZCF", 4) != 0) {
        if (out_found) *out_found = 0;
        if (out_missing) *out_missing = 0;
        if (out_changed_mask) *out_changed_mask = 0;
        return 0;
    }

    uint32_t nblocks = 0, blk_off = 0;
    memcpy(&nblocks, data + 0x04, 4);
    memcpy(&blk_off, data + 0x08, 4);
    if (nblocks == 0 || nblocks > 4096u ||
        static_cast<uint64_t>(blk_off) + static_cast<uint64_t>(nblocks) * 0x80u > sz) {
        if (out_found) *out_found = 0;
        if (out_missing) *out_missing = 0;
        if (out_changed_mask) *out_changed_mask = 0;
        return 0;
    }

    for (uint32_t bi = 0; bi < nblocks; ++bi) {
        size_t bo = static_cast<size_t>(blk_off) + static_cast<size_t>(bi) * 0x80u;
        uint32_t btype = 0, nrows = 0, rec_off = 0;
        memcpy(&btype,   data + bo + 0x20, 4);
        memcpy(&nrows,   data + bo + 0x28, 4);
        memcpy(&rec_off, data + bo + 0x30, 4);
        if (btype != 1u || nrows == 0 || nrows > 4096u) continue;
        if (static_cast<uint64_t>(rec_off) + static_cast<uint64_t>(nrows) * 64u > sz) continue;

        char bname[33];
        memcpy(bname, data + bo, 32);
        bname[32] = '\0';

        for (uint32_t r = 0; r < nrows; ++r) {
            size_t ro = static_cast<size_t>(rec_off) + static_cast<size_t>(r) * 64u;
            char kname[33];
            memcpy(kname, data + ro + 32, 32);
            kname[32] = '\0';

            int idx = match_sim_opt_index(bname, kname);
            if (idx < 0) continue;
            if ((host_opts->valid_mask & (1u << idx)) == 0) continue;

            uint32_t ctype = 0;
            memcpy(&ctype, data + ro + 16, 4);
            if (!is_scalar_ctype(ctype)) continue;

            found_mask |= (1u << idx);
            found++;

            uint32_t cur_v = 0;
            memcpy(&cur_v, data + ro + 0, 4);
            if (out_old_values) out_old_values[idx] = cur_v;
            if (cur_v != host_opts->values[idx]) {
                memcpy(data + ro + 0, &host_opts->values[idx], 4);
                changed_mask |= (1u << idx);
                patched++;
            }
        }
    }

    for (size_t k = 0; k < proto::SIM_OPT_COUNT; ++k) {
        if ((host_opts->valid_mask & (1u << k)) && !(found_mask & (1u << k))) {
            missing++;
        }
    }
    if (out_found) *out_found = found;
    if (out_missing) *out_missing = missing;
    if (out_changed_mask) *out_changed_mask = changed_mask;
    return patched;
}

inline void format_sim_opt_value(size_t idx, uint32_t raw_val, char* buf, size_t buf_sz) {
    if (!buf || buf_sz == 0) return;
    if (idx >= proto::SIM_OPT_COUNT) {
        snprintf(buf, buf_sz, "%u", raw_val);
        return;
    }
    char t = proto::kSimOptTypes[idx];
    if (t == 'b') {
        snprintf(buf, buf_sz, "%s", raw_val != 0 ? "ON" : "OFF");
    } else if (t == 'f') {
        float fv = 0.0f;
        memcpy(&fv, &raw_val, 4);
        snprintf(buf, buf_sz, "%.2f", fv);
    } else {
        snprintf(buf, buf_sz, "%u", raw_val);
    }
}

// Parse active user addons (priority >= 5) from data/paths.cfgpack (block "i_objman:objman", type=2, fmt="su").
// Ignores official DLCs (priority == 4) and base game layers (priority <= 3) so players with different DLC
// libraries never trigger false MOD MISMATCH warnings, while missing/reordered user mods are caught by name!
inline bool read_user_addons_from_paths(const uint8_t* data, size_t sz,
                                        std::string& out_summary, uint32_t& out_crc,
                                        std::vector<std::string>* out_names = nullptr) {
    out_summary = "VANILLA";
    out_crc = proto::crc32_compute("VANILLA", 7);
    if (!data || sz < 0x40 || sz > 4u * 1024u * 1024u) return false;
    if (memcmp(data, "AZCF", 4) != 0) return false;

    uint32_t nblocks = 0, blk_off = 0;
    memcpy(&nblocks, data + 0x04, 4);
    memcpy(&blk_off, data + 0x08, 4);
    if (nblocks == 0 || nblocks > 4096u) return false;
    if (static_cast<uint64_t>(blk_off) + static_cast<uint64_t>(nblocks) * 0x80u > sz) return false;

    struct AddonRow {
        std::string name;
        uint32_t    priority;
        uint32_t    order;
    };
    std::vector<AddonRow> addons;

    for (uint32_t bi = 0; bi < nblocks; ++bi) {
        size_t bo = static_cast<size_t>(blk_off) + static_cast<size_t>(bi) * 0x80u;
        char bname[33];
        memcpy(bname, data + bo, 32);
        bname[32] = '\0';
        if (strcmp(bname, "i_objman:objman") != 0) continue;

        uint32_t btype = 0, ncols = 0, nrows = 0, rec_off = 0;
        memcpy(&btype,   data + bo + 0x20, 4);
        memcpy(&ncols,   data + bo + 0x24, 4);
        memcpy(&nrows,   data + bo + 0x28, 4);
        memcpy(&rec_off, data + bo + 0x30, 4);
        if (btype != 2u || ncols < 2u || nrows == 0 || nrows > 4096u) break;

        size_t row_bytes = static_cast<size_t>(ncols) * 32u;
        if (static_cast<uint64_t>(rec_off) + static_cast<uint64_t>(nrows) * row_bytes > sz) break;

        for (uint32_t r = 0; r < nrows; ++r) {
            size_t ro = static_cast<size_t>(rec_off) + static_cast<size_t>(r) * row_bytes;
            uint32_t c0_type = 0, c1_type = 0;
            memcpy(&c0_type, data + ro + 16, 4);
            memcpy(&c1_type, data + ro + 32 + 16, 4);
            if (c0_type != 2u || (c1_type != 4u && c1_type != 3u)) continue;

            uint32_t slen = 0, soff = 0, prio = 0;
            memcpy(&slen, data + ro + 0, 4);
            memcpy(&soff, data + ro + 4, 4);
            memcpy(&prio, data + ro + 32 + 0, 4);
            if (prio < 5u || slen == 0 || slen > 512u) continue;
            if (static_cast<uint64_t>(soff) + slen > sz) continue;

            std::string raw(reinterpret_cast<const char*>(data + soff), slen);
            while (!raw.empty() && raw.back() == '\0') raw.pop_back();
            std::string low = raw;
            for (char& ch : low) {
                if (ch == '/') ch = '\\';
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            const char* pfx = "data\\addons\\";
            if (low.rfind(pfx, 0) == 0) {
                low = low.substr(strlen(pfx));
            }
            if (!low.empty()) {
                addons.push_back({low, prio, r});
            }
        }
        break;
    }

    if (addons.empty()) {
        return true;
    }

    std::sort(addons.begin(), addons.end(), [](const AddonRow& a, const AddonRow& b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        return a.order < b.order;
    });

    std::string joined;
    for (size_t i = 0; i < addons.size(); ++i) {
        if (i > 0) joined += ", ";
        joined += addons[i].name;
        if (out_names) out_names->push_back(addons[i].name);
    }
    out_summary = joined;
    out_crc = proto::crc32_compute(joined.data(), joined.size());
    return true;
}

} // namespace gtmf::azcf
