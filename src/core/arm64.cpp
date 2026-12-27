#include "core/arm64.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

namespace esp {

namespace {

constexpr int kMaxCallDepth = 8;

uint64_t sign_extend(uint64_t value, uint32_t bits) {
    if (bits >= 64) {
        return value;
    }
    uint32_t shift = 64 - bits;
    return static_cast<uint64_t>(static_cast<int64_t>(value << shift) >> shift);
}

uint64_t mask_width(uint32_t width) {
    return width >= 64 ? UINT64_MAX : ((uint64_t(1) << width) - 1);
}

uint64_t compute_addsub(uint64_t a, uint64_t b, uint32_t width, bool is_sub) {
    uint64_t mask = mask_width(width);
    a &= mask;
    b &= mask;
    return (is_sub ? (a - b) : (a + b)) & mask;
}

uint64_t ror_value(uint64_t value, uint32_t shift, uint32_t width) {
    uint64_t mask = mask_width(width);
    uint64_t v = value & mask;
    uint32_t s = shift % width;
    if (s == 0) {
        return v;
    }
    return ((v >> s) | (v << (width - s))) & mask;
}

uint64_t shift_value(uint64_t value, uint32_t shift_type, uint32_t amount, uint32_t width) {
    uint64_t mask = mask_width(width);
    value &= mask;
    switch (shift_type) {
        case 0:
            return amount >= width ? 0 : ((value << amount) & mask);
        case 1:
            return amount >= width ? 0 : (value >> amount);
        case 2: {
            uint32_t a = std::min(amount, width - 1);
            if (width == 64) {
                return static_cast<uint64_t>(static_cast<int64_t>(value) >> a);
            }
            return static_cast<uint32_t>(static_cast<int32_t>(static_cast<uint32_t>(value)) >> a);
        }
        case 3:
            return ror_value(value, amount, width);
        default:
            return 0;
    }
}

uint64_t ones(uint32_t n) {
    return n >= 64 ? UINT64_MAX : ((uint64_t(1) << n) - 1);
}

uint64_t replicate(uint64_t element, uint32_t esize, uint32_t width) {
    uint64_t v = element & mask_width(esize);
    uint32_t size = esize;
    while (size < width) {
        v |= v << size;
        size *= 2;
    }
    return v & mask_width(width);
}

class Cpu {
public:
    Cpu(const Memory &memory, const std::vector<std::pair<uint64_t, uint64_t>> &exec_ranges,
        uint32_t max_steps)
        : mem(memory), exec(exec_ranges), max_steps_(max_steps) {
        std::fill(std::begin(x), std::end(x), 0);
        sp = kStackBottom + 0x8000;
        for (auto &v : v) {
            v = 0;
        }
    }

    bool run(uint64_t entry, const std::vector<uint64_t> &args) {
        for (size_t i = 0; i < args.size() && i < 31; ++i) {
            x[i] = args[i];
        }
        if (!in_exec(entry)) {
            fail(EmuErrorKind::BadTarget, entry, 0, entry);
            return false;
        }
        pc = entry;
        while (true) {
            if (steps >= max_steps_) {
                fail(EmuErrorKind::StepLimit, pc, 0, 0);
                return false;
            }
            uint32_t insn = 0;
            if (!in_exec(pc) || !accepts_reads || !read_bytes(pc, &insn, 4)) {
                fail(EmuErrorKind::MemFault, pc, 0, pc);
                return false;
            }
            ++steps;
            trace_buf[trace_pos] = {pc, insn};
            trace_pos = (trace_pos + 1) % EmuError::kTraceLen;
            if (trace_len < EmuError::kTraceLen) {
                ++trace_len;
            }
            if (!step(pc, insn)) {
                return false;
            }
            if (halted) {
                return true;
            }
        }
    }

    uint64_t x[31]{};
    uint64_t sp = 0;
    unsigned __int128 v[32]{};
    bool n = false, z = false, c = false, vf = false;
    uint64_t pc = 0;
    uint32_t steps = 0;
    bool halted = false;
    std::vector<MemRead> reads;
    EmuError error;
    bool accepts_reads = true;

private:
    static constexpr uint64_t kStackBottom = 0x7FFF00000000ULL;
    static constexpr uint64_t kStackTop = kStackBottom + 0x10000;
    const Memory &mem;
    const std::vector<std::pair<uint64_t, uint64_t>> &exec;
    const uint32_t max_steps_;
    std::vector<std::pair<uint64_t, uint64_t>> call_stack;
    std::map<uint64_t, uint8_t> stack_bytes;
    std::map<uint64_t, uint8_t> shadow_bytes;
    EmuTraceEntry trace_buf[EmuError::kTraceLen]{};
    uint8_t trace_len = 0;
    uint8_t trace_pos = 0;

    bool in_exec(uint64_t addr) const {
        for (const auto &r : exec) {
            if (addr >= r.first && addr < r.second) {
                return true;
            }
        }
        return false;
    }

    void fail(EmuErrorKind kind, uint64_t at_pc, uint32_t insn, uint64_t target) {
        error.kind = kind;
        error.pc = at_pc;
        error.insn = insn;
        error.target = target;
        std::memcpy(error.regs, x, sizeof(error.regs));
        error.sp = sp;
        error.trace_count = trace_len;
        const uint8_t start = static_cast<uint8_t>((trace_pos + EmuError::kTraceLen - trace_len) %
                                                   EmuError::kTraceLen);
        for (uint8_t i = 0; i < trace_len; ++i) {
            error.trace[i] = trace_buf[(start + i) % EmuError::kTraceLen];
        }
    }

