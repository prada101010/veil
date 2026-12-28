#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/aim.hpp"
#include "core/arm64.hpp"
#include "core/esp.hpp"
#include "core/game.hpp"
#include "core/transform.hpp"

namespace {

using namespace esp;

int g_failures = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

class FakeMem : public Memory {
public:
    void put(uint64_t addr, const void *data, size_t len) {
        const auto *p = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < len; ++i) {
            bytes_[addr + i] = p[i];
        }
    }

    void put_u32(uint64_t addr, uint32_t v) { put(addr, &v, sizeof(v)); }
    void put_i32(uint64_t addr, int32_t v) { put(addr, &v, sizeof(v)); }
    void put_u64(uint64_t addr, uint64_t v) { put(addr, &v, sizeof(v)); }
    void put_f32(uint64_t addr, float v) { put(addr, &v, sizeof(v)); }

    void put_insn(uint64_t addr, uint32_t insn) {
        uint8_t b[4] = {
            static_cast<uint8_t>(insn & 0xFF),
            static_cast<uint8_t>((insn >> 8) & 0xFF),
            static_cast<uint8_t>((insn >> 16) & 0xFF),
            static_cast<uint8_t>((insn >> 24) & 0xFF),
        };
        put(addr, b, sizeof(b));
    }

    bool read(uint64_t addr, void *buf, size_t len) const override {
        if (addr > UINT64_MAX - len) {
            return false;
        }
        auto *out = static_cast<uint8_t *>(buf);
        for (size_t i = 0; i < len; ++i) {
            auto it = bytes_.find(addr + i);
            if (it == bytes_.end()) {
                return false;
            }
            out[i] = it->second;
        }
        return true;
    }

private:
    std::map<uint64_t, uint8_t> bytes_;
};

