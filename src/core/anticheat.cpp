#include "core/anticheat.hpp"

#include <cstring>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace esp {

namespace {

void append_u16(std::vector<uint8_t> &out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void append_u64(std::vector<uint8_t> &out, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    }
}

std::vector<uint8_t> u64_bytes(uint64_t v) {
    std::vector<uint8_t> out;
    append_u64(out, v);
    return out;
}

bool write_if_different(ProcessMem &mem, uint64_t addr, const uint8_t *data, size_t len) {
    std::vector<uint8_t> cur(len, 0);
    if (mem.read(addr, cur.data(), len)) {
        if (std::memcmp(cur.data(), data, len) == 0) {
            return true;
        }
    }
    if (!mem.write(addr, data, len)) {
        return false;
    }
    std::vector<uint8_t> check(len, 0);
    return mem.read(addr, check.data(), len) && std::memcmp(check.data(), data, len) == 0;
}

bool write_if_different(ProcessMem &mem, uint64_t addr, const std::vector<uint8_t> &data) {
    return write_if_different(mem, addr, data.data(), data.size());
}

} // namespace

AntiCheatCodeCave build_anti_cheat_code_cave(uint64_t libanogs_base) {
    AntiCheatCodeCave cave;
    cave.stub_addr = libanogs_base + RVA_ANOGS_CODE_CAVE;
    cave.blob_addr = cave.stub_addr + 0x10;

    // ldr x0, [pc, #8] -> loads cave.blob_addr from stub+8
    cave.bytes.reserve(32);
    cave.bytes.push_back(0x40);
    cave.bytes.push_back(0x00);
    cave.bytes.push_back(0x00);
    cave.bytes.push_back(0x58);
    // ret
    cave.bytes.push_back(0xC0);
    cave.bytes.push_back(0x03);
    cave.bytes.push_back(0x5F);
    cave.bytes.push_back(0xD6);
    append_u64(cave.bytes, cave.blob_addr);
    append_u16(cave.bytes, 0);                         // packed blob length = 0
    append_u64(cave.bytes, cave.blob_addr + 10);       // packed data pointer at +2
    cave.bytes.push_back(0);                           // readable byte at data pointer
    while (cave.bytes.size() < 32) {
        cave.bytes.push_back(0);
    }
    return cave;
}

std::vector<uint64_t> build_root_check_table(uint64_t libanogs_base) {
    return std::vector<uint64_t>(ANOGS_ROOT_CHECKS, libanogs_base + RVA_ANOGS_ZERO_RET);
}

bool find_library_base(ProcessMem &mem, const char *needle, uint64_t &base) {
    base = 0;
    if (mem.pid <= 0 || needle == nullptr || *needle == '\0') {
        return false;
    }
    std::ifstream maps("/proc/" + std::to_string(mem.pid) + "/maps");
    if (!maps) {
        return false;
    }
    std::vector<uint64_t> candidates;
    std::string line;
    while (std::getline(maps, line)) {
        std::istringstream iss(line);
        std::string range, perms, offset_text, dev, inode;
        if (!(iss >> range >> perms >> offset_text >> dev >> inode)) {
            continue;
        }
        std::string path;
        std::getline(iss, path);
        if (path.find(needle) == std::string::npos) {
            continue;
        }
        const size_t dash = range.find('-');
        if (dash == std::string::npos) {
            continue;
        }
        uint64_t start = std::strtoull(range.substr(0, dash).c_str(), nullptr, 16);
        if (start == 0) {
            continue;
        }
        uint64_t file_off = std::strtoull(offset_text.c_str(), nullptr, 16);
        if (file_off == 0) {
            candidates.push_back(start);
        } else if (start >= file_off) {
            candidates.push_back(start - file_off);
        }
    }
    for (uint64_t candidate : candidates) {
        uint32_t magic = 0;
        if (candidate >= 0x10000 && mem.read_u32(candidate, magic) && magic == ELF_MAGIC) {
            base = candidate;
            return true;
        }
    }
    return false;
}

void AntiCheatPatcher::reset() {
    libanogs_base_ = 0;
    cave_patched_ = false;
    root_patched_ = false;
    tdm_patched_ = false;
    reports_patched_ = false;
    failure_logged_ = false;
    active_logged_ = false;
}