    bool read_bytes(uint64_t addr, void *buf, size_t len) {
        if (addr < 0x1000 || addr > UINT64_MAX - len) {
            return false;
        }
        return mem.read(addr, buf, len);
    }

    bool is_stack(uint64_t addr, size_t len) const {
        return addr >= kStackBottom && addr <= kStackTop && len <= kStackTop - addr;
    }

    bool read_mem(uint64_t at_pc, uint32_t insn, uint64_t addr, uint8_t size, uint8_t *out) {
        if (addr < 0x1000 || addr > UINT64_MAX - size || size == 0 || size > 16) {
            fail(EmuErrorKind::MemFault, at_pc, insn, addr);
            return false;
        }
        if (is_stack(addr, size)) {
            for (uint8_t i = 0; i < size; ++i) {
                auto it = stack_bytes.find(addr + i);
                out[i] = it != stack_bytes.end() ? it->second : 0;
            }
            return true;
        }
        bool fully_shadowed = true;
        for (uint8_t i = 0; i < size; ++i) {
            auto it = shadow_bytes.find(addr + i);
            if (it == shadow_bytes.end()) {
                fully_shadowed = false;
                break;
            }
            out[i] = it->second;
        }
        if (fully_shadowed) {
            return true;
        }
        if (!read_bytes(addr, out, size)) {
            fail(EmuErrorKind::MemFault, at_pc, insn, addr);
            return false;
        }
        uint64_t value = 0;
        for (uint8_t i = 0; i < size && i < 8; ++i) {
            value |= static_cast<uint64_t>(out[i]) << (i * 8);
        }
        reads.push_back({addr, size, value});
        for (uint8_t i = 0; i < size; ++i) {
            auto it = shadow_bytes.find(addr + i);
            if (it != shadow_bytes.end()) {
                out[i] = it->second;
            }
        }
        return true;
    }

    bool read_data(uint64_t at_pc, uint32_t insn, uint64_t addr, uint8_t size,
                   uint64_t &out) {
        uint8_t buf[8]{};
        if (!read_mem(at_pc, insn, addr, size, buf)) {
            return false;
        }
        uint64_t value = 0;
        for (uint8_t i = 0; i < size; ++i) {
            value |= static_cast<uint64_t>(buf[i]) << (i * 8);
        }
        out = value;
        return true;
    }

    bool write_data(uint64_t at_pc, uint32_t insn, uint64_t addr, uint8_t size,
                    unsigned __int128 value) {
        if (addr < 0x1000 || addr > UINT64_MAX - size || size == 0 || size > 16) {
            fail(EmuErrorKind::MemFault, at_pc, insn, addr);
            return false;
        }
        if (is_stack(addr, size)) {
            for (uint8_t i = 0; i < size; ++i) {
                stack_bytes[addr + i] = static_cast<uint8_t>(value >> (i * 8));
            }
            return true;
        }
        // shortcut: shadow memory capped at 1 MiB; raise if runtime init needs more.
        if (shadow_bytes.size() + size > (1u << 20)) {
            fail(EmuErrorKind::Unsupported, at_pc, insn, addr);
            return false;
        }
        for (uint8_t i = 0; i < size; ++i) {
            shadow_bytes[addr + i] = static_cast<uint8_t>(value >> (i * 8));
        }
        return true;
    }

    bool read_raw(uint64_t at_pc, uint32_t insn, uint64_t addr, uint8_t size, uint64_t &out) {
        return read_data(at_pc, insn, addr, size, out);
    }

    bool read_vec(uint64_t at_pc, uint32_t insn, uint64_t addr, uint8_t size,
                  unsigned __int128 &out) {
        uint8_t buf[16]{};
        if (!read_mem(at_pc, insn, addr, size, buf)) {
            return false;
        }
        unsigned __int128 value = 0;
        for (uint8_t i = 0; i < size; ++i) {
            value |= static_cast<unsigned __int128>(buf[i]) << (i * 8);
        }
        out = value;
        return true;
    }

    uint64_t get_base(size_t r) const { return r == 31 ? sp : x[r]; }

    void set_base(size_t r, uint64_t value) {
        if (r == 31) sp = value;
        else x[r] = value;
    }

    uint64_t getx(size_t r, uint32_t width) const {
        uint64_t value = (r == 31 || r >= 31) ? 0 : x[r];
        return width >= 64 ? value : (value & mask_width(width));
    }

    void setx(size_t r, uint64_t value, uint32_t width) {
        if (r >= 31) {
            return;
        }
        x[r] = width >= 64 ? value : (value & mask_width(width));
    }

    void set_addsub_flags(uint64_t a, uint64_t b, uint64_t res, uint32_t width, bool is_sub) {
        uint64_t wmask = mask_width(width);
        a &= wmask;
        b &= wmask;
        res &= wmask;
        uint64_t sign = uint64_t(1) << (width - 1);
        n = (res & sign) != 0;
        z = res == 0;
        if (is_sub) {
            c = a >= b;
            vf = (((a ^ b) & (a ^ res)) & sign) != 0;
        } else {
            c = res < a;
            vf = (((~(a ^ b)) & (a ^ res)) & sign) != 0;
        }
    }

    void set_logic_flags(uint64_t res, uint32_t width) {
        res &= mask_width(width);
        n = (res & (uint64_t(1) << (width - 1))) != 0;
        z = res == 0;
        c = false;
        vf = false;
    }

