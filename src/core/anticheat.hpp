#pragma once

#include <array>
#include <cstdint>
#include <istream>
#include <string>
#include <vector>

#include "core/mem.hpp"

namespace esp {

// Offsets/RVAs for libanogs.so (XCLOUD_VERSION_ACE_7.7.50.28931, build 1.135.1).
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
constexpr uint64_t RVA_ANOGS_ZERO_RET = 0x1CBAB0; // mov w0, wzr; ret

// ffantihack.CLFIIKMGKHI static field 0 (BONNDIFOMCB) gates all libanogs
// report collection/sending from libil2cpp.
constexpr uint64_t RVA_IL2CPP_CLFIIKMGKHI_CLASS_SLOT = 0xA453870;
constexpr uint64_t OFF_IL2CPP_CLASS_STATIC_FIELDS = 0xB8;
constexpr uint64_t OFF_CLFIIKMGKHI_REPORT_ENABLED = 0x0;

// Cached P/Invoke slots for AnoSDKGetReportData*/DelReportData* in libil2cpp .bss.
constexpr std::array<uint64_t, 7> RVA_IL2CPP_ANOSDK_SLOTS = {
    0xACD7E50, 0xACD7E58, 0xACD7E60, 0xACD7E68, 0xACD7E70, 0xACD7E78, 0xACD7E80,
};

// ffantihack.DAPAGLLINEL GGP detection flags (static fields 0x58..0x5C).
constexpr uint64_t RVA_IL2CPP_DAPAGL_CLASS_SLOT = 0xA4541E8;
constexpr std::array<uint64_t, 5> OFF_DAPAGL_DETECT_FLAGS = {0x58, 0x59, 0x5A, 0x5B, 0x5C};

std::vector<uint64_t> parse_library_bases(std::istream &maps, const char *needle);
bool find_library_base(ProcessMem &mem, const char *needle, uint64_t &base);

class AntiCheatPatcher {
public:
    void reset();

    // Applies writable-data patches to the running game. Returns a status line
    // when a new bypass layer is activated or a write fails once; empty otherwise.
    std::string apply(ProcessMem &mem);

    bool root_patched() const { return root_patched_; }
    bool reports_patched() const { return reports_patched_; }
    bool tdm_patched() const { return tdm_patched_; }
    bool ggp_patched() const { return ggp_patched_; }

private:
    uint64_t libanogs_base_ = 0;
    bool root_patched_ = false;
    bool tdm_patched_ = false;
    bool reports_patched_ = false;
    bool ggp_patched_ = false;
    bool failure_logged_ = false;
    bool active_logged_ = false;
    int attempts_ = 0;
};

} // namespace esp