std::string AntiCheatPatcher::apply(ProcessMem &mem) {
    if (libanogs_base_ == 0) {
        if (!find_library_base(mem, "libanogs.so", libanogs_base_)) {
            return {};
        }
    }

    const uint64_t base = libanogs_base_;
    const uint64_t zero_ret = base + RVA_ANOGS_ZERO_RET;
    std::string newly;

    // Re-arm automatically if the game or libanogs restores any layer.
    if (cave_patched_) {
        const AntiCheatCodeCave cave = build_anti_cheat_code_cave(base);
        std::vector<uint8_t> cur(cave.bytes.size(), 0);
        if (!mem.read(cave.stub_addr, cur.data(), cur.size()) ||
            std::memcmp(cur.data(), cave.bytes.data(), cave.bytes.size()) != 0) {
            cave_patched_ = false;
        }
    }
    if (root_patched_) {
        uint64_t first = 0;
        if (!mem.read_u64(base + RVA_ANOGS_ROOT_TABLE, first) || first != zero_ret) {
            root_patched_ = false;
        }
    }
    if (reports_patched_) {
        uint64_t slot = 0;
        if (!mem.read_u64(mem.base + RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT, slot) ||
            slot != base + RVA_ANOGS_CODE_CAVE) {
            reports_patched_ = false;
        }
    }

    // 1) Stub returning a valid zero-length report blob, placed in the unused
    //    AnoSDKForExport body. Cache slots only point here after readback.
    if (!cave_patched_) {
        const AntiCheatCodeCave cave = build_anti_cheat_code_cave(base);
        if (write_if_different(mem, cave.stub_addr, cave.bytes)) {
            cave_patched_ = true;
            newly += " report-stub";
        }
    }

    // 2) All 14 native root checks become false (mov w0, wzr; ret).
    if (!root_patched_) {
        std::vector<uint8_t> table;
        table.reserve(ANOGS_ROOT_CHECKS * 8);
        for (uint64_t fn : build_root_check_table(base)) {
            append_u64(table, fn);
        }
        if (write_if_different(mem, base + RVA_ANOGS_ROOT_TABLE, table)) {
            root_patched_ = true;
            newly += " root=false";
        }
    }

    // Root results cached by other paths: force clean state and empty evidence.
    if (root_patched_) {
        const uint8_t one = 1;
        const uint8_t zero = 0;
        write_if_different(mem, base + RVA_ANOGS_ROOT_READY, &one, 1);
        write_if_different(mem, base + RVA_ANOGS_ROOT_RESULT, &zero, 1);
        std::vector<uint8_t> evidence(ANOGS_ROOT_EVIDENCE_LEN, 0);
        write_if_different(mem, base + RVA_ANOGS_ROOT_EVIDENCE, evidence);

        uint64_t ctx = 0;
        if (mem.read_u64(base + RVA_ANOGS_ROOT_CTX_PTR, ctx) && is_user_ptr(ctx)) {
            write_if_different(mem, ctx + OFF_ANOGS_ROOT_CTX_RESULT, &zero, 1);
            write_if_different(mem, ctx + OFF_ANOGS_ROOT_CTX_READY, &one, 1);
        }
    }

    // 3) Disable libanogs' own TDM/TSS upload channel and e_hbeat collector.
    {
        const uint8_t one = 1;
        const uint8_t zero = 0;
        bool ok = write_if_different(mem, base + RVA_ANOGS_TDM_READY, &one, 1) &&
                  write_if_different(mem, base + RVA_ANOGS_TDM_ENABLED, &zero, 1);
        uint64_t collector = 0;
        if (mem.read_u64(base + RVA_ANOGS_COLLECTOR_PTR, collector) && is_user_ptr(collector)) {
            write_if_different(mem, collector + OFF_ANOGS_COLLECTOR_98, &zero, 1);
            write_if_different(mem, collector + OFF_ANOGS_COLLECTOR_HBEAT, &zero, 1);
        }
        if (ok && !tdm_patched_) {
            tdm_patched_ = true;
            newly += " tdm=off";
        }
    }

    // 4) Redirect libil2cpp's libanogs P/Invoke report getters to the stub and
    //    the matching deallocators to a no-op zero-return thunk.
    if (cave_patched_ && !reports_patched_) {
        uint64_t blob_stub = base + RVA_ANOGS_CODE_CAVE;
        bool ok = true;
        auto slot_get = [&](uint64_t rva) {
            ok = write_if_different(mem, mem.base + rva, u64_bytes(blob_stub)) && ok;
        };
        auto slot_zero = [&](uint64_t rva) {
            ok = write_if_different(mem, mem.base + rva, u64_bytes(zero_ret)) && ok;
        };
        slot_get(RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT);
        slot_get(RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT2);
        slot_get(RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT3);
        slot_zero(RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT4);
        slot_zero(RVA_IL2CPP_ANOSDK_SLOT_DEL_REPORT);
        slot_zero(RVA_IL2CPP_ANOSDK_SLOT_DEL_REPORT3);
        slot_zero(RVA_IL2CPP_ANOSDK_SLOT_DEL_REPORT4);
        if (ok) {
            reports_patched_ = true;
            newly += " reports=clean";
        }
    }

    if (!newly.empty()) {
        if (!active_logged_) {
            active_logged_ = true;
            return "[anticheat] bypass active:" + newly;
        }
        return "[anticheat] patched:" + newly;
    }
    if (!failure_logged_ && (!cave_patched_ || !reports_patched_ || !root_patched_)) {
        failure_logged_ = true;
        return std::string("[anticheat] incomplete patch: cave=") +
               (cave_patched_ ? "ok" : "fail") +
               " root=" + (root_patched_ ? "ok" : "fail") +
               " reports=" + (reports_patched_ ? "ok" : "fail");
    }
    return {};
}

} // namespace esp
