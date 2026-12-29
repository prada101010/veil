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
    root_patched_ = false;
    failure_logged_ = false;
    active_logged_ = false;
    attempts_ = 0;
}

std::string AntiCheatPatcher::apply(ProcessMem &mem) {
    ++attempts_;
    if (libanogs_base_ == 0) {
        if (!find_library_base(mem, "libanogs.so", libanogs_base_)) {
            return {};
        }
    }

    const uint64_t base = libanogs_base_;
    const uint8_t zero = 0;
    const uint8_t one = 1;
    std::string newly;

    // Re-arm automatically if libanogs reruns the root check and restores the
    // cached result/evidence.
    if (root_patched_) {
        uint8_t ready = 0;
        uint8_t result = 1;
        if (!mem.read(base + RVA_ANOGS_ROOT_READY, &ready, 1) || ready != 1 ||
            !mem.read(base + RVA_ANOGS_ROOT_RESULT, &result, 1) || result != 0) {
            root_patched_ = false;
        }
    }

    // Force libanogs' cached root-check result to false and clear evidence.
    // Do not touch TDM/TSS, heartbeat, report collection gates, or GGP feature
    // flags: disabling those upload paths gets the account blacklisted for
    // "disabling data upload" even without any cheat detection.
    if (!root_patched_) {
        bool ok = write_if_different(mem, base + RVA_ANOGS_ROOT_READY, &one, 1) &&
                  write_if_different(mem, base + RVA_ANOGS_ROOT_RESULT, &zero, 1);
        std::vector<uint8_t> evidence(ANOGS_ROOT_EVIDENCE_LEN, 0);
        ok = write_if_different(mem, base + RVA_ANOGS_ROOT_EVIDENCE, evidence.data(),
                                evidence.size()) && ok;
        if (ok) {
            root_patched_ = true;
            newly += " root=false";
        }
    }
    if (root_patched_) {
        uint64_t ctx = 0;
        if (mem.read_u64(base + RVA_ANOGS_ROOT_CTX_PTR, ctx) && is_user_ptr(ctx)) {
            write_if_different(mem, ctx + OFF_ANOGS_ROOT_CTX_RESULT, &zero, 1);
            write_if_different(mem, ctx + OFF_ANOGS_ROOT_CTX_READY, &one, 1);
        }
    }

    if (!newly.empty()) {
        if (!active_logged_) {
            active_logged_ = true;
            return "[anticheat] bypass active:" + newly;
        }
        return "[anticheat] patched:" + newly;
    }
    if (!failure_logged_ && attempts_ >= 100 && !root_patched_) {
        failure_logged_ = true;
        char base_text[32];
        std::snprintf(base_text, sizeof(base_text), "0x%llX",
                      static_cast<unsigned long long>(base));
        return std::string("[anticheat] incomplete patch (base=") + base_text +
               "): root=" + (root_patched_ ? "ok" : "fail");
    }
    return {};
}

} // namespace esp