    bool cond_holds(uint32_t cond) const {
        switch (cond) {
            case 0x0: return z;
            case 0x1: return !z;
            case 0x2: return c;
            case 0x3: return !c;
            case 0x4: return n;
            case 0x5: return !n;
            case 0x6: return vf;
            case 0x7: return !vf;
            case 0x8: return c && !z;
            case 0x9: return !c || z;
            case 0xA: return n == vf;
            case 0xB: return n != vf;
            case 0xC: return !z && (n == vf);
            case 0xD: return z || (n != vf);
            case 0xE:
            case 0xF: return true;
            default: return false;
        }
    }

    bool do_return(uint64_t at_pc, uint32_t insn, size_t rn) {
        if (call_stack.empty()) {
            if (rn == 30) {
                halted = true;
                return true;
            }
            uint64_t target = getx(rn, 64);
            if (target == 0) {
                halted = true;
                return true;
            }
            fail(EmuErrorKind::BadTarget, at_pc, insn, target);
            return false;
        }
        auto frame = call_stack.back();
        call_stack.pop_back();
        uint64_t target = rn == 30 ? frame.second : getx(rn, 64);
        x[30] = frame.first;
        if (!in_exec(target)) {
            fail(EmuErrorKind::BadTarget, at_pc, insn, target);
            return false;
        }
        pc = target;
        return true;
    }

    bool finish_ldr(uint64_t at_pc, uint32_t insn, uint64_t addr, uint32_t size,
                    uint32_t opc, bool is_vec, uint8_t elem_size, size_t rt) {
        if (opc == 0) {
            if (is_vec) {
                unsigned __int128 value = rt < 32 ? v[rt] : 0;
                return write_data(at_pc, insn, addr, elem_size, value);
            }
            return write_data(at_pc, insn, addr, elem_size, getx(rt, elem_size * 8));
        }

        if (is_vec) {
            unsigned __int128 value = 0;
            if (!read_vec(at_pc, insn, addr, elem_size, value)) {
                return false;
            }
            if (rt < 32) {
                v[rt] = value;
            }
            return true;
        }

        enum class LoadKind { Zero, SignedX, SignedW };
        LoadKind kind;
        if (opc == 1) {
            kind = LoadKind::Zero;
        } else if (size <= 2 && opc == 2) {
            kind = LoadKind::SignedX;
        } else if (size <= 1 && opc == 3) {
            kind = LoadKind::SignedW;
        } else {
            fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
            return false;
        }
        uint64_t raw = 0;
        if (!read_data(at_pc, insn, addr, elem_size, raw)) {
            return false;
        }
        uint32_t bits = elem_size * 8;
        if (kind == LoadKind::Zero) {
            setx(rt, raw, bits);
        } else if (kind == LoadKind::SignedX) {
            setx(rt, sign_extend(raw, bits), 64);
        } else {
            setx(rt, sign_extend(raw, bits), 32);
        }
        return true;
    }

    bool exec_ldr_imm(uint64_t at_pc, uint32_t insn, bool unscaled) {
        uint32_t size = (insn >> 30) & 3;
        bool is_vec = ((insn >> 26) & 1) != 0;
        uint32_t opc = (insn >> 22) & 3;
        size_t rn = (insn >> 5) & 31;
        size_t rt = insn & 31;
        uint64_t base = get_base(rn);

        uint8_t elem_size = 0;
        if (is_vec) {
            if (opc == 0 || opc == 1) {
                if (size <= 3) {
                    elem_size = static_cast<uint8_t>(1u << size);
                } else {
                    fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
                    return false;
                }
            } else if (opc == 2 || opc == 3) {
                if (size != 0) {
                    fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
                    return false;
                }
                elem_size = 16;
            } else {
                fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
                return false;
            }
        } else {
            elem_size = static_cast<uint8_t>(1u << size);
        }

        uint64_t addr = 0;
        if (unscaled) {
            uint64_t imm9 = sign_extend((insn >> 12) & 0x1FF, 9);
            uint32_t mode = (insn >> 10) & 3;
            if (mode == 1) {
                addr = base;
            } else {
                addr = base + imm9;
            }
            if (!finish_ldr(at_pc, insn, addr, size, opc, is_vec, elem_size, rt)) {
                return false;
            }
            if (mode == 1 || mode == 3) {
                set_base(rn, base + imm9);
            }
            return true;
        }
        uint64_t imm12 = (insn >> 10) & 0xFFF;
        addr = base + imm12 * elem_size;
        return finish_ldr(at_pc, insn, addr, size, opc, is_vec, elem_size, rt);
    }

    bool exec_ldr_reg(uint64_t at_pc, uint32_t insn) {
        uint32_t size = (insn >> 30) & 3;
        if (((insn >> 26) & 1) != 0) {
            fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
            return false;
        }
        uint32_t opc = (insn >> 22) & 3;
        size_t rn = (insn >> 5) & 31;
        size_t rm = (insn >> 16) & 31;
        size_t rt = insn & 31;
        uint32_t option = (insn >> 13) & 7;
        bool scaled = ((insn >> 12) & 1) != 0;
        uint64_t index = getx(rm, 64);
        switch (option) {
            case 0: index &= 0xFF; break;
            case 1: index &= 0xFFFF; break;
            case 2: index &= 0xFFFFFFFFu; break;
            case 3: break;
            case 4: index = sign_extend(index & 0xFF, 8); break;
            case 5: index = sign_extend(index & 0xFFFF, 16); break;
            case 6: index = sign_extend(index & 0xFFFFFFFFu, 32); break;
            case 7: break;
        }
        if (scaled) index <<= size;
        uint64_t addr = get_base(rn) + index;
        uint8_t elem_size = static_cast<uint8_t>(1u << size);
        return finish_ldr(at_pc, insn, addr, size, opc, false, elem_size, rt);
    }

