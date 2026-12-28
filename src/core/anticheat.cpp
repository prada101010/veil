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

bool resolve_static_fields(ProcessMem &mem, uint64_t libil2cpp_base, uint64_t class_slot_rva,
                           uint64_t &static_fields) {
    uint64_t type_var = 0;
    uint64_t klass = 0;
    uint64_t fields = 0;
    if (!mem.read_u64(libil2cpp_base + class_slot_rva, type_var) || !is_user_ptr(type_var)) {
        return false;
    }
    if (!mem.read_u64(type_var, klass) || !is_user_ptr(klass)) {
        return false;
    }
    if (!mem.read_u64(klass + OFF_IL2CPP_CLASS_STATIC_FIELDS, fields) ||
        !is_user_ptr(fields)) {
        return false;
    }
    static_fields = fields;
    return true;
}

bool write_u64_if_different(ProcessMem &mem, uint64_t addr, uint64_t value) {
    uint8_t bytes[8];
    std::memcpy(bytes, &value, sizeof(bytes));
    return write_if_different(mem, addr, bytes, sizeof(bytes));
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
    tdm_patched_ = false;
    reports_patched_ = false;
    ggp_patched_ = false;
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
    const uint64_t zero_ret = base + RVA_ANOGS_ZERO_RET;
    const uint8_t zero = 0;
    const uint8_t one = 1;
    std::string newly;

    // Re-arm automatically if the game or libanogs restores any field.
    if (reports_patched_) {
        uint64_t sf = 0;
        uint8_t flag = 0;
        bool ok = resolve_static_fields(mem, mem.base, RVA_IL2CPP_CLFIIKMGKHI_CLASS_SLOT, sf) &&
                  mem.read(sf + OFF_CLFIIKMGKHI_REPORT_ENABLED, &flag, 1) && flag == 0;
        for (uint64_t rva : RVA_IL2CPP_ANOSDK_SLOTS) {
            uint64_t slot = 0;
            if (!ok || !mem.read_u64(mem.base + rva, slot) || slot != zero_ret) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            reports_patched_ = false;
        }
    }
    if (ggp_patched_) {
        uint64_t sf = 0;
        bool ok = resolve_static_fields(mem, mem.base, RVA_IL2CPP_DAPAGL_CLASS_SLOT, sf);
        for (uint64_t off : OFF_DAPAGL_DETECT_FLAGS) {
            uint8_t flag = 1;
            if (!ok || !mem.read(sf + off, &flag, 1) || flag != 0) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            ggp_patched_ = false;
        }
    }
    if (root_patched_) {
        uint8_t ready = 0;
        uint8_t result = 1;
        if (!mem.read(base + RVA_ANOGS_ROOT_READY, &ready, 1) || ready != 1 ||
            !mem.read(base + RVA_ANOGS_ROOT_RESULT, &result, 1) || result != 0) {
            root_patched_ = false;
        }
    }

    // 1) Disable the managed ffantihack reporting gate. FJJKLDNGCPI returns an
    //    empty list and BMDBAAOLLHJ/BNHHNJJOLAE/NODIGEBNJBC short-circuit.
    //    Also redirect the libanogs P/Invoke report slots to a zero-return thunk.
    if (!reports_patched_) {
        uint64_t sf = 0;
        bool ok = resolve_static_fields(mem, mem.base, RVA_IL2CPP_CLFIIKMGKHI_CLASS_SLOT, sf) &&
                  write_if_different(mem, sf + OFF_CLFIIKMGKHI_REPORT_ENABLED, &zero, 1);
        if (ok) {
            for (uint64_t rva : RVA_IL2CPP_ANOSDK_SLOTS) {
                ok = write_u64_if_different(mem, mem.base + rva, zero_ret) && ok;
            }
        }
        if (ok) {
            reports_patched_ = true;
            newly += " reports=clean";
        }
    }

    // 1b) Clear managed GGP detection flags (aim behavior checks).
    if (!ggp_patched_) {
        uint64_t sf = 0;
        if (resolve_static_fields(mem, mem.base, RVA_IL2CPP_DAPAGL_CLASS_SLOT, sf)) {
            bool ok = true;
            for (uint64_t off : OFF_DAPAGL_DETECT_FLAGS) {
                ok = write_if_different(mem, sf + off, &zero, 1) && ok;
            }
            if (ok) {
                ggp_patched_ = true;
                newly += " ggp=off";
            }
        }
    }

    // 2) Force every libanogs cached root result to false and clear evidence.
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

    // 3) Disable libanogs' own TDM/TSS upload path and e_hbeat collector.
    bool tdm_ok = write_if_different(mem, base + RVA_ANOGS_TDM_READY, &one, 1) &&
                  write_if_different(mem, base + RVA_ANOGS_TDM_ENABLED, &zero, 1);
    uint64_t collector = 0;
    if (mem.read_u64(base + RVA_ANOGS_COLLECTOR_PTR, collector) && is_user_ptr(collector)) {
        write_if_different(mem, collector + OFF_ANOGS_COLLECTOR_98, &zero, 1);
        write_if_different(mem, collector + OFF_ANOGS_COLLECTOR_HBEAT, &zero, 1);
    }
    if (tdm_ok && !tdm_patched_) {
        tdm_patched_ = true;
        newly += " tdm=off";
    }

    if (!newly.empty()) {
        if (!active_logged_) {
            active_logged_ = true;
            return "[anticheat] bypass active:" + newly;
        }
        return "[anticheat] patched:" + newly;
    }
    if (!failure_logged_ && attempts_ >= 100 &&
        (!root_patched_ || !tdm_patched_ || !reports_patched_)) {
        failure_logged_ = true;
        char base_text[32];
        std::snprintf(base_text, sizeof(base_text), "0x%llX",
                      static_cast<unsigned long long>(base));
        return std::string("[anticheat] incomplete patch (base=") + base_text + "): reports=" +
               (reports_patched_ ? "ok" : "fail") +
               " root=" + (root_patched_ ? "ok" : "fail") +
               " tdm=" + (tdm_patched_ ? "ok" : "fail") +
               " ggp=" + (ggp_patched_ ? "ok" : "fail");
    }
    return {};
}

} // namespace esp
