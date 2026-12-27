#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/mem.hpp"

namespace esp {

struct MemRead {
    uint64_t addr = 0;
    uint8_t size = 0;
    uint64_t value = 0;
};

struct EmuOutcome {
    uint64_t x0 = 0;
    float s0 = 0.0f;
    double d0 = 0.0;
    std::vector<MemRead> reads;
    uint32_t steps = 0;
};

enum class EmuErrorKind {
    None,
    Unsupported,
    MemFault,
    BadTarget,
    StepLimit,
    CallDepth,
};

struct EmuTraceEntry {
    uint64_t pc = 0;
    uint32_t insn = 0;
};

struct EmuError {
    static constexpr uint8_t kTraceLen = 12;

    EmuErrorKind kind = EmuErrorKind::None;
    uint64_t pc = 0;
    uint32_t insn = 0;
    uint64_t target = 0;
    uint64_t regs[31]{};
    uint64_t sp = 0;
    uint8_t trace_count = 0;
    EmuTraceEntry trace[kTraceLen]{};

    bool ok() const { return kind == EmuErrorKind::None; }
    std::string str() const;
    std::string context() const;
};

struct EmuResult {
    bool ok = false;
    EmuOutcome out;
    EmuError error;
};

// Executes a small subset of AArch64 sufficient for IL2CPP getters. Any store
// or unsupported instruction fails instead of guessing.
EmuResult emulate(const Memory &mem, uint64_t entry, const std::vector<uint64_t> &args,
                  const std::vector<std::pair<uint64_t, uint64_t>> &exec,
                  uint32_t max_steps);

bool decode_bit_masks(uint32_t n, uint32_t imms, uint32_t immr, bool immediate,
                      uint32_t width, uint64_t &wmask, uint64_t &tmask);

} // namespace esp