    bool exec_pair(uint64_t at_pc, uint32_t insn) {
        const uint32_t opc = (insn >> 30) & 3;
        const bool load = ((insn >> 22) & 1) != 0;
        const uint32_t mode = (insn >> 23) & 3;
        const size_t rn = (insn >> 5) & 31;
        const size_t rt = insn & 31;
        const size_t rt2 = (insn >> 10) & 31;
        if (((insn >> 26) & 1) != 0 || (opc != 0 && opc != 2)) {
            fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
            return false;
        }
        const uint8_t size = opc == 2 ? 8 : 4;
        const int64_t imm = static_cast<int64_t>(sign_extend((insn >> 15) & 0x7F, 7)) * size;
        const uint64_t base = get_base(rn);
        uint64_t address = base;
        if (mode != 1) address = static_cast<uint64_t>(base + imm);
        uint64_t first = 0, second = 0;
        if (load) {
            if (!read_data(at_pc, insn, address, size, first) ||
                !read_data(at_pc, insn, address + size, size, second)) return false;
            setx(rt, first, size * 8);
            setx(rt2, second, size * 8);
        } else {
            if (!write_data(at_pc, insn, address, size, getx(rt, size * 8)) ||
                !write_data(at_pc, insn, address + size, size, getx(rt2, size * 8))) return false;
        }
        if (mode == 1 || mode == 3) set_base(rn, static_cast<uint64_t>(base + imm));
        return true;
    }

    bool exec_load_exclusive(uint64_t at_pc, uint32_t insn) {
        const uint8_t size = static_cast<uint8_t>(1u << ((insn >> 30) & 3));
        const size_t rn = (insn >> 5) & 31;
        const size_t rt = insn & 31;
        uint64_t value = 0;
        if (!read_data(at_pc, insn, get_base(rn), size, value)) return false;
        setx(rt, value, size * 8);
        return true;
    }

    bool exec_store_exclusive(uint64_t at_pc, uint32_t insn) {
        const uint8_t size = static_cast<uint8_t>(1u << ((insn >> 30) & 3));
        const size_t status_reg = (insn >> 16) & 31;
        const size_t rn = (insn >> 5) & 31;
        const size_t rt = insn & 31;
        if (!write_data(at_pc, insn, get_base(rn), size, getx(rt, size * 8))) return false;
        setx(status_reg, 0, 32);
        return true;
    }

    bool exec_store_release(uint64_t at_pc, uint32_t insn) {
        const uint8_t size = static_cast<uint8_t>(1u << ((insn >> 30) & 3));
        const size_t rn = (insn >> 5) & 31;
        const size_t rt = insn & 31;
        return write_data(at_pc, insn, get_base(rn), size, getx(rt, size * 8));
    }