void test_emulator() {
    FakeMem mem;
    const std::vector<std::pair<uint64_t, uint64_t>> exec = {{0x1000, 0x1300}};

    // ldr x0, [x0, #0x510]; ret
    mem.put_u64(0x2510, 0x1122334455667788ULL);
    mem.put_insn(0x1000, 0xF9428800u);
    mem.put_insn(0x1004, 0xD65F03C0u);
    EmuResult result = emulate(mem, 0x1000, {0x2000}, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x1122334455667788ULL);
    CHECK(result.out.reads.size() == 1);
    CHECK(result.out.reads[0].addr == 0x2510);
    CHECK(result.out.reads[0].size == 8);

    // movz x0, #0x1234; movk x0, #0x5678, lsl #16; ret
    mem.put_insn(0x1010, 0xD2800000u | (0x1234u << 5));
    mem.put_insn(0x1014, 0xF2800000u | (1u << 21) | (0x5678u << 5));
    mem.put_insn(0x1018, 0xD65F03C0u);
    result = emulate(mem, 0x1010, {}, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x56781234ULL);

    // str x0, [x1] is shadowed inside the emulator and never mutates process memory.
    mem.put_u64(0x5000, 0xDEADBEEFCAFEBABEULL);
    mem.put_insn(0x1020, 0xF9000020u); // str x0, [x1]
    mem.put_insn(0x1024, 0xF9400020u); // ldr x0, [x1]
    mem.put_insn(0x1028, 0xD65F03C0u); // ret
    result = emulate(mem, 0x1020, {0x1111222233334444ULL, 0x5000}, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x1111222233334444ULL);
    uint64_t original = 0;
    CHECK(mem.read(0x5000, &original, sizeof(original)));
    CHECK(original == 0xDEADBEEFCAFEBABEULL);

    // A store to a low invalid address still faults.
    mem.put_insn(0x102C, 0xF9000020u); // str x0, [x1]
    result = emulate(mem, 0x102C, {0x1111, 0x0}, exec, 64);
    CHECK(!result.ok);
    CHECK(result.error.kind == EmuErrorKind::MemFault);

    // Standard function prologue/epilogue must use the emulator's private stack.
    mem.put_insn(0x1040, 0xA9BF7BFDu); // stp x29, x30, [sp, #-16]!
    mem.put_insn(0x1044, 0x910003FDu); // add x29, sp, #0
    mem.put_insn(0x1048, 0xA8C17BFDu); // ldp x29, x30, [sp], #16
    mem.put_insn(0x104C, 0xD65F03C0u); // ret
    result = emulate(mem, 0x1040, {}, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.reads.empty());

    // A getter may save LR with STUR and restore it with LDUR on SP.
    mem.put_insn(0x1050, 0xF81F0FFEu); // stur x30, [sp, #-16]
    mem.put_insn(0x1054, 0xF85F03FEu); // ldur x30, [sp, #-16]
    mem.put_insn(0x1058, 0xD65F03C0u); // ret
    result = emulate(mem, 0x1050, {}, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.reads.empty());

    // The affected helper uses STP with a positive SP-relative offset.
    mem.put_insn(0x1060, 0xA90157F6u); // stp x22, x21, [sp, #16]
    mem.put_insn(0x1064, 0xD65F03C0u);
    result = emulate(mem, 0x1060, {}, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.reads.empty());

    // LDAXR X0, [X19] is a read for getter emulation; its acquire bit is inert.
    mem.put_u64(0x3000, 0x8877665544332211ULL);
    mem.put_insn(0x1070, 0xC85FFE60u);
    mem.put_insn(0x1074, 0xD65F03C0u);
    std::vector<uint64_t> regs(20);
    regs[19] = 0x3000;
    result = emulate(mem, 0x1070, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x8877665544332211ULL);
    CHECK(result.out.reads.size() == 1);

    // STXR is shadowed inside the emulator; it must not mutate supplied memory.
    mem.put_u64(0x3010, 0x1111222233334444ULL);
    mem.put_insn(0x1080, 0xC808FE60u); // stxr w8, x0, [x19]
    mem.put_insn(0x1084, 0xC85FFE60u); // ldaxr x0, [x19]
    mem.put_insn(0x1088, 0xD65F03C0u);
    regs[0] = 0xAABBCCDDEEFF0011ULL;
    regs[19] = 0x3010;
    result = emulate(mem, 0x1080, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0xAABBCCDDEEFF0011ULL);
    uint64_t unchanged = 0;
    CHECK(mem.read(0x3010, &unchanged, sizeof(unchanged)));
    CHECK(unchanged == 0x1111222233334444ULL);

    // A fully shadowed address needs no backing memory read.
    mem.put_insn(0x1090, 0xC808FE60u);
    mem.put_insn(0x1094, 0xC85FFE60u);
    mem.put_insn(0x1098, 0xD65F03C0u);
    regs[0] = 0x1020304050607080ULL;
    regs[19] = 0x4010;
    result = emulate(mem, 0x1090, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x1020304050607080ULL);

    // DMB ISH has no effect in the single-threaded getter emulator.
    mem.put_insn(0x10A0, 0xD5033BBFu);
    mem.put_insn(0x10A4, 0xD65F03C0u);
    result = emulate(mem, 0x10A0, {}, exec, 64);
    CHECK(result.ok);

    // LDRB W11, [X9, X8] from the helper log uses a register offset.
    mem.put_u64(0x3020, 0x77665544332211AAULL);
    mem.put_insn(0x10B0, 0x3868692Bu); // ldrb w11, [x9, x8, lsl #0]
    mem.put_insn(0x10B4, 0xD65F03C0u);
    regs.assign(20, 0);
    regs[9] = 0x3020;
    regs[8] = 0x7;
    result = emulate(mem, 0x10B0, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.reads.size() == 1);
    CHECK(result.out.reads[0].value == 0x77);
    CHECK(result.out.reads[0].addr == 0x3027);

    // Scaled register offset: LDR W0, [X1, X2, LSL #2].
    mem.put_u64(0x3040, 0x8877665544332211ULL);
    mem.put_insn(0x10C0, 0xB8627820u); // ldr w0, [x1, x2, lsl #2]
    mem.put_insn(0x10C4, 0xD65F03C0u);
    regs.assign(20, 0);
    regs[1] = 0x3040;
    regs[2] = 1;
    result = emulate(mem, 0x10C0, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x88776655ULL);
    CHECK(result.out.reads[0].addr == 0x3044);

    // The helper fault instruction: LDR X20, [X21, W0, SXTW #3].
    mem.put_u64(0x6000 + 0x8bc3ULL * 8, 0x123456789ABCDEF0ULL);
    mem.put_insn(0x10D0, 0xF860DAB4u); // ldr x20, [x21, w0, sxtw #3]
    mem.put_insn(0x10D4, 0xAA1403E0u); // mov x0, x20
    mem.put_insn(0x10D8, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[21] = 0x6000;
    regs[0] = 0x8bc3;
    result = emulate(mem, 0x10D0, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x123456789ABCDEF0ULL);
    CHECK(result.out.reads.size() == 1);
    CHECK(result.out.reads[0].addr == 0x6000 + 0x8bc3ULL * 8);

    // Post-index load updates its base register.
    mem.put_u64(0x3100, 0xAAAAAAAABBBBBBBBULL);
    mem.put_u64(0x3110, 0xCCCCCCCCDDDDDDDDULL);
    mem.put_insn(0x10E0, 0xF8410420u); // ldr x0, [x1], #16
    mem.put_insn(0x10E4, 0xF9400020u); // ldr x0, [x1]
    mem.put_insn(0x10E8, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[1] = 0x3100;
    result = emulate(mem, 0x10E0, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0xCCCCCCCCDDDDDDDDULL);
    CHECK(result.out.reads.size() == 2);
    CHECK(result.out.reads[0].addr == 0x3100);
    CHECK(result.out.reads[1].addr == 0x3110);

    // Pre-index store updates its base and shadows the stored value.
    mem.put_insn(0x10F0, 0xF8010C20u); // str x0, [x1, #16]!
    mem.put_insn(0x10F4, 0xF9400020u); // ldr x0, [x1]
    mem.put_insn(0x10F8, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[0] = 0x0102030405060708ULL;
    regs[1] = 0x4FF0;
    result = emulate(mem, 0x10F0, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x0102030405060708ULL);

    // Post-index store updates its base and shadows the stored value.
    mem.put_insn(0x1100, 0xF8010420u); // str x0, [x1], #16
    mem.put_insn(0x1104, 0xF85F0020u); // ldur x0, [x1, #-16]
    mem.put_insn(0x1108, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[0] = 0x0A0B0C0D0E0F1011ULL;
    regs[1] = 0x4FE0;
    result = emulate(mem, 0x1100, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x0A0B0C0D0E0F1011ULL);

    // No-allocate pair store uses its signed offset too.
    mem.put_insn(0x1110, 0xA8010440u); // stnp x0, x1, [x2, #16]
    mem.put_insn(0x1114, 0xF9400840u); // ldr x0, [x2, #16]
    mem.put_insn(0x1118, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[0] = 0x5555666677778888ULL;
    regs[1] = 0x9999AAAABBBBCCCCULL;
    regs[2] = 0x4F00;
    result = emulate(mem, 0x1110, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x5555666677778888ULL);

    // Release store and acquire load are shadowed reads/writes.
    mem.put_insn(0x1120, 0xC89FFC20u); // stlr x0, [x1]
    mem.put_insn(0x1124, 0xC8DFFC20u); // ldar x0, [x1]
    mem.put_insn(0x1128, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[0] = 0x13579BDF2468ACE0ULL;
    regs[1] = 0x4F10;
    result = emulate(mem, 0x1120, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x13579BDF2468ACE0ULL);

    // Byte exclusive load supports sub-word sizes.
    mem.put_u64(0x3120, 0x1122334455667788ULL);
    mem.put_insn(0x1130, 0x085F7C20u); // ldxrb w0, [x1]
    mem.put_insn(0x1134, 0xD65F03C0u); // ret
    regs.assign(31, 0);
    regs[1] = 0x3120;
    result = emulate(mem, 0x1130, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x88);

    // Extended register add, multiply-add, divide, BIC, variable shift, CLZ and REV.
    mem.put_insn(0x1140, 0x8B22CC20u); // add x0, x1, w2, sxtw #3
    mem.put_insn(0x1144, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 0x100;
    regs[2] = 3;
    result = emulate(mem, 0x1140, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x118);
    regs[2] = 0xFFFFFFFFu;
    result = emulate(mem, 0x1140, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x100 - 8);

    mem.put_insn(0x1150, 0x9B020C20u); // madd x0, x1, x2, x3
    mem.put_insn(0x1154, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 5;
    regs[2] = 7;
    regs[3] = 11;
    result = emulate(mem, 0x1150, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 46);

    mem.put_insn(0x1160, 0x9AC20820u); // udiv x0, x1, x2
    mem.put_insn(0x1164, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 100;
    regs[2] = 7;
    result = emulate(mem, 0x1160, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 14);

    mem.put_insn(0x1170, 0x8A220020u); // bic x0, x1, x2
    mem.put_insn(0x1174, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 0xF0F0;
    regs[2] = 0x0FF0;
    result = emulate(mem, 0x1170, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0xF000);

    mem.put_insn(0x1180, 0x9AC22020u); // lsl x0, x1, x2
    mem.put_insn(0x1184, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 1;
    regs[2] = 5;
    result = emulate(mem, 0x1180, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 32);

    mem.put_insn(0x1190, 0xDAC01020u); // clz x0, x1
    mem.put_insn(0x1194, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 0x0001000000000000ULL;
    result = emulate(mem, 0x1190, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 15);

    mem.put_insn(0x11A0, 0xDAC00C20u); // rev x0, x1
    mem.put_insn(0x11A4, 0xD65F03C0u);
    regs.assign(31, 0);
    regs[1] = 0x0102030405060708ULL;
    result = emulate(mem, 0x11A0, regs, exec, 64);
    CHECK(result.ok);
    CHECK(result.out.x0 == 0x0807060504030201ULL);

    // Step limit.
    mem.put_insn(0x1030, 0x14000000u); // b 0x1030
    result = emulate(mem, 0x1030, {}, exec, 8);
    CHECK(!result.ok);
    CHECK(result.error.kind == EmuErrorKind::StepLimit);
}

void test_lib_instance_grouping() {
    const std::vector<MapRange> maps = {
        {0x10000000, 0x10010000, 0, false},
        {0x13089000, 0x1a16f000, 0x3085000, true},
        {0x1af20000, 0x1af24000, 0xacc8000, true},
        {0x20000000, 0x20010000, 0, false},
        {0x23089000, 0x2a16f000, 0x3085000, true},
        {0x2af20000, 0x2af24000, 0xacc8000, true},
    };
    auto groups = group_lib_instances(maps, {0x10000000, 0x20000000});
    CHECK(groups.size() == 2);
    CHECK(groups[0].size() == 3);
    CHECK(groups[1].size() == 3);
    if (groups[0].size() == 3) {
        CHECK(groups[0][2].start == 0x1af20000);
        CHECK(groups[0][2].offset == 0xacc8000);
    }
    if (groups[1].size() == 3) {
        CHECK(groups[1][2].start == 0x2af20000);
    }
}

void test_transform_hierarchy() {
    FakeMem mem;
    const uint64_t root = 0x3000;
    const uint64_t child = 0x4000;
    const uint64_t state = 0x5000;
    const uint64_t nodes = 0x6000;
    const uint64_t parents = 0x7000;
    const uint64_t managed = 0x8000;

    mem.put_u64(root + UNITY_202X_LAYOUT.state_ptr, state);
    mem.put_i32(root + UNITY_202X_LAYOUT.index, 0);
    mem.put_u64(child + UNITY_202X_LAYOUT.state_ptr, state);
    mem.put_i32(child + UNITY_202X_LAYOUT.index, 1);

    mem.put_u64(state + UNITY_202X_LAYOUT.state_node_data, nodes);
    mem.put_u64(state + UNITY_202X_LAYOUT.state_parent_indices, parents);

    // Root node: translation (10,0,0), rotation 90deg around Y, scale (2,1,1).
    mem.put_f32(nodes + 0, 10.0f);
    mem.put_f32(nodes + 4, 0.0f);
    mem.put_f32(nodes + 8, 0.0f);
    mem.put_f32(nodes + 12, 0.0f);
    mem.put_f32(nodes + 16, 0.0f);
    mem.put_f32(nodes + 20, 0.70710678f);
    mem.put_f32(nodes + 24, 0.0f);
    mem.put_f32(nodes + 28, 0.70710678f);
    mem.put_f32(nodes + 32, 2.0f);
    mem.put_f32(nodes + 36, 1.0f);
    mem.put_f32(nodes + 40, 1.0f);
    mem.put_f32(nodes + 44, 0.0f);

    // Child node: translation (1,0,0), identity rotation, unit scale.
    const uint64_t n1 = nodes + 0x30;
    mem.put_f32(n1 + 0, 1.0f);
    mem.put_f32(n1 + 4, 0.0f);
    mem.put_f32(n1 + 8, 0.0f);
    mem.put_f32(n1 + 12, 0.0f);
    mem.put_f32(n1 + 16, 0.0f);
    mem.put_f32(n1 + 20, 0.0f);
    mem.put_f32(n1 + 24, 0.0f);
    mem.put_f32(n1 + 28, 1.0f);
    mem.put_f32(n1 + 32, 1.0f);
    mem.put_f32(n1 + 36, 1.0f);
    mem.put_f32(n1 + 40, 1.0f);
    mem.put_f32(n1 + 44, 0.0f);

    mem.put_i32(parents + 0, -1);
    mem.put_i32(parents + 4, 0);
    mem.put_u64(managed + 0x10, child);

    auto native = managed_to_native(mem, managed);
    CHECK(native.has_value());
    CHECK(*native == child);

    TransformReader reader;
    auto pos = reader.world_position(mem, child);
    CHECK(pos.has_value());
    if (pos) {
        CHECK(std::fabs(pos->x - 10.0f) < 1e-3f);
        CHECK(std::fabs(pos->y - 0.0f) < 1e-3f);
        CHECK(std::fabs(pos->z + 2.0f) < 1e-3f);
    }
    CHECK(std::string(reader.layout_name()) == "unity-202x");

    // Unity 6 layout: state pointer at +0x28 and index at +0x30.
    FakeMem mem6;
    const uint64_t native6 = 0x3100;
    const uint64_t state6 = 0x5100;
    const uint64_t nodes6 = 0x6100;
    const uint64_t parents6 = 0x7100;
    mem6.put_u64(native6 + UNITY_6_LAYOUT.state_ptr, state6);
    mem6.put_i32(native6 + UNITY_6_LAYOUT.index, 0);
    mem6.put_u64(state6 + UNITY_6_LAYOUT.state_node_data, nodes6);
    mem6.put_u64(state6 + UNITY_6_LAYOUT.state_parent_indices, parents6);
    mem6.put_f32(nodes6 + 0, 1.5f);
    mem6.put_f32(nodes6 + 4, -2.0f);
    mem6.put_f32(nodes6 + 8, 7.0f);
    mem6.put_f32(nodes6 + 12, 0.0f);
    mem6.put_f32(nodes6 + 16, 0.0f);
    mem6.put_f32(nodes6 + 20, 0.0f);
    mem6.put_f32(nodes6 + 24, 0.0f);
    mem6.put_f32(nodes6 + 28, 1.0f);
    mem6.put_f32(nodes6 + 32, 1.0f);
    mem6.put_f32(nodes6 + 36, 1.0f);
    mem6.put_f32(nodes6 + 40, 1.0f);
    mem6.put_f32(nodes6 + 44, 0.0f);
    mem6.put_i32(parents6 + 0, -1);

    TransformReader reader6;
    auto pos6 = reader6.world_position(mem6, native6);
    CHECK(pos6.has_value());
    if (pos6) {
        CHECK(std::fabs(pos6->x - 1.5f) < 1e-4f);
        CHECK(std::fabs(pos6->y + 2.0f) < 1e-4f);
        CHECK(std::fabs(pos6->z - 7.0f) < 1e-4f);
    }
    CHECK(std::string(reader6.layout_name()) == "unity-6");
}

void test_projection() {
    float identity_proj[16] = {};
    identity_proj[0] = 1.0f;
    identity_proj[5] = 1.0f;
    identity_proj[10] = 1.0f;
    identity_proj[11] = 1.0f;
    identity_proj[15] = 0.0f;
    CHECK(valid_view_proj(identity_proj));

    ProjectedPoint out;
    CHECK(project_world(identity_proj, {0.0f, 0.0f, 10.0f}, 1920.0f, 1080.0f, out));
    CHECK(std::fabs(out.x - 960.0f) < 0.01f);
    CHECK(std::fabs(out.y - 540.0f) < 0.01f);
    CHECK(std::fabs(out.clip_w - 10.0f) < 0.01f);

    CHECK(project_world(identity_proj, {1.0f, 1.0f, 10.0f}, 1920.0f, 1080.0f, out));
    CHECK(std::fabs(out.x - 1056.0f) < 0.01f);
    CHECK(std::fabs(out.y - 486.0f) < 0.01f);

    CHECK(!project_world(identity_proj, {0.0f, 0.0f, 0.0f}, 1920.0f, 1080.0f, out));

    float bad[16] = {};
    bad[0] = 1.0f;
    bad[11] = 1.0f;
    bad[15] = 1.0f;
    CHECK(!valid_view_proj(bad));
    bad[15] = 0.0f;
    bad[11] = 0.0f;
    CHECK(!valid_view_proj(bad));
    bad[11] = 1.0f;
    bad[0] = NAN;
    CHECK(!valid_view_proj(bad));
}

void test_il2cpp_string() {
    FakeMem mem;
    const uint64_t str = 0x9000;
    const char *text = "Hello";
    int32_t len = 5;
    mem.put_u32(str + 0x10, static_cast<uint32_t>(len));
    for (int i = 0; i < len; ++i) {
        uint8_t pair[2] = {static_cast<uint8_t>(text[i]), 0};
        mem.put(str + 0x14 + static_cast<uint64_t>(i) * 2, pair, 2);
    }
    auto out = read_il2cpp_string(mem, str);
    CHECK(out.has_value());
    CHECK(out.value_or("") == "Hello");

    // Overlong strings are rejected.
    FakeMem huge;
    huge.put_u32(0x9000 + 0x10, 97);
    CHECK(!read_il2cpp_string(huge, 0x9000).has_value());

    // Misaligned pointer is rejected.
    CHECK(!read_il2cpp_string(mem, str + 2).has_value());

    // Control characters are rejected.
    FakeMem ctrl;
    ctrl.put_u32(0x9100 + 0x10, 1);
    uint8_t bad_pair[2] = {0x01, 0};
    ctrl.put(0x9100 + 0x14, bad_pair, 2);
    CHECK(!read_il2cpp_string(ctrl, 0x9100).has_value());
}

void test_bitarray_and_launcher() {
    BitArrayBool b;
    b.mode = 0;
    b.value = UINT32_MAX;
    CHECK(b.eval().value_or(false));
    b.value = 0;
    CHECK(!b.eval().value_or(true));
    b.mode = 1;
    b.value = 5;
    CHECK(b.eval().value_or(false));
    b.mode = 2;
    CHECK(!b.eval().has_value());

    std::string component;
    const std::string output =
        "priority=0 preferredOrder=0 match=0x108000 specificIndex=-1 isDefault=true\n"
        "com.dts.freefireth/com.dts.freefireth.FFMainActivity\n";
    CHECK(parse_launcher_component(output, component));
    CHECK(component == "com.dts.freefireth/com.dts.freefireth.FFMainActivity");

    const std::string wrong = "com.other.game/com.other.MainActivity\n";
    CHECK(!parse_launcher_component(wrong, component));
}

void test_look_rotation() {
    const Vec3 up{0.0f, 1.0f, 0.0f};
    auto identity = Quat::look_rotation({0.0f, 0.0f, 1.0f}, up);
    CHECK(identity.has_value());
    if (identity) {
        Vec3 f = identity->forward();
        CHECK(std::fabs(f.x) < 1e-4f && std::fabs(f.y) < 1e-4f && std::fabs(f.z - 1.0f) < 1e-4f);
    }
    const Vec3 dirs[] = {{1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f},
                         {0.0f, 0.5f, 0.8660254f}, {0.0f, -1.0f, 0.0f}};
    for (const Vec3 &raw : dirs) {
        auto unit = raw.normalized();
        CHECK(unit.has_value());
        if (!unit) continue;
        const Vec3 up_for_dir = std::fabs(unit->y) > 0.99f ? Vec3{0.0f, 0.0f, 1.0f} : up;
        auto q = Quat::look_rotation(*unit, up_for_dir);
        CHECK(q.has_value());
        if (!q) continue;
        Vec3 f = q->forward();
        CHECK(std::fabs(f.x - unit->x) < 1e-4f);
        CHECK(std::fabs(f.y - unit->y) < 1e-4f);
        CHECK(std::fabs(f.z - unit->z) < 1e-4f);
        CHECK(std::fabs(q->length() - 1.0f) < 1e-4f);
    }
    CHECK(!Quat::look_rotation({0.0f, 0.0f, 0.0f}, up).has_value());
    CHECK(!Quat::look_rotation({0.0f, 1.0f, 0.0f}, up).has_value());
}

void test_hit_parts() {
    CHECK(HIT_PART_COUNT == 19);
    std::set<std::string> ids;
    std::set<std::string> labels;
    for (int i = 0; i < HIT_PART_COUNT; ++i) {
        HitPart part = hit_part_at(i);
        CHECK(static_cast<int>(part) == i);
        const char *id = hit_part_id(part);
        const char *label = hit_part_label(part);
        CHECK(id != nullptr && *id != '\0');
        CHECK(label != nullptr && *label != '\0');
        ids.insert(id);
        labels.insert(label);
    }
    CHECK(ids.size() == HIT_PART_COUNT);
    CHECK(labels.size() == HIT_PART_COUNT);
    CHECK(std::string(hit_part_id(HitPart::Head)) == "head");
    CHECK(std::string(hit_part_id(HitPart::LeftClav)) == "left_clav");
    CHECK(std::string(hit_part_id(HitPart::RightClav)) == "right_clav");
    CHECK(std::string(hit_part_id(HitPart::WeakPoint)) == "weakpoint");
    CHECK(hit_part_at(-1) == HitPart::Head);
    CHECK(hit_part_at(HIT_PART_COUNT) == HitPart::Head);
}

void test_fire_tracker() {
    using namespace std::chrono;
    const FireClock::time_point t0 = FireClock::time_point{} + seconds(10);

    FireSnapshot a;
    a.last_fire_btn_down_time = 1.0f;
    a.is_prepare_attack = false;
    FireTracker tracker(milliseconds(250));
    CHECK(!tracker.update(a, t0));
    CHECK(tracker.last_delta().empty());

    FireSnapshot b = a;
    b.last_fire_btn_down_time = 1.5f;
    CHECK(tracker.update(b, t0 + milliseconds(100)));
    CHECK(tracker.armed(t0 + milliseconds(349)));
    CHECK(!tracker.armed(t0 + milliseconds(350)));
    CHECK(tracker.last_delta().changed.size() == 1);

    FireSnapshot prep = b;
    prep.is_prepare_attack = true;
    CHECK(tracker.update(prep, t0 + milliseconds(500)));
    CHECK(tracker.last_delta().prepare_attack);
    CHECK(tracker.armed(t0 + milliseconds(700)));

    FireSnapshot counters = b;
    counters.aim_count = 7;
    counters.call_set_aim_rotation_count = 9;
    CHECK(!tracker.update(counters, t0 + milliseconds(800)));
    CHECK(tracker.last_delta().empty());

    FireTracker first(milliseconds(250));
    CHECK(!first.update(a, t0));
    FireSnapshot only_prep = a;
    only_prep.is_prepare_attack = true;
    CHECK(first.update(only_prep, t0 + milliseconds(50)));
    CHECK(first.last_delta().changed.empty());
    CHECK(first.armed(t0 + milliseconds(50 + 249)));
    CHECK(!first.armed(t0 + milliseconds(50 + 250)));
    first.reset();
    CHECK(!first.armed(t0 + milliseconds(60)));
    CHECK(!first.has_prev());

    FireSnapshot nan_a = a;
    nan_a.last_smart_fire_time = std::nanf("");
    FireSnapshot nan_b = a;
    nan_b.last_smart_fire_time = INFINITY;
    CHECK(diff_fire(nan_a, nan_b).empty());
    FireSnapshot missing;
    CHECK(diff_fire(nan_a, missing).empty());
}

} // namespace

int main() {
    test_emulator();
    test_lib_instance_grouping();
    test_transform_hierarchy();
    test_projection();
    test_il2cpp_string();
    test_bitarray_and_launcher();
    test_look_rotation();
    test_hit_parts();
    test_fire_tracker();
    if (g_failures == 0) {
        std::printf("all core tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed\n", g_failures);
    return 1;
}
