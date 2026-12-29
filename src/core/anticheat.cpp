#include "core/anticheat.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace esp {

namespace {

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

} // namespace

std::vector<uint64_t> parse_library_bases(std::istream &maps, const char *needle) {
    std::vector<uint64_t> candidates;
    if (needle == nullptr || *needle == '\0') {
        return candidates;
    }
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
    return candidates;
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
    for (uint64_t candidate : parse_library_bases(maps, needle)) {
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
    root_table_patched_ = false;
    root_cache_patched_ = false;
    check_objects_mask_ = 0;
    failure_logged_ = false;
    active_logged_ = false;
    attempts_ = 0;
}

std::string AntiCheatPatcher::apply(ProcessMem &mem) {
    ++attempts_;
    if (libanogs_base_ == 0) {
        find_library_base(mem, "libanogs.so", libanogs_base_);
    }

    const uint64_t base = libanogs_base_;
    const uint8_t zero = 0;
    const uint8_t one = 1;
    std::string newly;

    // Re-arm automatically if the game or libanogs restores any patched data.
    if (root_table_patched_ && base != 0) {
        const std::vector<uint64_t> expected = build_root_check_table(base);
        std::vector<uint64_t> current(expected.size(), 0);
        if (!mem.read(base + RVA_ANOGS_ROOT_TABLE, current.data(),
                      current.size() * sizeof(uint64_t)) ||
            current != expected) {
            root_table_patched_ = false;
        }
    }
    if (root_cache_patched_ && base != 0) {
        uint8_t ready = 0;
        uint8_t result = 1;
        if (!mem.read(base + RVA_ANOGS_ROOT_READY, &ready, 1) || ready != 1 ||
            !mem.read(base + RVA_ANOGS_ROOT_RESULT, &result, 1) || result != 0) {
            root_cache_patched_ = false;
        }
    }

    // Redirect every native root callback (all three libanogs root-check
    // entry points, including the uncached ones) to libanogs' own zero-return
    // thunk. No code bytes are modified.
    if (base != 0 && !root_table_patched_) {
        uint32_t insn0 = 0;
        uint32_t insn1 = 0;
        const bool thunk_ok = mem.read_u32(base + RVA_ANOGS_ZERO_RET, insn0) &&
                              mem.read_u32(base + RVA_ANOGS_ZERO_RET + 4, insn1) &&
                              insn0 == 0x2A1F03E0u && insn1 == 0xD65F03C0u;
        if (thunk_ok) {
            const std::vector<uint64_t> table = build_root_check_table(base);
            std::vector<uint8_t> bytes(table.size() * sizeof(uint64_t));
            std::memcpy(bytes.data(), table.data(), bytes.size());
            if (write_if_different(mem, base + RVA_ANOGS_ROOT_TABLE, bytes.data(),
                                   bytes.size())) {
                root_table_patched_ = true;
                newly += " root-table=false";
            }
        }
    }

    // Force libanogs' cached root-check result to false and clear evidence
    // while leaving its telemetry and upload paths untouched.
    if (base != 0 && !root_cache_patched_) {
        bool ok = write_if_different(mem, base + RVA_ANOGS_ROOT_READY, &one, 1) &&
                  write_if_different(mem, base + RVA_ANOGS_ROOT_RESULT, &zero, 1);
        std::vector<uint8_t> evidence(ANOGS_ROOT_EVIDENCE_LEN, 0);
        ok = write_if_different(mem, base + RVA_ANOGS_ROOT_EVIDENCE, evidence.data(),
                                evidence.size()) && ok;
        if (ok) {
            root_cache_patched_ = true;
            newly += " root-cache=false";
        }
    }
    if (root_cache_patched_ && base != 0) {
        uint64_t ctx = 0;
        if (mem.read_u64(base + RVA_ANOGS_ROOT_CTX_PTR, ctx) && is_user_ptr(ctx)) {
            write_if_different(mem, ctx + OFF_ANOGS_ROOT_CTX_RESULT, &zero, 1);
            write_if_different(mem, ctx + OFF_ANOGS_ROOT_CTX_READY, &one, 1);
        }
    }

    // Neutralize libanogs' native check-result objects as they are lazily
    // created. Verify the vtable before touching an object so a changed layout
    // or unrelated allocation is left alone.
    uint32_t check_mask = 0;
    if (base != 0) {
        static_assert(ANOGS_CHECK_OBJECT_COUNT <= 32, "check mask overflow");
        for (size_t i = 0; i < ANOGS_CHECK_OBJECT_COUNT; ++i) {
            const NativeCheckObject &obj = ANOGS_CHECK_OBJECTS[i];
            uint64_t ptr = 0;
            if (!mem.read_u64(base + obj.global_rva, ptr) || !is_user_ptr(ptr)) {
                continue;
            }
            uint64_t vtable = 0;
            if (!mem.read_u64(ptr, vtable) || vtable != base + obj.vtable_rva) {
                continue;
            }
            bool ok = true;
            if (obj.result_off != 0) {
                ok = write_if_different(mem, ptr + obj.result_off, &zero, 1) && ok;
            }
            if (obj.bitmask_off != 0) {
                const uint8_t bits[4] = {0, 0, 0, 0};
                ok = write_if_different(mem, ptr + obj.bitmask_off, bits, sizeof(bits)) &&
                     ok;
            }
            if (obj.evidence_len != 0) {
                std::vector<uint8_t> evidence(obj.evidence_len, 0);
                ok = write_if_different(mem, ptr + obj.evidence_off, evidence.data(),
                                        evidence.size()) &&
                     ok;
            }
            // Set has-run last so a racing reader never sees the old result.
            ok = write_if_different(mem, ptr + obj.ready_off, &one, 1) && ok;
            if (ok) {
                check_mask |= (1u << i);
                if ((check_objects_mask_ & (1u << i)) == 0) {
                    newly += " check-object[" + std::to_string(i) + "]=clean";
                }
            }
        }
    }
    check_objects_mask_ = check_mask;

    if (!newly.empty()) {
        if (!active_logged_) {
            active_logged_ = true;
            return "[anticheat] bypass active:" + newly;
        }
        return "[anticheat] patched:" + newly;
    }
    if (!failure_logged_ && attempts_ >= 100 &&
        (base == 0 || !root_table_patched_ || !root_cache_patched_)) {
        failure_logged_ = true;
        char base_text[32];
        std::snprintf(base_text, sizeof(base_text), "0x%llX",
                      static_cast<unsigned long long>(base));
        return std::string("[anticheat] incomplete patch (base=") + base_text + "): table=" +
               (root_table_patched_ ? "ok" : "fail") +
               " cache=" + (root_cache_patched_ ? "ok" : "fail") +
               " checks=" + std::to_string(check_objects_patched()) + "/" +
               std::to_string(ANOGS_CHECK_OBJECT_COUNT);
    }
    return {};
}

} // namespace esp