    bool step(uint64_t at_pc, uint32_t insn) {
        pc = at_pc + 4;
        auto unsupported = [&]() {
            fail(EmuErrorKind::Unsupported, at_pc, insn, 0);
            return false;
        };

        // HINT / NOP / PACIASP / AUTIASP / BTI
        if ((insn & 0xFFFFF000u) == 0xD5032000u) {
            return true;
        }
        const uint32_t barrier = insn & 0xFFFFF0FFu;
        if (barrier == 0xD50330BFu || barrier == 0xD503309Fu ||
            barrier == 0xD50330DFu) {
            return true;
        }

        // ADRP
        if ((insn & 0x9F000000u) == 0x90000000u) {
            size_t rd = insn & 31;
            uint64_t immlo = (insn >> 29) & 3;
            uint64_t immhi = (insn >> 5) & 0x7FFFF;
            uint64_t imm = sign_extend((immhi << 2) | immlo, 21) << 12;
            uint64_t target = (at_pc & ~uint64_t(0xFFF)) + imm;
            setx(rd, target, 64);
            return true;
        }
        // ADR
        if ((insn & 0x9F000000u) == 0x10000000u) {
            size_t rd = insn & 31;
            uint64_t immlo = (insn >> 29) & 3;
            uint64_t immhi = (insn >> 5) & 0x7FFFF;
            uint64_t imm = sign_extend((immhi << 2) | immlo, 21);
            setx(rd, at_pc + imm, 64);
            return true;
        }

        // RETAA / RETAB
        if (insn == 0xD65F0BFFu || insn == 0xD65F0FFFu) {
            return do_return(at_pc, insn, 30);
        }
        // RET / BR
        if ((insn & 0xFFFFFC1Fu) == 0xD65F0000u) {
            size_t rn = (insn >> 5) & 31;
            return do_return(at_pc, insn, rn);
        }
        if ((insn & 0xFFFFFC1Fu) == 0xD61F0000u) {
            size_t rn = (insn >> 5) & 31;
            if (rn == 30 && !call_stack.empty()) {
                return do_return(at_pc, insn, 30);
            }
            uint64_t target = getx(rn, 64);
            if (target == 0 && call_stack.empty()) {
                halted = true;
                return true;
            }
            if (!in_exec(target)) {
                fail(EmuErrorKind::BadTarget, at_pc, insn, target);
                return false;
            }
            pc = target;
            return true;
        }
        // BLR
        if ((insn & 0xFFFFFC1Fu) == 0xD63F0000u) {
            size_t rn = (insn >> 5) & 31;
            uint64_t target = getx(rn, 64);
            if (!in_exec(target)) {
                fail(EmuErrorKind::BadTarget, at_pc, insn, target);
                return false;
            }
            if (static_cast<int>(call_stack.size()) >= kMaxCallDepth) {
                fail(EmuErrorKind::CallDepth, at_pc, insn, target);
                return false;
            }
            call_stack.emplace_back(x[30], at_pc + 4);
            x[30] = at_pc + 4;
            pc = target;
            return true;
        }

        // B / BL
        if ((insn & 0x7C000000u) == 0x14000000u) {
            uint64_t imm = sign_extend(insn & 0x03FFFFFFu, 26) << 2;
            uint64_t target = at_pc + imm;
            if (!in_exec(target)) {
                fail(EmuErrorKind::BadTarget, at_pc, insn, target);
                return false;
            }
            if ((insn >> 31) != 0) {
                if (static_cast<int>(call_stack.size()) >= kMaxCallDepth) {
                    fail(EmuErrorKind::CallDepth, at_pc, insn, target);
                    return false;
                }
                call_stack.emplace_back(x[30], at_pc + 4);
                x[30] = at_pc + 4;
            }
            pc = target;
            return true;
        }

        // B.cond
        if ((insn & 0xFF000010u) == 0x54000000u) {
            uint32_t cond = insn & 0xF;
            if (cond_holds(cond)) {
                uint64_t imm = sign_extend((insn >> 5) & 0x7FFFF, 19) << 2;
                pc = at_pc + imm;
            }
            return true;
        }

        // CBZ / CBNZ
        if ((insn & 0x7E000000u) == 0x34000000u) {
            uint32_t width = ((insn >> 31) != 0) ? 64 : 32;
            uint32_t op = (insn >> 24) & 1;
            size_t rt = insn & 31;
            uint64_t val = getx(rt, width);
            bool taken = (val == 0) ^ (op == 1);
            if (taken) {
                uint64_t imm = sign_extend((insn >> 5) & 0x7FFFF, 19) << 2;
                pc = at_pc + imm;
            }
            return true;
        }

        // TBZ / TBNZ
        if ((insn & 0x7E000000u) == 0x36000000u) {
            uint32_t op = (insn >> 24) & 1;
            uint32_t bit = (((insn >> 31) & 1) << 5) | ((insn >> 19) & 0x1F);
            size_t rt = insn & 31;
            uint64_t val = getx(rt, 64);
            bool set = ((val >> bit) & 1) != 0;
            bool taken = op == 1 ? set : !set;
            if (taken) {
                uint64_t imm = sign_extend((insn >> 5) & 0x3FFF, 14) << 2;
                pc = at_pc + imm;
            }
            return true;
        }

        // ADD / SUB immediate
        if ((insn & 0x1F800000u) == 0x11000000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            bool is_sub = ((insn >> 30) & 1) != 0;
            bool set_flags = ((insn >> 29) & 1) != 0;
            bool sh = ((insn >> 22) & 1) != 0;
            uint64_t imm12 = (insn >> 10) & 0xFFF;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint64_t a = get_base(rn) & mask_width(width);
            uint64_t b = sh ? (imm12 << 12) : imm12;
            uint64_t res = compute_addsub(a, b, width, is_sub);
            if (set_flags) {
                set_addsub_flags(a, b, res, width, is_sub);
                setx(rd, res, width);
            } else {
                set_base(rd, res);
            }
            return true;
        }

        // ADD / SUB shifted register
        if ((insn & 0x1F200000u) == 0x0B000000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            bool is_sub = ((insn >> 30) & 1) != 0;
            bool set_flags = ((insn >> 29) & 1) != 0;
            uint32_t shift = (insn >> 22) & 3;
            size_t rm = (insn >> 16) & 31;
            uint32_t imm6 = (insn >> 10) & 0x3F;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            if (shift == 3) {
                return unsupported();
            }
            uint64_t a = getx(rn, width);
            uint64_t b_raw = getx(rm, width);
            uint64_t b = shift_value(b_raw, shift, imm6, width);
            uint64_t res = compute_addsub(a, b, width, is_sub);
            if (set_flags) {
                set_addsub_flags(a, b, res, width, is_sub);
            }
            setx(rd, res, width);
            return true;
        }

        // ADD / SUB extended register
        if ((insn & 0x1F200000u) == 0x0B200000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            bool is_sub = ((insn >> 30) & 1) != 0;
            bool set_flags = ((insn >> 29) & 1) != 0;
            uint32_t option = (insn >> 13) & 7;
            size_t rm = (insn >> 16) & 31;
            uint32_t imm3 = (insn >> 10) & 7;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            if (imm3 > 4) {
                return unsupported();
            }
            uint64_t operand = getx(rm, 64);
            switch (option) {
                case 0: operand &= 0xFF; break;
                case 1: operand &= 0xFFFF; break;
                case 2: operand &= 0xFFFFFFFFu; break;
                case 3: break;
                case 4: operand = sign_extend(operand & 0xFF, 8); break;
                case 5: operand = sign_extend(operand & 0xFFFF, 16); break;
                case 6: operand = sign_extend(operand & 0xFFFFFFFFu, 32); break;
                case 7: break;
            }
            operand <<= imm3;
            uint64_t a = get_base(rn) & mask_width(width);
            uint64_t b = operand & mask_width(width);
            uint64_t res = compute_addsub(a, b, width, is_sub);
            if (set_flags) {
                set_addsub_flags(a, b, res, width, is_sub);
                setx(rd, res, width);
            } else if (sf && rd == 31) {
                set_base(rd, res);
            } else {
                setx(rd, res, width);
            }
            return true;
        }

        // Logical shifted register
        if ((insn & 0x1F000000u) == 0x0A000000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t opc = (insn >> 29) & 3;
            uint32_t shift = (insn >> 22) & 3;
            bool invert = ((insn >> 21) & 1) != 0;
            size_t rm = (insn >> 16) & 31;
            uint32_t imm6 = (insn >> 10) & 0x3F;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint64_t a = getx(rn, width);
            uint64_t b = shift_value(getx(rm, width), shift, imm6, width);
            if (invert) {
                b = (~b) & mask_width(width);
            }
            uint64_t res = 0;
            switch (opc) {
                case 0:
                case 3: res = a & b; break;
                case 1: res = a | b; break;
                case 2: res = a ^ b; break;
            }
            res &= mask_width(width);
            if (opc == 3) {
                set_logic_flags(res, width);
            }
            setx(rd, res, width);
            return true;
        }

        // Logical immediate
        if ((insn & 0x1F800000u) == 0x12000000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t opc = (insn >> 29) & 3;
            uint32_t n = (insn >> 22) & 1;
            uint32_t immr = (insn >> 16) & 0x3F;
            uint32_t imms = (insn >> 10) & 0x3F;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            if (!sf && (n != 0 || (immr & 0x20) != 0 || (imms & 0x20) != 0)) {
                return unsupported();
            }
            uint64_t imm = 0, tmask = 0;
            if (!decode_bit_masks(n, imms, immr, true, width, imm, tmask)) {
                return unsupported();
            }
            uint64_t a = getx(rn, width);
            uint64_t res = 0;
            switch (opc) {
                case 0:
                case 3: res = a & imm; break;
                case 1: res = a | imm; break;
                case 2: res = a ^ imm; break;
            }
            res &= mask_width(width);
            if (opc == 3) {
                set_logic_flags(res, width);
            }
            setx(rd, res, width);
            return true;
        }

        // MOVN / MOVZ / MOVK
        if ((insn & 0x1F800000u) == 0x12800000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t opc = (insn >> 29) & 3;
            uint32_t hw = (insn >> 21) & 3;
            uint64_t imm16 = (insn >> 5) & 0xFFFF;
            size_t rd = insn & 31;
            if (opc == 1 || (!sf && hw != 0)) {
                return unsupported();
            }
            uint64_t shifted = imm16 << (hw * 16);
            uint64_t old = rd == 31 ? 0 : x[rd];
            uint64_t res = 0;
            switch (opc) {
                case 0: res = ~shifted; break;
                case 2: res = shifted; break;
                case 3: res = (old & ~(uint64_t(0xFFFF) << (hw * 16))) | shifted; break;
                default: return unsupported();
            }
            setx(rd, res, width);
            return true;
        }

        // SBFM / UBFM
        if ((insn & 0x1F800000u) == 0x13000000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t opc = (insn >> 29) & 3;
            uint32_t n = (insn >> 22) & 1;
            uint32_t immr = (insn >> 16) & 0x3F;
            uint32_t imms = (insn >> 10) & 0x3F;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            if (opc == 1 || opc == 3) {
                return unsupported();
            }
            if (sf && n != 1) {
                return unsupported();
            }
            if (!sf && (n != 0 || (immr & 0x20) != 0 || (imms & 0x20) != 0)) {
                return unsupported();
            }
            uint64_t wmask = 0, tmask = 0;
            if (!decode_bit_masks(n, imms, immr, false, width, wmask, tmask)) {
                return unsupported();
            }
            uint32_t r = sf ? immr : (immr & 31);
            uint64_t src = getx(rn, width);
            uint64_t bot = ror_value(src, r, width) & wmask;
            uint64_t res;
            if (opc == 2) {
                res = bot & tmask;
            } else {
                uint64_t sign_bit = (src >> imms) & 1;
                uint64_t top = sign_bit ? mask_width(width) : 0;
                res = ((top & ~tmask) | (bot & tmask)) & mask_width(width);
            }
            setx(rd, res, width);
            return true;
        }

        // CSEL / CSINC / CSINV / CSNEG
        if ((insn & 0x3FE00000u) == 0x1A800000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t op = (insn >> 30) & 1;
            size_t rm = (insn >> 16) & 31;
            uint32_t cond = (insn >> 12) & 0xF;
            uint32_t op2 = (insn >> 10) & 1;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint64_t res;
            if (cond_holds(cond)) {
                res = getx(rn, width);
            } else {
                uint64_t m = getx(rm, width);
                if (op == 0 && op2 == 0) {
                    res = m;
                } else if (op == 0 && op2 == 1) {
                    res = m + 1;
                } else if (op == 1 && op2 == 0) {
                    res = ~m;
                } else {
                    res = 0 - m;
                }
            }
            setx(rd, res, width);
            return true;
        }

        // MADD / MSUB
        if ((insn & 0x1F200000u) == 0x1B000000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            bool is_sub = ((insn >> 15) & 1) != 0;
            size_t rm = (insn >> 16) & 31;
            size_t ra = (insn >> 10) & 31;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint64_t a = getx(rn, width);
            uint64_t b = getx(rm, width);
            uint64_t c = getx(ra, width);
            uint64_t prod = (a * b) & mask_width(width);
            uint64_t res = (is_sub ? (c - prod) : (c + prod)) & mask_width(width);
            setx(rd, res, width);
            return true;
        }

        // UDIV / SDIV
        if ((insn & 0x7FE0FC00u) == 0x1AC00800u ||
            (insn & 0x7FE0FC00u) == 0x1AC00C00u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            bool is_signed = ((insn & 0x7FE0FC00u) == 0x1AC00C00u);
            size_t rm = (insn >> 16) & 31;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint64_t a = getx(rn, width);
            uint64_t b = getx(rm, width);
            uint64_t res = 0;
            if (b != 0) {
                if (is_signed) {
                    if (width == 64) {
                        int64_t sa = static_cast<int64_t>(a);
                        int64_t sb = static_cast<int64_t>(b);
                        res = (sa == INT64_MIN && sb == -1)
                                  ? a
                                  : static_cast<uint64_t>(sa / sb);
                    } else {
                        int32_t sa = static_cast<int32_t>(a);
                        int32_t sb = static_cast<int32_t>(b);
                        res = (sa == INT32_MIN && sb == -1)
                                  ? a
                                  : static_cast<uint32_t>(sa / sb);
                    }
                } else {
                    res = a / b;
                }
            }
            setx(rd, res, width);
            return true;
        }

        // LSLV / LSRV / ASRV / RORV
        if ((insn & 0x7FE0FC00u) == 0x1AC02000u ||
            (insn & 0x7FE0FC00u) == 0x1AC02400u ||
            (insn & 0x7FE0FC00u) == 0x1AC02800u ||
            (insn & 0x7FE0FC00u) == 0x1AC02C00u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t kind = (insn >> 10) & 0x3F;
            size_t rm = (insn >> 16) & 31;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint32_t amount = static_cast<uint32_t>(getx(rm, width)) & (width - 1);
            uint32_t shift_type = (kind - 8) & 3;
            uint64_t res = shift_value(getx(rn, width), shift_type, amount, width);
            setx(rd, res, width);
            return true;
        }

        // CLZ / CLS / RBIT / REV / REV16 / REV32
        if ((insn & 0x7FE00000u) == 0x5AC00000u) {
            bool sf = (insn >> 31) != 0;
            uint32_t width = sf ? 64 : 32;
            uint32_t opcode = (insn >> 10) & 0x3F;
            size_t rn = (insn >> 5) & 31;
            size_t rd = insn & 31;
            uint64_t v = getx(rn, width);
            uint64_t res = 0;
            switch (opcode) {
                case 0: // RBIT
                    for (uint32_t i = 0; i < width; ++i) {
                        res |= ((v >> i) & 1) << (width - 1 - i);
                    }
                    break;
                case 1: // REV16
                    for (uint32_t i = 0; i < width / 16; ++i) {
                        uint64_t half = (v >> (i * 16)) & 0xFFFF;
                        res |= (((half & 0xFF) << 8) | (half >> 8)) << (i * 16);
                    }
                    break;
                case 2: // REV32
                    for (uint32_t i = 0; i < width / 32; ++i) {
                        uint32_t word = static_cast<uint32_t>(v >> (i * 32));
                        res |= static_cast<uint64_t>(__builtin_bswap32(word)) << (i * 32);
                    }
                    break;
                case 3: // REV
                    res = width == 64 ? __builtin_bswap64(v)
                                      : __builtin_bswap32(static_cast<uint32_t>(v));
                    break;
                case 4: // CLZ
                    if (v == 0) {
                        res = width;
                    } else {
                        res = static_cast<uint64_t>(__builtin_clzll(v << (64 - width)));
                    }
                    break;
                case 5: // CLS
                    {
                        uint64_t sign = (v >> (width - 1)) & 1;
                        uint32_t count = 0;
                        for (int i = static_cast<int>(width) - 2; i >= 0; --i) {
                            if (((v >> i) & 1) == sign) {
                                ++count;
                            } else {
                                break;
                            }
                        }
                        res = count;
                    }
                    break;
                default:
                    return unsupported();
            }
            setx(rd, res, width);
            return true;
        }

        // Load/store register unsigned immediate / unscaled
        // Load/store exclusive, acquire, release
        if ((insn & 0x3F7F0000u) == 0x085F0000u) {
            return exec_load_exclusive(at_pc, insn);
        }
        if ((insn & 0x3F600000u) == 0x08000000u) {
            const uint32_t kind = (insn >> 10) & 0x3F;
            const uint32_t status = (insn >> 16) & 31;
            if (kind == 0x1F || (kind == 0x3F && status != 31)) {
                return exec_store_exclusive(at_pc, insn);
            }
            if (kind == 0x3F && status == 31) {
                return exec_store_release(at_pc, insn);
            }
        }
        if ((insn & 0x3A000000u) == 0x28000000u) {
            return exec_pair(at_pc, insn);
        }
        if ((insn & 0x3B000000u) == 0x39000000u) {
            return exec_ldr_imm(at_pc, insn, false);
        }
        if ((insn & 0x3B200000u) == 0x38000000u) {
            return exec_ldr_imm(at_pc, insn, true);
        }
        if ((insn & 0x3F200C00u) == 0x38200800u) {
            return exec_ldr_reg(at_pc, insn);
        }

        // LDR literal
        if ((insn & 0x3B000000u) == 0x18000000u) {
            uint32_t opc = (insn >> 30) & 3;
            bool is_vec = ((insn >> 26) & 1) != 0;
            size_t rt = insn & 31;
            uint64_t imm = sign_extend((insn >> 5) & 0x7FFFF, 19) << 2;
            uint64_t addr = at_pc + imm;
            if (is_vec) {
                uint8_t size;
                if (opc == 0) size = 4;
                else if (opc == 1) size = 8;
                else if (opc == 2) size = 16;
                else return unsupported();
                unsigned __int128 value = 0;
                if (!read_vec(at_pc, insn, addr, size, value)) {
                    return false;
                }
                if (rt < 32) {
                    v[rt] = value;
                }
            } else {
                if (opc == 0) {
                    uint64_t value = 0;
                    if (!read_raw(at_pc, insn, addr, 4, value)) return false;
                    setx(rt, value, 32);
                } else if (opc == 1) {
                    uint64_t value = 0;
                    if (!read_raw(at_pc, insn, addr, 8, value)) return false;
                    setx(rt, value, 64);
                } else if (opc == 2) {
                    uint64_t value = 0;
                    if (!read_raw(at_pc, insn, addr, 4, value)) return false;
                    setx(rt, sign_extend(value, 32), 64);
                } else if (rt != 31) {
                    return unsupported();
                }
            }
            return true;
        }

        return unsupported();
    }
};

} // namespace

std::string EmuError::str() const {
    char buf[160];
    switch (kind) {
        case EmuErrorKind::None:
            return "ok";
        case EmuErrorKind::Unsupported:
            std::snprintf(buf, sizeof(buf), "unsupported insn 0x%08x at 0x%llx", insn,
                          static_cast<unsigned long long>(pc));
            break;
        case EmuErrorKind::MemFault:
            std::snprintf(buf, sizeof(buf), "mem fault at 0x%llx (pc 0x%llx, insn 0x%08x)",
                          static_cast<unsigned long long>(target),
                          static_cast<unsigned long long>(pc), insn);
            break;
        case EmuErrorKind::BadTarget:
            std::snprintf(buf, sizeof(buf), "bad target 0x%llx (pc 0x%llx, insn 0x%08x)",
                          static_cast<unsigned long long>(target),
                          static_cast<unsigned long long>(pc), insn);
            break;
        case EmuErrorKind::StepLimit:
            std::snprintf(buf, sizeof(buf), "step limit at 0x%llx",
                          static_cast<unsigned long long>(pc));
            break;
        case EmuErrorKind::CallDepth:
            std::snprintf(buf, sizeof(buf), "call depth limit at 0x%llx",
                          static_cast<unsigned long long>(pc));
            break;
    }
    return buf;
}

std::string EmuError::context() const {
    std::string out;
    char buf[48];
    for (int i = 0; i < 31; ++i) {
        std::snprintf(buf, sizeof(buf), "x%d=%llX ", i,
                      static_cast<unsigned long long>(regs[i]));
        out += buf;
    }
    std::snprintf(buf, sizeof(buf), "sp=%llX trace=[",
                  static_cast<unsigned long long>(sp));
    out += buf;
    for (uint8_t i = 0; i < trace_count; ++i) {
        std::snprintf(buf, sizeof(buf), "%llX:%08X ",
                      static_cast<unsigned long long>(trace[i].pc), trace[i].insn);
        out += buf;
    }
    out += "]";
    return out;
}

EmuResult emulate(const Memory &mem, uint64_t entry, const std::vector<uint64_t> &args,
                  const std::vector<std::pair<uint64_t, uint64_t>> &exec,
                  uint32_t max_steps) {
    EmuResult result;
    Cpu cpu(mem, exec, max_steps);
    if (!cpu.run(entry, args)) {
        result.ok = false;
        result.error = cpu.error;
        return result;
    }
    result.ok = true;
    result.error = EmuError{};
    result.out.x0 = cpu.x[0];
    uint32_t s0bits = static_cast<uint32_t>(cpu.v[0] & 0xFFFFFFFFu);
    uint64_t d0bits = static_cast<uint64_t>(cpu.v[0] & 0xFFFFFFFFFFFFFFFFull);
    std::memcpy(&result.out.s0, &s0bits, sizeof(s0bits));
    std::memcpy(&result.out.d0, &d0bits, sizeof(d0bits));
    result.out.reads = std::move(cpu.reads);
    result.out.steps = cpu.steps;
    return result;
}

bool decode_bit_masks(uint32_t n, uint32_t imms, uint32_t immr, bool immediate,
                      uint32_t width, uint64_t &wmask, uint64_t &tmask) {
    uint32_t combined = ((n & 1) << 6) | ((~imms) & 0x3F);
    if (combined <= 1) {
        return false;
    }
    int len = 31 - __builtin_clz(combined);
    if (len < 1 || (1u << len) > width) {
        return false;
    }
    uint32_t levels = (1u << len) - 1;
    if (immediate && (imms & levels) == levels) {
        return false;
    }
    uint32_t s = imms & levels;
    uint32_t r = immr & levels;
    uint32_t diff = (s - r) & 0x3F;
    uint32_t d = diff & levels;
    uint32_t esize = 1u << len;
    uint64_t welem = ones(s + 1);
    uint64_t telem = ones(d + 1);
    wmask = replicate(ror_value(welem, r, esize), esize, width);
    tmask = replicate(telem, esize, width);
    return true;
}

} // namespace esp
