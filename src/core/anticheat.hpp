#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/mem.hpp"

namespace esp {

// Offsets/RVAs for libanogs.so (XCLOUD_VERSION_ACE_7.7.50.28931, build 1.135.1).
constexpr uint64_t RVA_ANOGS_CODE_CAVE = 0x1C8FBC;       // unused export AnoSDKForExport
constexpr uint64_t RVA_ANOGS_ZERO_RET = 0x1CBAB0;        // mov w0, wzr; ret
constexpr uint64_t RVA_ANOGS_ROOT_TABLE = 0x507FB0;      // 14 root-check callbacks
constexpr size_t ANOGS_ROOT_CHECKS = 14;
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

// P/Invoke cache slots inside libil2cpp.so .bss.
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT = 0xACD7E50;
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT2 = 0xACD7E58;
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT3 = 0xACD7E60;
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_GET_REPORT4 = 0xACD7E68;
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_DEL_REPORT = 0xACD7E70;
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_DEL_REPORT3 = 0xACD7E78;
constexpr uint64_t RVA_IL2CPP_ANOSDK_SLOT_DEL_REPORT4 = 0xACD7E80;

struct AntiCheatCodeCave {
    // At cave+0: ldr x0, [pc, #8]; ret; .quad blob
    // At cave+0x10: packed { uint16 len = 0; uint64 data = blob + 0x0a; byte 0 }
    uint64_t stub_addr = 0;
    uint64_t blob_addr = 0;
    std::vector<uint8_t> bytes;
};

AntiCheatCodeCave build_anti_cheat_code_cave(uint64_t libanogs_base);
std::vector<uint64_t> build_root_check_table(uint64_t libanogs_base);

bool find_library_base(ProcessMem &mem, const char *needle, uint64_t &base);

class AntiCheatPatcher {
public:
    void reset();

    // Applies data-only patches to the running game. Returns a status line when
    // a new bypass layer is activated or a write fails once; empty otherwise.
    std::string apply(ProcessMem &mem);

    bool root_patched() const { return root_patched_; }
    bool reports_patched() const { return reports_patched_; }
    bool tdm_patched() const { return tdm_patched_; }

private:
    uint64_t libanogs_base_ = 0;
    bool cave_patched_ = false;
    bool root_patched_ = false;
    bool tdm_patched_ = false;
    bool reports_patched_ = false;
    bool failure_logged_ = false;
    bool active_logged_ = false;
};

} // namespace esp
