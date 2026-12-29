#pragma once

#include <cstdint>
#include <istream>
#include <string>
#include <vector>

#include "core/mem.hpp"

namespace esp {

// Offsets/RVAs for libanogs.so (XCLOUD_VERSION_ACE_7.7.50.28931, build 1.135.1).
constexpr uint64_t RVA_ANOGS_ROOT_TABLE = 0x507FB0;      // 14 root-check callbacks
constexpr size_t ANOGS_ROOT_CHECKS = 14;
constexpr uint64_t RVA_ANOGS_ZERO_RET = 0x1CBAB0;        // mov w0, wzr; ret
constexpr uint64_t RVA_ANOGS_ROOT_READY = 0x550988;
constexpr uint64_t RVA_ANOGS_ROOT_RESULT = 0x550A0C;
constexpr uint64_t RVA_ANOGS_ROOT_EVIDENCE = 0x550989;
constexpr uint64_t ANOGS_ROOT_EVIDENCE_LEN = 0x80;
constexpr uint64_t RVA_ANOGS_ROOT_CTX_PTR = 0x554AB0;
constexpr uint64_t OFF_ANOGS_ROOT_CTX_RESULT = 0x39D;
constexpr uint64_t OFF_ANOGS_ROOT_CTX_READY = 0x39F;
constexpr uint64_t RVA_ANOGS_TDM_READY = 0x55A19D;
constexpr uint64_t RVA_ANOGS_TDM_ENABLED = 0x55A19C;
constexpr uint64_t RVA_ANOGS_COLLECTOR_PTR = 0x55A218;
constexpr uint64_t OFF_ANOGS_COLLECTOR_98 = 0x98;
constexpr uint64_t OFF_ANOGS_COLLECTOR_HBEAT = 0x99;

std::vector<uint64_t> parse_library_bases(std::istream &maps, const char *needle);
std::vector<uint64_t> build_root_check_table(uint64_t libanogs_base);
bool find_library_base(ProcessMem &mem, const char *needle, uint64_t &base);

class AntiCheatPatcher {
public:
    void reset();

    // Redirects libanogs' 14 native root-check callbacks to its built-in
    // "mov w0, wzr; ret" thunk and forces/clears every cached root state.
    // Report collection, TDM/TSS upload and the heartbeat collector are left
    // enabled so ACE does not blacklist the client for disabling data upload.
    std::string apply(ProcessMem &mem);

    bool root_patched() const { return root_cache_patched_; }
    bool root_table_patched() const { return root_table_patched_; }

private:
    uint64_t libanogs_base_ = 0;
    bool root_table_patched_ = false;
    bool root_cache_patched_ = false;
    bool failure_logged_ = false;
    bool active_logged_ = false;
    int attempts_ = 0;
};

} // namespace esp
