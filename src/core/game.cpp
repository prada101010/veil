#include "core/game.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <set>
#include <sys/wait.h>
#include <unistd.h>

namespace esp {

namespace {

constexpr uint64_t OFF_LIST_ITEMS = 0x10;
constexpr uint64_t OFF_LIST_SIZE = 0x18;
constexpr uint64_t OFF_HASHSET_SLOTS = 0x18;
constexpr uint64_t OFF_HASHSET_COUNT = 0x20;
constexpr uint64_t OFF_HASHSET_LAST_INDEX = 0x28;
constexpr uint64_t HASHSET_SLOT_STRIDE = 16;
constexpr uint64_t HASHSET_SLOT_VALUE = 8;
constexpr uint64_t OFF_BITARRAY_VALUE = 0x10;
constexpr uint64_t OFF_BITARRAY_INITIAL = 0x14;
constexpr uint64_t OFF_BITARRAY_MODE = 0x18;
constexpr size_t MAX_COLLECTION_ENTRIES = 4096;
constexpr uint32_t MAX_PLAYER_METHOD_STEPS = 4096;
constexpr uint32_t MAX_STATIC_METHOD_STEPS = 200000;
constexpr uint32_t MAX_WEAPON_NAME_STEPS = 20000;

std::string fmt(const char *format, ...) {
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    int n = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    std::string out;
    if (n > 0) {
        out.resize(static_cast<size_t>(n) + 1);
        std::vsnprintf(out.data(), out.size(), format, args);
        out.resize(static_cast<size_t>(n));
    }
    va_end(args);
    return out;
}

std::optional<uint8_t> mem_u8(const Memory &mem, uint64_t addr) {
    uint8_t v = 0;
    if (!mem.read(addr, &v, sizeof(v))) {
        return std::nullopt;
    }
    return v;
}

std::optional<uint16_t> mem_u16(const Memory &mem, uint64_t addr) {
    uint8_t b[2]{};
    if (!mem.read(addr, b, sizeof(b))) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(static_cast<uint16_t>(b[0]) |
                                 (static_cast<uint16_t>(b[1]) << 8));
}

std::optional<uint32_t> mem_u32(const Memory &mem, uint64_t addr) {
    uint8_t b[4]{};
    if (!mem.read(addr, b, sizeof(b))) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
           (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
}

std::optional<int32_t> mem_i32(const Memory &mem, uint64_t addr) {
    auto v = mem_u32(mem, addr);
    if (!v) {
        return std::nullopt;
    }
    return static_cast<int32_t>(*v);
}

std::optional<uint64_t> mem_u64(const Memory &mem, uint64_t addr) {
    uint8_t b[8]{};
    if (!mem.read(addr, b, sizeof(b))) {
        return std::nullopt;
    }
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(b[i]) << (i * 8);
    }
    return v;
}

std::optional<bool> emu_bool(const ProcessMem &mem, uint64_t rva, uint64_t player,
                             std::vector<std::string> &notes) {
    EmuOutcome out;
    std::string err;
    if (!call_method(mem, rva, {player}, MAX_PLAYER_METHOD_STEPS, out, &err)) {
        notes.push_back(err);
        return std::nullopt;
    }
    return (out.x0 & 0xFF) != 0;
}

std::optional<int32_t> emu_i32(const ProcessMem &mem, uint64_t rva, uint64_t player,
                               std::vector<std::string> &notes) {
    EmuOutcome out;
    std::string err;
    if (!call_method(mem, rva, {player}, MAX_PLAYER_METHOD_STEPS, out, &err)) {
        notes.push_back(err);
        return std::nullopt;
    }
    return static_cast<int32_t>(static_cast<uint32_t>(out.x0));
}

std::optional<size_t> bounded_count(int32_t size, uint64_t array_len) {
    if (size <= 0 || array_len == 0) {
        return std::nullopt;
    }
    uint64_t s = static_cast<uint64_t>(size);
    uint64_t len = std::min<uint64_t>(array_len, SIZE_MAX);
    return static_cast<size_t>(std::min<uint64_t>(std::min(s, len), MAX_COLLECTION_ENTRIES));
}

void push_unique_player(const Memory &mem, std::vector<uint64_t> &out, uint64_t player) {
    if (!player_is_plausible(mem, player)) {
        return;
    }
    if (std::find(out.begin(), out.end(), player) == out.end()) {
        out.push_back(player);
    }
}

void push_unique_ai(std::vector<uint64_t> &out, uint64_t pawn) {
    if (!is_user_ptr(pawn)) {
        return;
    }
    if (std::find(out.begin(), out.end(), pawn) == out.end()) {
        out.push_back(pawn);
    }
}

void collect_list(const Memory &mem, uint64_t list, const std::string &label,
                  std::vector<uint64_t> &out, std::vector<std::string> &notes) {
    if (!is_user_ptr(list)) {
        notes.push_back(label + ": pointer list invalid");
        return;
    }
    auto items = mem_u64(mem, list + OFF_LIST_ITEMS);
    auto size = mem_i32(mem, list + OFF_LIST_SIZE);
    if (!items) {
        notes.push_back(label + ": gagal baca _items");
        return;
    }
    if (!size) {
        notes.push_back(label + ": gagal baca _size");
        return;
    }
    if (!is_user_ptr(*items)) {
        if (*size > 0) {
            notes.push_back(fmt("%s: _items invalid (size=%d)", label.c_str(), *size));
        }
        return;
    }
    auto array_len = mem_i32(mem, *items + OFF_ARRAY_LENGTH);
    if (!array_len) {
        notes.push_back(label + ": gagal baca array length");
        return;
    }
    auto n = bounded_count(*size, *array_len > 0 ? static_cast<uint64_t>(*array_len) : 0);
    if (!n) {
        notes.push_back(fmt("%s: kosong/ukuran invalid (size=%d len=%d)", label.c_str(), *size,
                            *array_len));
        return;
    }
    size_t before = out.size();
    size_t read_count = 0;
    for (size_t i = 0; i < *n; ++i) {
        auto ptr = mem_u64(mem, *items + OFF_ARRAY_DATA + static_cast<uint64_t>(i) * 8);
        if (!ptr) {
            break;
        }
        ++read_count;
        push_unique_player(mem, out, *ptr);
    }
    notes.push_back(fmt("%s: size=%d len=%d read=%zu +%zu", label.c_str(), *size, *array_len,
                        read_count, out.size() - before));
}

void collect_hashset(const Memory &mem, uint64_t set, const std::string &label,
                     std::vector<uint64_t> &out, std::vector<std::string> &notes) {
    if (!is_user_ptr(set)) {
        notes.push_back(label + ": pointer hashset invalid");
        return;
    }
    auto slots = mem_u64(mem, set + OFF_HASHSET_SLOTS);
    auto count = mem_i32(mem, set + OFF_HASHSET_COUNT);
    auto last_index = mem_i32(mem, set + OFF_HASHSET_LAST_INDEX);
    if (!slots) {
        notes.push_back(label + ": gagal baca _slots");
        return;
    }
    if (!count) {
        notes.push_back(label + ": gagal baca _count");
        return;
    }
    if (!last_index) {
        notes.push_back(label + ": gagal baca _lastIndex");
        return;
    }
    if (*count <= 0 || *last_index < 0) {
        notes.push_back(fmt("%s: count=%d lastIndex=%d", label.c_str(), *count, *last_index));
        return;
    }
    if (!is_user_ptr(*slots)) {
        notes.push_back(label + ": _slots invalid");
        return;
    }
    auto array_len = mem_i32(mem, *slots + OFF_ARRAY_LENGTH);
    if (!array_len) {
        notes.push_back(label + ": gagal baca slots length");
        return;
    }
    int64_t last_plus_one = static_cast<int64_t>(*last_index) + 1;
    int32_t bounded_size = last_plus_one > INT32_MAX ? INT32_MAX : static_cast<int32_t>(last_plus_one);
    auto n = bounded_count(bounded_size, *array_len > 0 ? static_cast<uint64_t>(*array_len) : 0);
    if (!n) {
        notes.push_back(label + ": ukuran slots invalid");
        return;
    }
    size_t before = out.size();
    size_t read_count = 0;
    for (size_t i = 0; i < *n; ++i) {
        uint64_t addr = *slots + OFF_ARRAY_DATA +
                        static_cast<uint64_t>(i) * HASHSET_SLOT_STRIDE + HASHSET_SLOT_VALUE;
        auto ptr = mem_u64(mem, addr);
        if (!ptr) {
            break;
        }
        ++read_count;
        push_unique_player(mem, out, *ptr);
    }
    notes.push_back(fmt("%s: count=%d lastIndex=%d len=%d read=%zu +%zu", label.c_str(), *count,
                        *last_index, *array_len, read_count, out.size() - before));
}

void collect_dictionary(const Memory &mem, uint64_t dict, const std::string &label,
                        uint64_t entry_stride, uint64_t value_offset,
                        std::vector<uint64_t> &out, std::vector<std::string> &notes,
                        bool ai_values = false) {
    if (!is_user_ptr(dict)) {
        notes.push_back(label + ": pointer dictionary invalid");
        return;
    }
    auto entries = mem_u64(mem, dict + OFF_DICT_ENTRIES);
    auto count = mem_i32(mem, dict + OFF_DICT_COUNT);
    if (!entries || !count) {
        notes.push_back(label + ": gagal baca _entries/_count");
        return;
    }
    if (*count <= 0 || !is_user_ptr(*entries)) {
        notes.push_back(fmt("%s: count=%d entries=0x%llX", label.c_str(), *count,
                            static_cast<unsigned long long>(*entries)));
        return;
    }
    auto array_len = mem_i32(mem, *entries + OFF_ARRAY_LENGTH);
    if (!array_len) {
        notes.push_back(label + ": gagal baca entries length");
        return;
    }
    auto n = bounded_count(*count, *array_len > 0 ? static_cast<uint64_t>(*array_len) : 0);
    if (!n) {
        notes.push_back(fmt("%s: ukuran entries invalid (count=%d len=%d)", label.c_str(),
                            *count, *array_len));
        return;
    }
    size_t before = out.size();
    size_t read_count = 0;
    for (size_t i = 0; i < *n; ++i) {
        uint64_t entry_addr =
            *entries + OFF_ARRAY_DATA + static_cast<uint64_t>(i) * entry_stride;
        auto hash = mem_i32(mem, entry_addr);
        if (!hash) {
            break;
        }
        ++read_count;
        if (*hash < 0) {
            continue; // free entry in Dictionary
        }
        auto ptr = mem_u64(mem, entry_addr + value_offset);
        if (!ptr) {
            break;
        }
        if (ai_values) {
            push_unique_ai(out, *ptr);
        } else {
            push_unique_player(mem, out, *ptr);
        }
    }
    notes.push_back(fmt("%s: count=%d len=%d read=%zu +%zu", label.c_str(), *count, *array_len,
                        read_count, out.size() - before));
}

std::optional<BitArrayBool> read_bitarray_bool(const Memory &mem, uint64_t field_addr) {
    auto ptr = mem_u64(mem, field_addr);
    if (!ptr || !is_user_ptr(*ptr)) {
        return std::nullopt;
    }
    BitArrayBool b;
    auto value = mem_u32(mem, *ptr + OFF_BITARRAY_VALUE);
    auto initial = mem_u8(mem, *ptr + OFF_BITARRAY_INITIAL);
    auto mode = mem_u32(mem, *ptr + OFF_BITARRAY_MODE);
    if (!value || !initial || !mode) return std::nullopt;
    b.value = *value;
    b.initial = *initial != 0;
    b.mode = *mode;
    return b;
}

bool head_fallback_candidate_allowed(const Vec3 &root, const Vec3 &pos) {
    if (!pos.is_finite()) {
        return false;
    }
    float dx = pos.x - root.x;
    float dz = pos.z - root.z;
    float horizontal_sq = dx * dx + dz * dz;
    float dy = pos.y - root.y;
    return horizontal_sq <= 1.25f * 1.25f && dy >= 0.25f && dy <= 3.2f;
}

std::optional<std::pair<uint64_t, Vec3>> pick_head_fallback(
    const Vec3 &root, const std::vector<std::pair<uint64_t, Vec3>> &candidates) {
    std::optional<std::pair<uint64_t, Vec3>> best;
    for (const auto &candidate : candidates) {
        if (!head_fallback_candidate_allowed(root, candidate.second)) {
            continue;
        }
        if (!best || candidate.second.y > best->second.y) {
            best = candidate;
        }
    }
    return best;
}

std::optional<uint64_t> getter_managed_transform(const ProcessMem &mem, uint64_t player,
                                                 const char *label, uint64_t rva,
                                                 std::vector<std::string> &notes) {
    EmuOutcome out;
    std::string err;
    if (!call_method(mem, rva, {player}, MAX_PLAYER_METHOD_STEPS, out, &err)) {
        notes.push_back(std::string(label) + ": " + err);
        return std::nullopt;
    }
    if (!is_user_ptr(out.x0)) {
        notes.push_back(fmt("%s: hasil 0x%llX bukan pointer", label,
                            static_cast<unsigned long long>(out.x0)));
        return std::nullopt;
    }
    return out.x0;
}

std::string trim_ascii(const std::string &in) {
    size_t begin = 0;
    while (begin < in.size() && (in[begin] == ' ' || in[begin] == '\t' || in[begin] == '\r' ||
                                 in[begin] == '\n')) {
        ++begin;
    }
    size_t end = in.size();
    while (end > begin && (in[end - 1] == ' ' || in[end - 1] == '\t' || in[end - 1] == '\r' ||
                           in[end - 1] == '\n')) {
        --end;
    }
    return in.substr(begin, end - begin);
}

bool try_managed_camera(const ProcessMem &mem, TransformReader &reader, uint64_t managed,
                        const std::string &label, uint64_t field_offset, uint64_t local_player,
                        const std::vector<Vec3> &references, CameraMatrix &out,
                        std::string &why) {
    if (!is_user_ptr(managed) || (managed & 7) != 0) {
        why = fmt("%s: pointer camera invalid (0x%llX)", label.c_str(),
                  static_cast<unsigned long long>(managed));
        return false;
    }
    auto native = managed_to_native(mem, managed);
    if (!native) {
        why = fmt("%s: managed camera 0x%llX tanpa m_CachedPtr", label.c_str(),
                  static_cast<unsigned long long>(managed));
        return false;
    }

    std::vector<uint8_t> block;
    size_t block_size = 0;
    for (size_t sz : {size_t{0x800}, size_t{0x400}, size_t{0x200}, size_t{0x100}}) {
        std::vector<uint8_t> tmp(sz);
        if (mem.read(*native, tmp.data(), sz)) {
            block = std::move(tmp);
            block_size = sz;
            break;
        }
    }
    auto load_at = [&](uint64_t off, float m[16]) -> bool {
        if (off == 0 && block_size >= 64) {
            std::memcpy(m, block.data(), 64);
            return true;
        }
        if (block_size >= 64 && off <= UINT64_MAX - 64 && off + 64 <= block_size) {
            std::memcpy(m, block.data() + static_cast<size_t>(off), 64);
            return true;
        }
        if (off > UINT64_MAX - 64 || *native > UINT64_MAX - off) {
            return false;
        }
        return mem.read(*native + off, m, 64);
    };

    struct MatrixCandidate {
        uint64_t offset = 0;
        std::array<float, 16> m{};
    };
    std::vector<MatrixCandidate> projections;
    auto add_projection = [&](uint64_t off, const float m[16]) {
        if (!looks_like_projection(m)) {
            return;
        }
        for (const auto &c : projections) {
            if (std::memcmp(c.m.data(), m, 64) == 0) {
                return;
            }
        }
        if (projections.size() >= 8) {
            return;
        }
        MatrixCandidate c;
        c.offset = off;
        std::memcpy(c.m.data(), m, 64);
        projections.push_back(c);
    };
    const uint64_t known_offsets[] = {OFF_CAMERA_MATRIX_202X, OFF_CAMERA_MATRIX_UNITY6, 0x140,
                                      0x180, 0xC0, 0x80, 0x40, 0x0};
    for (uint64_t off : known_offsets) {
        float m[16]{};
        if (load_at(off, m)) {
            add_projection(off, m);
        }
    }
    if (block_size >= 64) {
        for (uint64_t off = 0; off + 64 <= block_size; off += 8) {
            float m[16]{};
            std::memcpy(m, block.data() + static_cast<size_t>(off), 64);
            add_projection(off, m);
        }
    }

    struct ViewCandidate {
        std::string source;
        std::array<float, 16> m{};
        int priority = 0;
    };
    std::vector<ViewCandidate> views;
    auto add_view = [&](const float m[16], const std::string &source, int priority) {
        if (!looks_like_rigid_affine(m)) {
            return;
        }
        for (const auto &v : views) {
            if (std::memcmp(v.m.data(), m, 64) == 0) {
                return;
            }
        }
        if (views.size() >= 16) {
            return;
        }
        ViewCandidate v;
        v.source = source;
        std::memcpy(v.m.data(), m, 64);
        v.priority = priority;
        views.push_back(std::move(v));
    };

    if (local_player && is_user_ptr(local_player)) {
        if (auto tf = mem_u64(mem, local_player + OFF_MAIN_CAMERA_TRANSFORM)) {
            if (is_user_ptr(*tf)) {
                if (auto native_tf = managed_to_native(mem, *tf)) {
                    if (auto pose = reader.world_pose(mem, *native_tf)) {
                        float view[16]{};
                        if (view_matrix_from_pose(pose->position, pose->rotation, view)) {
                            add_view(view, "pose:MainCameraTransform", 3);
                        }
                    }
                }
            }
        }
    }
    if (block_size >= 64) {
        for (uint64_t off = 0; off + 64 <= block_size; off += 8) {
            float m[16]{};
            std::memcpy(m, block.data() + static_cast<size_t>(off), 64);
            if (!looks_like_rigid_affine(m)) {
                continue;
            }
            add_view(m, fmt("scanView+0x%llX", static_cast<unsigned long long>(off)), 2);
            float inv[16]{};
            if (invert_rigid_matrix(m, inv)) {
                add_view(inv, fmt("scanInv+0x%llX", static_cast<unsigned long long>(off)), 2);
            }
        }
    }

    std::vector<MatrixCandidate> raw;
    auto add_raw = [&](uint64_t off, const float m[16]) {
        if (!valid_view_proj(m) || looks_like_projection(m) || looks_like_rigid_affine(m)) {
            return;
        }
        for (const auto &c : raw) {
            if (std::memcmp(c.m.data(), m, 64) == 0) {
                return;
            }
        }
        if (raw.size() >= 8) {
            return;
        }
        MatrixCandidate c;
        c.offset = off;
        std::memcpy(c.m.data(), m, 64);
        raw.push_back(c);
    };
    for (uint64_t off : {OFF_CAMERA_MATRIX_202X, OFF_CAMERA_MATRIX_UNITY6}) {
        float m[16]{};
        if (load_at(off, m)) {
            add_raw(off, m);
        }
    }
    if (views.empty() && block_size >= 64) {
        for (uint64_t off = 0; off + 64 <= block_size; off += 8) {
            float m[16]{};
            std::memcpy(m, block.data() + static_cast<size_t>(off), 64);
            add_raw(off, m);
        }
    }

    auto score_vp = [&](const float vp[16]) -> int {
        if (!valid_view_proj(vp)) {
            return -1000000;
        }
        int front = 0;
        int on_screen = 0;
        for (const auto &p : references) {
            float cx = vp[0] * p.x + vp[4] * p.y + vp[8] * p.z + vp[12];
            float cy = vp[1] * p.x + vp[5] * p.y + vp[9] * p.z + vp[13];
            float cw = vp[3] * p.x + vp[7] * p.y + vp[11] * p.z + vp[15];
            if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw)) {
                continue;
            }
            if (cw <= 0.05f) {
                continue;
            }
            ++front;
            float nx = cx / cw;
            float ny = cy / cw;
            if (std::isfinite(nx) && std::isfinite(ny) && std::fabs(nx) <= 1.4f &&
                std::fabs(ny) <= 1.4f) {
                ++on_screen;
            }
        }
        return on_screen * 8 + front * 2;
    };

    bool have_best = false;
    int best_score = -1;
    int best_priority = -1;
    std::array<float, 16> best_m{};
    std::string best_source;
    uint64_t best_matrix_offset = 0;
    auto consider = [&](const float vp[16], int priority, uint64_t matrix_offset,
                        const std::string &source) {
        int score = score_vp(vp);
        if (score < 0) {
            return;
        }
        if (!have_best || score > best_score ||
            (score == best_score && priority > best_priority)) {
            have_best = true;
            best_score = score;
            best_priority = priority;
            std::memcpy(best_m.data(), vp, 64);
            best_source = source;
            best_matrix_offset = matrix_offset;
        }
    };

    for (const auto &p : projections) {
        for (const auto &v : views) {
            float vp[16]{};
            multiply_matrix4(p.m.data(), v.m.data(), vp);
            if (!valid_view_proj(vp)) {
                continue;
            }
            std::string src = fmt("P+0x%llX*%s", static_cast<unsigned long long>(p.offset),
                                  v.source.c_str());
            consider(vp, v.priority, p.offset, src);
        }
    }
    for (const auto &r : raw) {
        consider(r.m.data(), 1, r.offset,
                 fmt("raw+0x%llX", static_cast<unsigned long long>(r.offset)));
    }
    if (!have_best && views.empty() && !projections.empty()) {
        // Legacy fallback: projection-only matrix (FOV still usable even if view
        // matrix/pose is unavailable).
        have_best = true;
        best_score = score_vp(projections[0].m.data());
        best_priority = 0;
        best_m = projections[0].m;
        best_matrix_offset = projections[0].offset;
        best_source = fmt("Pfallback+0x%llX",
                          static_cast<unsigned long long>(projections[0].offset));
    }

    if (!have_best) {
        why = fmt("%s: native camera 0x%llX tidak ada view-proj valid (proj=%zu view=%zu raw=%zu "
                  "block=0x%zx refs=%zu)",
                  label.c_str(), static_cast<unsigned long long>(*native), projections.size(),
                  views.size(), raw.size(), block_size, references.size());
        return false;
    }

    out.valid = true;
    std::memcpy(out.m, best_m.data(), sizeof(out.m));
    out.managed_camera = managed;
    out.native_camera = *native;
    out.field_offset = field_offset;
    out.matrix_offset = best_matrix_offset;
    out.source = label + "/" + best_source;
    return true;
}

struct CommandResult {
    bool started = false;
    bool ok = false;
    int status = -1;
    std::string output;
};

// fork/exec langsung tanpa shell; hanya syscall async-signal-safe di child.
CommandResult run_command(const std::vector<const char *> &args, bool capture,
                          bool merge_stderr) {
    CommandResult result;
    if (args.empty() || args.size() >= 16) {
        return result;
    }
    char *cargv[16] = {};
    for (size_t i = 0; i < args.size(); ++i) {
        cargv[i] = const_cast<char *>(args[i]);
    }
    int pipefd[2] = {-1, -1};
    if (capture && pipe(pipefd) != 0) {
        return result;
    }
    pid_t pid = fork();
    if (pid == 0) {
        if (capture) {
            dup2(pipefd[1], STDOUT_FILENO);
            if (merge_stderr) {
                dup2(pipefd[1], STDERR_FILENO);
            } else {
                int nullfd = open("/dev/null", O_WRONLY);
                if (nullfd >= 0) {
                    dup2(nullfd, STDERR_FILENO);
                    if (nullfd > STDERR_FILENO) close(nullfd);
                }
            }
            close(pipefd[0]);
            if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        } else {
            int nullfd = open("/dev/null", O_RDWR);
            if (nullfd >= 0) {
                dup2(nullfd, STDOUT_FILENO);
                dup2(nullfd, STDERR_FILENO);
                if (nullfd > STDERR_FILENO) close(nullfd);
            }
        }
        execv(cargv[0], cargv);
        _exit(127);
    }
    if (capture) {
        close(pipefd[1]);
    }
    if (pid < 0) {
        if (capture) {
            close(pipefd[0]);
        }
        return result;
    }
    result.started = true;
    if (capture) {
        char buf[512];
        while (true) {
            ssize_t n = read(pipefd[0], buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            if (result.output.size() < 65536) {
                size_t room = 65536 - result.output.size();
                result.output.append(buf, std::min(static_cast<size_t>(n), room));
            }
        }
        close(pipefd[0]);
    }
    int status = 0;
    pid_t waited = 0;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited == pid) {
        result.status = status;
        result.ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    return result;
}

bool valid_component(const std::string &component) {
    const std::string prefix = std::string(GAME_PACKAGE) + "/";
    if (component.rfind(prefix, 0) != 0 || component.find('/') != prefix.size() - 1) {
        // Allow additional slashes only in activity class names? Android components
        // are package/activity; reject anything else.
    }
    if (component.rfind(prefix, 0) != 0 || component.size() <= prefix.size()) {
        return false;
    }
    for (char c : component) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '/' || c == '_' || c == '$';
        if (!ok) {
            return false;
        }
    }
    return true;
}

} // namespace

bool call_method(const ProcessMem &mem, uint64_t rva, const std::vector<uint64_t> &args,
                 uint32_t max_steps, EmuOutcome &out, std::string *err) {
    uint64_t addr = 0;
    const char *mode = nullptr;
    if (!mem.resolve_rva(rva, addr, &mode)) {
        if (err) {
            *err = fmt("RVA 0x%llX tidak ditemukan di segmen executable",
                       static_cast<unsigned long long>(rva));
        }
        return false;
    }
    EmuResult result = emulate(mem, addr, args, mem.exec_ranges, max_steps);
    if (!result.ok) {
        if (err) {
            *err = fmt("0x%llX@0x%llX(%s): %s", static_cast<unsigned long long>(rva),
                       static_cast<unsigned long long>(addr), mode ? mode : "?",
                       result.error.str().c_str());
        }
        return false;
    }
    out = std::move(result.out);
    return true;
}

static std::string readiness_summary(const ProcessMem &mem) {
    auto u64_text = [&](uint64_t addr) -> std::string {
        uint64_t value = 0;
        if (!mem.read_u64(addr, value)) {
            return "ERR";
        }
        return fmt("0x%llX", static_cast<unsigned long long>(value));
    };
    auto u32_text = [&](uint64_t addr) -> std::string {
        uint32_t value = 0;
        if (!mem.read_u32(addr, value)) {
            return "ERR";
        }
        return fmt("0x%X", value);
    };

    std::string bases;
    for (size_t i = 0; i < mem.lib_bases.size(); ++i) {
        if (i) bases += ",";
        bases += fmt("0x%llX", static_cast<unsigned long long>(mem.lib_bases[i]));
    }
    uint64_t table = 0;
    bool table_ok = mem.read_u64(mem.base + RVA_IL2CPP_TYPE_INFO_TABLE, table);
    uint64_t registration = 0;
    bool reg_ok = mem.read_u64(mem.base + RVA_IL2CPP_METADATA_REGISTRATION, registration);
    std::string type_count = "ERR";
    if (reg_ok && is_user_ptr(registration)) {
        type_count = u32_text(registration + 48);
    }
    uint8_t getter_guard = 0;
    bool guard_ok = mem.read_u8(mem.base + RVA_GAMEFACADE_MAP_ID_GUARD, getter_guard);
    return fmt("pid=%d base=0x%llX instances=%zu bases=[%s] maps=%zu exec=%zu "
               "s_TypeInfoTable=%s%s registration=%s%s typeCount=%s initGuard=%s "
               "usage0xA97B770=%s mapIdGuard=%s",
               mem.pid, static_cast<unsigned long long>(mem.base), mem.lib_bases.size(),
               bases.c_str(), mem.lib_maps.size(), mem.exec_ranges.size(),
               table_ok ? "" : "!", u64_text(mem.base + RVA_IL2CPP_TYPE_INFO_TABLE).c_str(),
               reg_ok ? "" : "!", u64_text(mem.base + RVA_IL2CPP_METADATA_REGISTRATION).c_str(),
               type_count.c_str(),
               u32_text(mem.base + RVA_IL2CPP_INIT_GUARD_COUNTER).c_str(),
               u64_text(mem.base + RVA_IL2CPP_METADATA_USAGE_MAP_ID).c_str(),
               guard_ok ? fmt("0x%02X", getter_guard).c_str() : "ERR");
}

bool resolve_static_fields(const ProcessMem &mem, StaticInfo &out, std::string &err) {
    struct StaticGetter {
        const char *label;
        uint64_t rva;
        uint64_t field_offset;
        uint8_t size;
    };
    const StaticGetter getters[3] = {
        {"get_GameServerMapID", RVA_GAMEFACADE_MAP_ID, OFF_STATIC_MAP_ID, 4},
        {"GetLocalPlayerUserID", RVA_GAMEFACADE_LOCAL_UID, OFF_STATIC_LOCAL_UID, 8},
        {"get_GameServerGameMode", RVA_GAMEFACADE_GAME_MODE, OFF_STATIC_GAME_MODE, 4},
    };

    std::map<uint64_t, std::set<std::string>> votes;
    std::vector<std::string> notes;
    std::string ready_text = readiness_summary(mem);
    if (!il2cpp_metadata_ready(mem)) {
        err = "libil2cpp belum siap (" + ready_text + ")";
        return false;
    }
    notes.push_back("siap: " + ready_text);
    bool dumped_error = false;
    for (const auto &getter : getters) {
        uint64_t addr = 0;
        const char *mode = nullptr;
        if (!mem.resolve_rva(getter.rva, addr, &mode)) {
            notes.push_back(fmt("%s: RVA 0x%llX di luar segmen executable", getter.label,
                                static_cast<unsigned long long>(getter.rva)));
            continue;
        }
        EmuResult result = emulate(mem, addr, {}, mem.exec_ranges, MAX_STATIC_METHOD_STEPS);
        if (!result.ok) {
            std::string code;
            for (uint64_t offset = 0; offset < 16; offset += 4) {
                uint32_t instruction = 0;
                if (!mem.read_u32(addr + offset, instruction)) break;
                if (!code.empty()) code += " ";
                code += fmt("%08X", instruction);
            }
            std::string diag;
            if (!dumped_error) {
                dumped_error = true;
                diag = " " + result.error.context();
                if (result.error.pc >= 32) {
                    diag += " faultcode=[";
                    bool first = true;
                    for (uint64_t offset = 0; offset < 48; offset += 4) {
                        uint32_t instruction = 0;
                        if (!mem.read_u32(result.error.pc - 32 + offset, instruction)) break;
                        if (!first) diag += " ";
                        first = false;
                        diag += fmt("%08X", instruction);
                    }
                    diag += "]";
                }
            }
            notes.push_back(fmt("%s@0x%llX(%s) emu gagal: %s", getter.label,
                                static_cast<unsigned long long>(addr), mode ? mode : "?",
                                result.error.str().c_str()) +
                            " code=[" + code + "]" + diag);
            continue;
        }
        const auto &emu = result.out;
        std::vector<uint64_t> bases;
        for (const auto &read : emu.reads) {
            if (read.size != getter.size) {
                continue;
            }
            if (read.addr < getter.field_offset) {
                continue;
            }
            uint64_t base = read.addr - getter.field_offset;
            if (!is_user_ptr(base) || (base & 7) != 0) {
                continue;
            }
            votes[base].insert(getter.label);
            bases.push_back(base);
        }
        std::string base_list;
        for (size_t i = 0; i < bases.size(); ++i) {
            if (i) base_list += ",";
            base_list += fmt("0x%llX", static_cast<unsigned long long>(bases[i]));
        }
        notes.push_back(fmt("%s@0x%llX(%s) ok: steps=%u x0=0x%llX reads=%zu bases=[%s]",
                            getter.label, static_cast<unsigned long long>(addr),
                            mode ? mode : "?", emu.steps,
                            static_cast<unsigned long long>(emu.x0), emu.reads.size(),
                            base_list.c_str()));
    }

    std::vector<std::pair<uint64_t, std::vector<std::string>>> candidates;
    for (const auto &entry : votes) {
        candidates.emplace_back(entry.first, std::vector<std::string>(entry.second.begin(),
                                                                       entry.second.end()));
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const auto &a, const auto &b) {
                  if (a.second.size() != b.second.size()) {
                      return a.second.size() > b.second.size();
                  }
                  return a.first < b.first;
              });

    for (const auto &candidate : candidates) {
        if (candidate.second.size() < 2) {
            continue;
        }
        uint64_t base = candidate.first;
        uint32_t map_id = 0, game_mode = 0;
        uint64_t local_user_id = 0, current_match_game = 0;
        if (!mem.read_u32(base + OFF_STATIC_MAP_ID, map_id) ||
            !mem.read_u32(base + OFF_STATIC_GAME_MODE, game_mode) ||
            !mem.read_u64(base + OFF_STATIC_LOCAL_UID, local_user_id) ||
            !mem.read_u64(base + OFF_STATIC_CURRENT_MATCH_GAME, current_match_game)) {
            continue;
        }
        if (current_match_game != 0 && !is_user_ptr(current_match_game)) {
            continue;
        }
        out = StaticInfo{};
        out.block = base;
        out.votes = candidate.second;
        out.map_id = map_id;
        out.game_mode = game_mode;
        out.local_user_id = local_user_id;
        out.current_match_game = current_match_game;
        out.candidates = candidates;
        out.notes = std::move(notes);
        return true;
    }

    std::string cand_text;
    for (const auto &candidate : candidates) {
        if (!cand_text.empty()) cand_text += ", ";
        cand_text += fmt("0x%llX:", static_cast<unsigned long long>(candidate.first));
        for (size_t i = 0; i < candidate.second.size(); ++i) {
            if (i) cand_text += "+";
            cand_text += candidate.second[i];
        }
    }
    std::string note_text;
    for (size_t i = 0; i < notes.size(); ++i) {
        if (i) note_text += " | ";
        note_text += notes[i];
    }
    err = fmt("GameFacade_StaticFields tidak bisa divalidasi (butuh >=2 getter sepakat); "
              "kandidat=[%s]; %s",
              cand_text.c_str(), note_text.c_str());
    return false;
}

bool player_is_plausible(const Memory &mem, uint64_t player) {
    if (!is_user_ptr(player) || (player & 7) != 0) {
        return false;
    }
    if (auto transform = mem_u64(mem, player + OFF_CACHED_TRANSFORM)) {
        if (managed_to_native(mem, *transform)) {
            return true;
        }
    }
    for (uint64_t off : {OFF_ROOT_NODE_WRAPPER, OFF_HEAD_TF_NODE, OFF_HEAD_BONE_NODE}) {
        if (auto wrapper = mem_u64(mem, player + off)) {
            if (is_user_ptr(*wrapper)) {
                return true;
            }
        }
    }
    if (auto plain = mem_u64(mem, player + OFF_PLAIN_ROOT_TRANSFORM)) {
        if (managed_to_native(mem, *plain)) {
            return true;
        }
    }
    return mem_i32(mem, player + OFF_PLAYER_TEAM_INDEX).has_value();
}

bool resolve_state(const ProcessMem &mem, const StaticInfo &info,
                   std::optional<GameState> &out, std::string &err) {
    out.reset();
    uint64_t match_game = 0;
    if (!mem.read_u64(info.block + OFF_STATIC_CURRENT_MATCH_GAME, match_game)) {
        err = "gagal baca CurrentMatchGame";
        return false;
    }
    if (match_game == 0) {
        return true;
    }
    if (!is_user_ptr(match_game)) {
        err = fmt("CurrentMatchGame tidak valid: 0x%llX",
                  static_cast<unsigned long long>(match_game));
        return false;
    }
    uint64_t match_ctx = 0;
    if (!mem.read_u64(match_game + OFF_MATCH_GAME_MATCH, match_ctx)) {
        err = "gagal baca m_Match";
        return false;
    }
    if (match_ctx == 0) {
        return true;
    }
    if (!is_user_ptr(match_ctx)) {
        err = fmt("m_Match tidak valid: 0x%llX", static_cast<unsigned long long>(match_ctx));
        return false;
    }
    uint64_t local_player = 0;
    if (!mem.read_u64(match_ctx + OFF_MATCH_LOCAL_PLAYER, local_player)) {
        err = "gagal baca local_player";
        return false;
    }
    if (local_player == 0) {
        return true;
    }
    if (!player_is_plausible(mem, local_player)) {
        err = fmt("local player belum valid: 0x%llX",
                  static_cast<unsigned long long>(local_player));
        return false;
    }
    GameState state;
    state.static_fields = info.block;
    state.map_id = info.map_id;
    state.game_mode = info.game_mode;
    state.local_user_id = info.local_user_id;
    state.match_game = match_game;
    state.match_ctx = match_ctx;
    state.local_player = local_player;
    out = state;
    return true;
}

PlayerCandidates scan_players(const Memory &mem, uint64_t match_ctx) {
    PlayerCandidates out;
    const std::pair<uint64_t, const char *> dicts[6] = {
        {OFF_MATCH_DICT_A, "dict@0x128"},
        {OFF_MATCH_DICT_B, "dict@0x130"},
        {OFF_MATCH_DICT_C, "dict@0x140"},
        {OFF_MATCH_DICT_D, "dict@0x150"},
        {OFF_MATCH_DICT_E, "dict@0x5E8"},
        {OFF_MATCH_DICT_F, "dict@0x5F0"},
    };
    for (const auto &entry : dicts) {
        auto ptr = mem_u64(mem, match_ctx + entry.first);
        if (!ptr) {
            out.notes.push_back(std::string(entry.second) + ": gagal baca pointer");
        } else if (*ptr == 0) {
            out.notes.push_back(std::string(entry.second) + ": null");
        } else {
            collect_dictionary(mem, *ptr, entry.second, DICT_PLAYER_ENTRY_STRIDE,
                               DICT_PLAYER_VALUE_OFFSET, out.players, out.notes);
        }
    }
    auto byte_dict = mem_u64(mem, match_ctx + OFF_MATCH_DICT_BYTE);
    if (!byte_dict) {
        out.notes.push_back("dictByte@0x148: gagal baca pointer");
    } else if (*byte_dict == 0) {
        out.notes.push_back("dictByte@0x148: null");
    } else {
        collect_dictionary(mem, *byte_dict, "dictByte@0x148", DICT_BYTE_PLAYER_ENTRY_STRIDE,
                           DICT_BYTE_PLAYER_VALUE_OFFSET, out.players, out.notes);
    }
    const std::pair<uint64_t, const char *> lists[3] = {
        {OFF_MATCH_LIST_A, "list@0x158"},
        {OFF_MATCH_LIST_B, "list@0x160"},
        {OFF_MATCH_LIST_C, "list@0x580"},
    };
    for (const auto &entry : lists) {
        auto ptr = mem_u64(mem, match_ctx + entry.first);
        if (!ptr) {
            out.notes.push_back(std::string(entry.second) + ": gagal baca pointer");
        } else if (*ptr == 0) {
            out.notes.push_back(std::string(entry.second) + ": null");
        } else {
            collect_list(mem, *ptr, entry.second, out.players, out.notes);
        }
    }
    auto hashset = mem_u64(mem, match_ctx + OFF_MATCH_HASHSET);
    if (!hashset) {
        out.notes.push_back("hashset@0x668: gagal baca pointer");
    } else if (*hashset == 0) {
        out.notes.push_back("hashset@0x668: null");
    } else {
        collect_hashset(mem, *hashset, "hashset@0x668", out.players, out.notes);
    }
    auto single = mem_u64(mem, match_ctx + OFF_MATCH_PLAYER);
    if (!single) {
        out.notes.push_back("player@0x680: gagal baca pointer");
    } else if (*single == 0) {
        out.notes.push_back("player@0x680: null");
    } else {
        size_t before = out.players.size();
        push_unique_player(mem, out.players, *single);
        out.notes.push_back(fmt("player@0x680: ptr=0x%llX +%zu",
                                static_cast<unsigned long long>(*single),
                                out.players.size() - before));
    }
    auto ai_dict = mem_u64(mem, match_ctx + OFF_MATCH_DICT_AI);
    if (!ai_dict) {
        out.notes.push_back("ai@0x168: gagal baca pointer");
    } else if (*ai_dict == 0) {
        out.notes.push_back("ai@0x168: null");
    } else {
        collect_dictionary(mem, *ai_dict, "ai@0x168", DICT_PLAYER_ENTRY_STRIDE,
                           DICT_PLAYER_VALUE_OFFSET, out.ai_pawns, out.notes, true);
    }
    return out;
}

std::optional<int32_t> read_player_team_field(const Memory &mem, uint64_t player) {
    if (!is_user_ptr(player)) {
        return std::nullopt;
    }
    return mem_i32(mem, player + OFF_PLAYER_TEAM_INDEX);
}

std::optional<uint8_t> read_player_id_team_field(const Memory &mem, uint64_t player) {
    if (!is_user_ptr(player)) {
        return std::nullopt;
    }
    return mem_u8(mem, player + OFF_PLAYER_ID_TEAM);
}

MatchTeamLookup lookup_match_team_raw(const Memory &mem, uint64_t match_game, uint64_t player) {
    MatchTeamLookup result;
    if (!is_user_ptr(match_game) || !is_user_ptr(player)) {
        return result;
    }
    auto dict = mem_u64(mem, match_game + OFF_MATCH_TEAM_DICT);
    if (!dict || !is_user_ptr(*dict)) {
        return result;
    }
    result.dict_present = true;
    auto key = mem_u32(mem, player + OFF_PLAYER_ID);
    if (!key || *key == 0) {
        return result;
    }
    auto entries = mem_u64(mem, *dict + OFF_DICT_ENTRIES);
    auto array_len = entries && is_user_ptr(*entries)
                         ? mem_i32(mem, *entries + OFF_ARRAY_LENGTH)
                         : std::nullopt;
    if (!entries || !is_user_ptr(*entries) || !array_len || *array_len <= 0) {
        return result;
    }
    // Dictionary slots can outlive removals: occupied entries may sit beyond
    // count, so scan the full bounded backing array.
    auto n = bounded_count(*array_len, static_cast<uint64_t>(*array_len));
    if (!n) {
        return result;
    }
    std::vector<uint8_t> raw(*n * static_cast<size_t>(DICT_TEAM_ENTRY_STRIDE));
    if (!mem.read(*entries + OFF_ARRAY_DATA, raw.data(), raw.size())) {
        return result;
    }
    auto rd_u32 = [](const uint8_t *p) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    };
    for (size_t i = 0; i < *n; ++i) {
        const uint8_t *entry = raw.data() + i * DICT_TEAM_ENTRY_STRIDE;
        if (static_cast<int32_t>(rd_u32(entry)) < 0) {
            continue; // free dictionary slot
        }
        if (rd_u32(entry + DICT_TEAM_KEY_OFFSET) != *key) {
            continue;
        }
        result.found = true;
        result.value = entry[DICT_TEAM_VALUE_OFFSET];
        return result;
    }
    return result;
}

std::optional<uint8_t> lookup_match_team(const Memory &mem, uint64_t match_game, uint64_t player) {
    MatchTeamLookup lookup = lookup_match_team_raw(mem, match_game, player);
    if (!lookup.found || lookup.value == 0xFF) {
        return std::nullopt;
    }
    return lookup.value;
}

std::optional<int32_t> player_team(const ProcessMem &mem, uint64_t player, std::string *err) {
    if (auto direct = read_player_team_field(mem, player)) {
        return direct;
    }
    EmuOutcome out;
    std::string local_err;
    if (!call_method(mem, RVA_GET_TEAM_INDEX, {player}, MAX_PLAYER_METHOD_STEPS, out, &local_err)) {
        if (err) *err = local_err;
        return std::nullopt;
    }
    return static_cast<int32_t>(static_cast<uint32_t>(out.x0));
}

TeamJudge make_team_judge(const ProcessMem &mem, uint64_t local, uint64_t match_game,
                          uint32_t game_mode) {
    TeamJudge judge;
    judge.local = local;
    judge.match_game = match_game;
    judge.game_mode = game_mode;
    judge.faction_mode = game_mode == GAME_MODE_FACTION;
    judge.local_pid_team = read_player_id_team_field(mem, local);
    if (judge.faction_mode) {
        judge.local_faction = read_player_faction_id(mem, local);
    }
    if (match_game != 0) {
        MatchTeamLookup lookup = lookup_match_team_raw(mem, match_game, local);
        judge.match_dict_present = lookup.dict_present;
        if (lookup.found) {
            judge.local_match_team = lookup.value;
        }
    }
    // TeamIndex is kept only for status logging; IsSameTeam does not use it.
    std::string err;
    auto team = player_team(mem, local, &err);
    if (team) {
        judge.local_team = team;
        return judge;
    }
    judge.local_team_error = err;
    EmuOutcome out;
    std::string err2;
    if (call_method(mem, RVA_LOCAL_TEAM_INDEX, {}, MAX_PLAYER_METHOD_STEPS, out, &err2)) {
        judge.local_team = static_cast<int32_t>(static_cast<uint32_t>(out.x0));
        judge.local_team_error.clear();
    } else {
        judge.local_team_error = fmt("%s; local team index: %s", err.c_str(), err2.c_str());
    }
    return judge;
}

bool is_teamless_mode(uint32_t game_mode) {
    // tcp.EMatch.GameMode.GameMode_Training and offline training (message
    // EGAMEMODE_OFFLINE_TRAINING): every player shares team 0, so team checks
    // would filter out all targets.
    return game_mode == 23 || game_mode == 301;
}

std::optional<bool> is_teammate(const ProcessMem &mem, const TeamJudge &judge, uint64_t enemy,
                                std::string *err) {
    // GameFacade.IsSameTeam takes precedence for faction modes.
    if (judge.faction_mode) {
        auto enemy_faction = read_player_faction_id(mem, enemy);
        if (!judge.local_faction || !enemy_faction) {
            if (err) *err = "faction: unknown";
            return std::nullopt;
        }
        return *judge.local_faction == *enemy_faction;
    }
    // PlayerID.HGJLEHELHNL(): when the match team dictionary exists it is
    // authoritative; a missing key/0xFF is unknown, never the raw PID byte.
    if (judge.match_dict_present) {
        if (!judge.local_match_team || *judge.local_match_team == 0xFF) {
            if (err) *err = "match_team: local unknown";
            return std::nullopt;
        }
        MatchTeamLookup enemy_lookup = lookup_match_team_raw(mem, judge.match_game, enemy);
        if (!enemy_lookup.found || enemy_lookup.value == 0xFF) {
            if (err) *err = "match_team: enemy unknown";
            return std::nullopt;
        }
        return *judge.local_match_team == enemy_lookup.value;
    }
    // Offline / no dictionary: raw PlayerID team byte at Player+0x488.
    auto enemy_pid_team = read_player_id_team_field(mem, enemy);
    if (judge.local_pid_team && enemy_pid_team) {
        return *judge.local_pid_team == *enemy_pid_team;
    }
    EmuOutcome out;
    std::string facade_err;
    if (call_method(mem, RVA_IS_SAME_TEAM, {judge.local, enemy}, MAX_PLAYER_METHOD_STEPS, out,
                    &facade_err)) {
        return (out.x0 & 0xFF) != 0;
    }
    if (err) {
        std::string parts;
        if (!judge.local_team_error.empty()) {
            parts += "local_team: " + judge.local_team_error;
        }
        if (!parts.empty()) parts += "; ";
        parts += "IsSameTeam: " + facade_err;
        *err = parts;
    }
    return std::nullopt;
}

VisibilityCheck read_player_visibility_fields(const Memory &mem, uint64_t player) {
    VisibilityCheck check;
    if (!is_user_ptr(player)) {
        return check;
    }
    check.arrays[0] = read_bitarray_bool(mem, player + OFF_VISIBLE_ARRAY_A);
    check.arrays[1] = read_bitarray_bool(mem, player + OFF_VISIBLE_ARRAY_B);
    check.arrays[2] = read_bitarray_bool(mem, player + OFF_VISIBLE_ARRAY_C);
    return check;
}

VisibilityCheck player_visibility(const ProcessMem &mem, uint64_t player) {
    VisibilityCheck check = read_player_visibility_fields(mem, player);
    const char *names[3] = {"BCPEOONICPE@0xB68", "IsVisible@0xB78", "EGILDDMCLFE@0x11D8"};
    // IsVisible langsung membaca helper BitArrayBoolean di +0xB78.
    for (int index : {1, 0, 2}) {
        if (!check.arrays[index]) {
            continue;
        }
        if (auto value = check.arrays[index]->eval()) {
            if (index == 1) {
                check.method = value;
            }
            check.source = names[index];
            check.visible = value;
            return check;
        }
    }
    EmuOutcome out;
    std::string err;
    if (call_method(mem, RVA_IS_VISIBLE, {player}, MAX_PLAYER_METHOD_STEPS, out, &err)) {
        check.method = (out.x0 & 0xFF) != 0;
        check.source = "IsVisible";
        check.visible = check.method;
        return check;
    }
    check.source = "unavailable";
    return check;
}

namespace {

std::optional<uint64_t> pri_value_addr(const Memory &mem, uint64_t player, uint32_t var_id) {
    if (!is_user_ptr(player)) {
        return std::nullopt;
    }
    auto pool = mem_u64(mem, player + OFF_PLAYER_PRI_DATA_POOL);
    if (!pool || !is_user_ptr(*pool)) {
        return std::nullopt;
    }
    auto max_count = mem_i32(mem, *pool + OFF_PRI_MAX_VAR_COUNT);
    if (!max_count) {
        return std::nullopt;
    }
    auto datas = mem_u64(mem, *pool + OFF_PRI_DATAS);
    if (!datas || !is_user_ptr(*datas)) {
        return std::nullopt;
    }
    auto datas_len = mem_i32(mem, *datas + OFF_ARRAY_LENGTH);
    if (!datas_len) {
        return std::nullopt;
    }
    if (*max_count <= 0 || *datas_len <= 0 || var_id >= static_cast<uint32_t>(*max_count) ||
        var_id >= static_cast<uint32_t>(*datas_len)) {
        return std::nullopt;
    }
    auto elem = mem_u64(mem, *datas + OFF_ARRAY_DATA + static_cast<uint64_t>(var_id) * 8);
    if (!elem || !is_user_ptr(*elem)) {
        return std::nullopt;
    }
    return *elem + OFF_PRI_DATA_VALUE;
}

std::optional<uint16_t> read_pri_u16(const Memory &mem, uint64_t player, uint32_t var_id) {
    auto addr = pri_value_addr(mem, player, var_id);
    if (!addr) {
        return std::nullopt;
    }
    if (*addr == 0) {
        return 0;
    }
    return mem_u16(mem, *addr);
}

std::optional<bool> read_pri_bool(const Memory &mem, uint64_t player, uint32_t var_id) {
    auto addr = pri_value_addr(mem, player, var_id);
    if (!addr) {
        return std::nullopt;
    }
    if (*addr == 0) {
        return false;
    }
    auto value = mem_u8(mem, *addr);
    if (!value) {
        return std::nullopt;
    }
    return *value != 0;
}

void finalize_life(LifeCheck &life) {
    bool any_life_signal = false;
    bool definitely_not_alive = false;
    if (life.really_dead) {
        any_life_signal = true;
        definitely_not_alive = definitely_not_alive || *life.really_dead;
    }
    if (life.is_dead) {
        any_life_signal = true;
        definitely_not_alive = definitely_not_alive || *life.is_dead;
    }
    if (life.cur_hp) {
        any_life_signal = true;
        definitely_not_alive = definitely_not_alive || *life.cur_hp <= 0;
    }
    // Dead with pending revive is the downed state: aim must ignore it and ESP
    // should show it as knocked rather than alive.
    const bool pending_revive = life.is_dead.value_or(false) &&
                                life.really_dead.has_value() && !*life.really_dead;
    life.knocked = pending_revive ||
                   life.knock_down_from_pri.value_or(false) ||
                   life.frozen_knock_down.value_or(false) ||
                   life.knocked_down_bleed.value_or(false) ||
                   life.knock_down_bleeding_from_gs.value_or(false);
    if (definitely_not_alive || life.knocked) {
        life.alive = false;
    } else if (any_life_signal) {
        life.alive = true;
    } else {
        life.alive.reset();
    }
}

} // namespace

std::optional<uint8_t> read_player_faction_id(const Memory &mem, uint64_t player) {
    auto addr = pri_value_addr(mem, player, PRI_VAR_FACTION_ID);
    if (!addr) {
        return std::nullopt;
    }
    return mem_u8(mem, *addr);
}

LifeCheck read_player_life_fields(const Memory &mem, uint64_t player) {
    LifeCheck life;
    if (!is_user_ptr(player)) {
        return life;
    }
    auto is_dead = mem_u8(mem, player + OFF_PLAYER_IS_DEAD);
    auto pending_revive = mem_u8(mem, player + OFF_PLAYER_IS_PENDING_REVIVE);
    if (is_dead) {
        bool dead = *is_dead != 0;
        life.is_dead = dead;
        if (!dead) {
            life.really_dead = false;
        } else if (pending_revive) {
            life.really_dead = *pending_revive == 0;
        }
    }
    auto cur_hp = read_pri_u16(mem, player, PRI_VAR_CUR_HP);
    if (cur_hp) {
        life.cur_hp = static_cast<int32_t>(*cur_hp);
    }
    auto max_hp = read_pri_u16(mem, player, PRI_VAR_MAX_HP);
    if (max_hp) {
        life.max_hp = static_cast<int32_t>(*max_hp);
    }
    life.knock_down_from_pri = read_pri_bool(mem, player, PRI_VAR_IS_KNOCK_DOWN_FROM_PRI);

    if (auto b = mem_u8(mem, player + OFF_IS_FROZEN_KNOCK_DOWN)) {
        life.frozen_knock_down = *b != 0;
    }
    if (auto b = mem_u8(mem, player + OFF_IS_KNOCKED_DOWN_BLEED)) {
        life.knocked_down_bleed = *b != 0;
    }
    if (auto b = mem_u8(mem, player + OFF_IS_KNOCK_DOWN_BLEEDING_FROM_GS)) {
        life.knock_down_bleeding_from_gs = *b != 0;
    }
    finalize_life(life);
    return life;
}

LifeCheck player_life(const ProcessMem &mem, uint64_t player) {
    LifeCheck life = read_player_life_fields(mem, player);
    if (!life.really_dead) {
        if (auto v = emu_bool(mem, RVA_GET_IS_REALLY_DEAD, player, life.notes)) {
            life.really_dead = v;
        }
    }
    if (!life.is_dead) {
        if (auto v = emu_bool(mem, RVA_GET_IS_DEAD, player, life.notes)) {
            life.is_dead = v;
        }
    }
    if (!life.cur_hp) {
        if (auto v = emu_i32(mem, RVA_GET_CUR_HP, player, life.notes)) {
            life.cur_hp = static_cast<int32_t>(static_cast<uint32_t>(*v) & 0xFFFFu);
        }
    }
    if (!life.max_hp) {
        if (auto v = emu_i32(mem, RVA_GET_MAX_HP, player, life.notes)) {
            life.max_hp = static_cast<int32_t>(static_cast<uint32_t>(*v) & 0xFFFFu);
        }
    }
    if (!life.knock_down_from_pri) {
        if (auto v = emu_bool(mem, RVA_GET_IS_KNOCK_DOWN_FROM_PRI, player, life.notes)) {
            life.knock_down_from_pri = v;
        }
    }
    finalize_life(life);
    return life;
}

SkillState read_player_skill_state(const Memory &mem, uint64_t player) {
    SkillState state;
    if (!is_user_ptr(player)) {
        return state;
    }
    if (auto transform = mem_i32(mem, player + OFF_PLAYER_SKILL_TRANSFORM)) {
        state.transform = *transform;
        state.in_skill_transform = *transform != 0;
        state.in_invincible_transform = *transform == 5;
    }
    if (auto camouflage = mem_u8(mem, player + OFF_PLAYER_WEARING_CAMOUFLAGE)) {
        state.camouflaged = *camouflage != 0;
        state.wearing_camouflage = *camouflage != 0;
    }
    if (auto dict = mem_u64(mem, player + OFF_PLAYER_STEALTH_DICT)) {
        if (*dict == 0) {
            state.stealth_count = 0;
            state.in_stealth = false;
        } else if (is_user_ptr(*dict)) {
            auto count = mem_i32(mem, *dict + OFF_DICT_COUNT);
            auto free_count = mem_i32(mem, *dict + OFF_DICT_FREE_COUNT);
            if (count && free_count && *count >= 0 && *free_count >= 0 &&
                *free_count <= *count) {
                state.stealth_count = *count - *free_count;
                state.in_stealth = *state.stealth_count > 0;
            }
        }
    }
    return state;
}

SkillState player_skill_state(const ProcessMem &mem, uint64_t player) {
    SkillState state = read_player_skill_state(mem, player);
    std::vector<std::string> ignored_notes;
    if (!state.transform) {
        if (auto v = emu_bool(mem, RVA_IS_IN_INVINCIBLE_TRANSFORM, player, ignored_notes)) {
            state.in_invincible_transform = *v;
            if (*v) state.in_skill_transform = true;
        }
        if (auto v = emu_bool(mem, RVA_IS_IN_SKILL_TRANSFORM, player, ignored_notes)) {
            state.in_skill_transform = state.in_skill_transform || *v;
        }
    }
    if (!state.camouflaged) {
        if (auto v = emu_bool(mem, RVA_IS_WEARING_CAMOUFLAGE, player, ignored_notes)) {
            state.camouflaged = v;
            state.wearing_camouflage = *v;
        }
    }
    if (!state.stealth_count) {
        bool known = false;
        bool stealth = false;
        if (auto v = emu_bool(mem, RVA_IS_REALLY_IN_STEALTH, player, ignored_notes)) {
            known = true;
            stealth = stealth || *v;
        }
        if (!stealth) {
            if (auto v = emu_bool(mem, RVA_IS_IN_STEALTH, player, ignored_notes)) {
                known = true;
                stealth = stealth || *v;
            }
        }
        if (known) {
            state.in_stealth = stealth;
            state.stealth_count = stealth ? 1 : 0;
        }
    }
    return state;
}

std::optional<std::pair<Vec3, const char *>> player_root_position(const ProcessMem &mem,
                                                                  TransformReader &reader,
                                                                  uint64_t player) {
    if (!is_user_ptr(player)) {
        return std::nullopt;
    }
    auto try_managed = [&](uint64_t managed, const char *source)
        -> std::optional<std::pair<Vec3, const char *>> {
        auto native = managed_to_native(mem, managed);
        if (!native) {
            return std::nullopt;
        }
        auto pos = reader.world_position(mem, *native);
        if (!pos || !pos->is_finite()) {
            return std::nullopt;
        }
        return std::make_pair(*pos, source);
    };

    if (auto wrapper = mem_u64(mem, player + OFF_ROOT_NODE_WRAPPER)) {
        if (is_user_ptr(*wrapper)) {
            if (auto managed = mem_u64(mem, *wrapper + OFF_ITRANSFORM_NODE_TRANSFORM)) {
                if (auto result = try_managed(*managed, "RootTF@0x748")) {
                    return result;
                }
            }
        }
    }
    if (auto plain = mem_u64(mem, player + OFF_PLAIN_ROOT_TRANSFORM)) {
        if (auto result = try_managed(*plain, "RootTransform@0x780")) {
            return result;
        }
    }

    const std::pair<const char *, uint64_t> getters[2] = {
        {"RootTF", RVA_ROOT_TF},
        {"get_RootTransform", RVA_GET_ROOT_TRANSFORM},
    };
    for (const auto &getter : getters) {
        EmuOutcome out;
        if (!call_method(mem, getter.second, {player}, MAX_PLAYER_METHOD_STEPS, out)) {
            continue;
        }
        if (auto result = try_managed(out.x0, getter.first)) {
            return result;
        }
    }
    if (auto managed = mem_u64(mem, player + OFF_CACHED_TRANSFORM)) {
        if (auto result = try_managed(*managed, "m_CachedTransform@0x58")) {
            return result;
        }
    }
    return std::nullopt;
}

HeadCheck player_head_position(const ProcessMem &mem, TransformReader &reader, uint64_t player,
                               const std::optional<Vec3> &root) {
    HeadCheck check;
    if (!is_user_ptr(player)) {
        return check;
    }
    auto accept = [&](const Vec3 &pos, std::string source, std::optional<uint64_t> managed,
                      std::optional<HeadHandle> handle, const char *label) -> bool {
        if (!pos.is_finite()) {
            return false;
        }
        if (root) {
            float dist = pos.sub(*root).length();
            if (dist > 5.0f) {
                check.notes.push_back(fmt("%s: posisi terlalu jauh dari root (%.2f m)", label,
                                          dist));
                return false;
            }
        }
        check.world = pos;
        check.source = std::move(source);
        check.managed_transform = managed;
        check.handle = std::move(handle);
        return true;
    };
    auto try_wrapper = [&](uint64_t field_offset, const char *label) -> bool {
        auto wrapper = mem_u64(mem, player + field_offset);
        if (!wrapper || !is_user_ptr(*wrapper)) {
            return false;
        }
        auto managed = mem_u64(mem, *wrapper + OFF_ITRANSFORM_NODE_TRANSFORM);
        if (!managed || !is_user_ptr(*managed)) {
            return false;
        }
        auto native = managed_to_native(mem, *managed);
        if (!native) {
            return false;
        }
        auto pos = reader.world_position(mem, *native);
        if (!pos) {
            return false;
        }
        std::string source = fmt("%s@0x%llX", label,
                                 static_cast<unsigned long long>(field_offset));
        return accept(*pos, std::move(source), *managed,
                      HeadHandle{HeadHandle::Kind::Managed, *managed}, label);
    };

    if (try_wrapper(OFF_HEAD_TF_NODE, "GetHeadTF")) {
        return check;
    }
    if (try_wrapper(OFF_HEAD_BONE_NODE, "get_HeadBoneTransform")) {
        return check;
    }

    const std::pair<const char *, uint64_t> getters[2] = {
        {"GetHeadTF", RVA_GET_HEAD_TF},
        {"get_HeadBoneTransform", RVA_GET_HEAD_BONE_TRANSFORM},
    };
    for (const auto &getter : getters) {
        auto managed = getter_managed_transform(mem, player, getter.first, getter.second,
                                                check.notes);
        if (!managed) {
            continue;
        }
        auto native = managed_to_native(mem, *managed);
        if (!native) {
            check.notes.push_back(fmt("%s: managed Transform tanpa m_CachedPtr", getter.first));
            continue;
        }
        auto pos = reader.world_position(mem, *native);
        if (!pos) {
            check.notes.push_back(fmt("%s: world position gagal (native 0x%llX)", getter.first,
                                      static_cast<unsigned long long>(*native)));
            continue;
        }
        std::string source = fmt("%s@0x%llX", getter.first,
                                 static_cast<unsigned long long>(getter.second));
        if (accept(*pos, std::move(source), *managed,
                   HeadHandle{HeadHandle::Kind::Managed, *managed}, getter.first)) {
            return check;
        }
    }

    if (!root) {
        check.notes.push_back("fallback ITransformNode: root tidak tersedia");
        return check;
    }

    std::vector<std::pair<uint64_t, Vec3>> candidates;
    for (uint64_t off : PLAYER_ITRANSFORM_NODE_OFFSETS) {
        if (off == OFF_HEAD_TF_NODE || off == OFF_HEAD_BONE_NODE) {
            continue;
        }
        auto wrapper = mem_u64(mem, player + off);
        if (!wrapper || !is_user_ptr(*wrapper)) {
            continue;
        }
        auto managed_transform = mem_u64(mem, *wrapper + OFF_ITRANSFORM_NODE_TRANSFORM);
        if (!managed_transform) {
            continue;
        }
        auto native = managed_to_native(mem, *managed_transform);
        if (!native) {
            continue;
        }
        auto pos = reader.world_position(mem, *native);
        if (pos) {
            candidates.emplace_back(off, *pos);
        }
    }
    auto picked = pick_head_fallback(*root, candidates);
    if (picked) {
        check.world = picked->second;
        check.source = fmt("ITransformNode@0x%llX",
                           static_cast<unsigned long long>(picked->first));
        check.handle = HeadHandle{HeadHandle::Kind::NodeField, picked->first};
        return check;
    }
    check.notes.push_back(fmt("fallback ITransformNode: tidak ada kandidat kepala dari %zu "
                              "transform",
                              candidates.size()));
    return check;
}

namespace {

struct PartGetter {
    const char *label;
    uint64_t rva;
};

const std::vector<PartGetter> &getters_for_part(HitPart part) {
    static const std::vector<std::vector<PartGetter>> table = {
        // Head
        {{"GetHeadTF", RVA_GET_HEAD_TF}, {"get_HeadBoneTransform", RVA_GET_HEAD_BONE_TRANSFORM}},
        // Neck
        {{"get_NeckBone", RVA_GET_NECK_BONE}},
        // Chest
        {{"get_SpineBoneTransform", RVA_GET_SPINE_BONE_TRANSFORM},
         {"get_BipBoneTransform", RVA_GET_BIP_BONE_TRANSFORM},
         {"get_BipTransform", RVA_GET_BIP_TRANSFORM}},
        // Hips
        {{"GetHipTF", RVA_GET_HIP_TF}, {"get_HipsBoneTransform", RVA_GET_HIPS_BONE_TRANSFORM}},
        // LeftArm
        {{"get_ArmBoneLeft", RVA_GET_ARM_BONE_LEFT}},
        // LeftForeArm
        {{"get_LeftForeArmTF", RVA_GET_LEFT_FOREARM_TF}},
        // RightArm
        {{"get_ArmBoneRight", RVA_GET_ARM_BONE_RIGHT}},
        // RightForeArm
        {{"get_RightForeArmTF", RVA_GET_RIGHT_FOREARM_TF}},
        // LeftUpLeg
        {{"get_LegBoneLeft", RVA_GET_LEG_BONE_LEFT}},
        // LeftLeg
        {{"GetLeftAnkleTF", RVA_GET_LEFT_ANKLE_TF}, {"get_LegBoneLeft", RVA_GET_LEG_BONE_LEFT}},
        // RightUpLeg
        {{"get_LegBoneRight", RVA_GET_LEG_BONE_RIGHT}},
        // RightLeg
        {{"GetRightAnkleTF", RVA_GET_RIGHT_ANKLE_TF}, {"get_LegBoneRight", RVA_GET_LEG_BONE_RIGHT}},
        // LeftFoot
        {{"get_FootBoneLeft", RVA_GET_FOOT_BONE_LEFT}, {"GetLeftToeTF", RVA_GET_LEFT_TOE_TF}},
        // RightFoot
        {{"get_FootBoneRight", RVA_GET_FOOT_BONE_RIGHT}, {"GetRightToeTF", RVA_GET_RIGHT_TOE_TF}},
        // LeftHand
        {{"get_HandBoneLeft", RVA_GET_HAND_BONE_LEFT}, {"get_LeftHandTF", RVA_GET_LEFT_HAND_TF}},
        // RightHand
        {{"get_HandBoneRight", RVA_GET_HAND_BONE_RIGHT}, {"get_RightHandTF", RVA_GET_RIGHT_HAND_TF}},
        // LeftClav: diturunkan dari tengah Chest dan LeftArm.
        {},
        // RightClav: diturunkan dari tengah Chest dan RightArm.
        {},
        // WeakPoint: titik lemah = kepala.
        {{"GetHeadTF", RVA_GET_HEAD_TF}, {"get_HeadBoneTransform", RVA_GET_HEAD_BONE_TRANSFORM}},
    };
    int index = static_cast<int>(part);
    if (index < 0 || index >= static_cast<int>(table.size())) {
        return table[0];
    }
    return table[index];
}

Vec3 lerp_vec(const Vec3 &a, const Vec3 &b, float t) {
    return a.add(b.sub(a).scale(t));
}

} // namespace

const char *hit_part_id(HitPart part) {
    static const char *names[] = {
        "head",          "neck",         "chest",        "hips",
        "left_arm",      "left_forearm", "right_arm",    "right_forearm",
        "left_upleg",    "left_leg",     "right_upleg",  "right_leg",
        "left_foot",     "right_foot",   "left_hand",    "right_hand",
        "left_clav",     "right_clav",   "weakpoint",
    };
    int index = static_cast<int>(part);
    if (index < 0 || index >= HIT_PART_COUNT) {
        index = 0;
    }
    return names[index];
}

const char *hit_part_label(HitPart part) {
    static const char *labels[] = {
        "Head",          "Neck",          "Chest",         "Hips",
        "Left Arm",      "Left Forearm",  "Right Arm",     "Right Forearm",
        "Left Thigh",    "Left Shin",     "Right Thigh",   "Right Shin",
        "Left Foot",     "Right Foot",    "Left Hand",     "Right Hand",
        "Left Clavicle", "Right Clavicle", "Weak Point",
    };
    int index = static_cast<int>(part);
    if (index < 0 || index >= HIT_PART_COUNT) {
        index = 0;
    }
    return labels[index];
}

HitPart hit_part_at(int index) {
    if (index < 0 || index >= HIT_PART_COUNT) {
        return HitPart::Head;
    }
    return static_cast<HitPart>(index);
}

HitPartCheck player_hit_part_position(const ProcessMem &mem, TransformReader &reader,
                                      uint64_t player, HitPart part,
                                      const std::optional<Vec3> &root,
                                      const std::optional<Vec3> &head, bool with_notes) {
    HitPartCheck check;
    if (static_cast<int>(part) < 0 || static_cast<int>(part) >= HIT_PART_COUNT) {
        part = HitPart::Head;
    }

    auto plausible = [&](const Vec3 &pos) {
        if (!pos.is_finite()) {
            return false;
        }
        if (root && pos.sub(*root).length() > 4.5f) {
            return false;
        }
        return true;
    };

    for (const auto &getter : getters_for_part(part)) {
        EmuOutcome out;
        std::string err;
        if (!call_method(mem, getter.rva, {player}, MAX_PLAYER_METHOD_STEPS, out, &err)) {
            if (with_notes) {
                check.notes.push_back(fmt("%s: %s", getter.label, err.c_str()));
            }
            continue;
        }
        if (!is_user_ptr(out.x0) || (out.x0 & 7) != 0) {
            if (with_notes) {
                check.notes.push_back(fmt("%s: hasil 0x%llX bukan pointer", getter.label,
                                          static_cast<unsigned long long>(out.x0)));
            }
            continue;
        }
        auto native = managed_to_native(mem, out.x0);
        if (!native) {
            if (with_notes) {
                check.notes.push_back(fmt("%s: managed Transform tanpa m_CachedPtr", getter.label));
            }
            continue;
        }
        auto pos = reader.world_position(mem, *native);
        if (!pos || !plausible(*pos)) {
            if (with_notes) {
                check.notes.push_back(fmt("%s: world position tidak valid (native 0x%llX)",
                                          getter.label,
                                          static_cast<unsigned long long>(*native)));
            }
            continue;
        }
        check.world = *pos;
        check.handle = HeadHandle{HeadHandle::Kind::Managed, out.x0};
        check.source = fmt("%s@0x%llX", getter.label,
                           static_cast<unsigned long long>(getter.rva));
        return check;
    }

    if (part == HitPart::LeftClav || part == HitPart::RightClav) {
        const HitPart arm_part =
            part == HitPart::LeftClav ? HitPart::LeftArm : HitPart::RightArm;
        auto chest =
            player_hit_part_position(mem, reader, player, HitPart::Chest, root, head, false);
        auto arm = player_hit_part_position(mem, reader, player, arm_part, root, head, false);
        if (chest.world && arm.world) {
            check.world = lerp_vec(*chest.world, *arm.world, 0.5f);
            check.source = "mid(Chest,Arm)";
            return check;
        }
        if (with_notes) {
            check.notes.push_back("Clav: Chest/arm tidak tersedia untuk fallback");
        }
        return check;
    }

    if (part == HitPart::Head || part == HitPart::WeakPoint) {
        if (head && plausible(*head)) {
            check.world = *head;
            check.source = "head-fallback";
        }
        return check;
    }

    if (root && head && head->is_finite()) {
        float t = -1.0f;
        if (part == HitPart::Neck) {
            t = 0.88f;
        } else if (part == HitPart::Chest) {
            t = 0.68f;
        } else if (part == HitPart::Hips) {
            t = 0.50f;
        }
        if (t >= 0.0f) {
            check.world = lerp_vec(*root, *head, t);
            check.source = "root/head-fallback";
        }
    }
    if (!check.world && with_notes) {
        check.notes.push_back(fmt("%s: tidak ada transform yang valid", hit_part_id(part)));
    }
    return check;
}

std::optional<Vec3> resolve_head_handle(const ProcessMem &mem, TransformReader &reader,
                                        uint64_t player, const HeadHandle &handle) {
    uint64_t managed = 0;
    if (handle.kind == HeadHandle::Kind::Managed) {
        managed = handle.value;
    } else {
        uint64_t wrapper = 0;
        if (!is_user_ptr(player) || player > UINT64_MAX - handle.value ||
            !mem.read_u64(player + handle.value, wrapper) || !is_user_ptr(wrapper)) {
            return std::nullopt;
        }
        if (!mem.read_u64(wrapper + 0x10, managed)) {
            return std::nullopt;
        }
    }
    auto native = managed_to_native(mem, managed);
    if (!native) {
        return std::nullopt;
    }
    auto pos = reader.world_position(mem, *native);
    if (!pos || !pos->is_finite()) {
        return std::nullopt;
    }
    return pos;
}

std::optional<Quat> current_aim(const ProcessMem &mem, uint64_t local) {
    uint8_t raw[16];
    if (!mem.read(local + OFF_CURRENT_AIM_ROTATION, raw, sizeof(raw))) {
        return std::nullopt;
    }
    float f[4];
    std::memcpy(f, raw, sizeof(f));
    Quat q{f[0], f[1], f[2], f[3]};
    if (!q.is_finite()) {
        return std::nullopt;
    }
    float len = q.length();
    if (len < 0.5f || len > 1.5f) {
        return std::nullopt;
    }
    return q.normalized();
}

std::optional<Quat> current_visual_aim(const ProcessMem &mem, uint64_t local) {
    uint8_t raw[16];
    if (mem.read(local + OFF_CAMERA_AIM_ROTATION, raw, sizeof(raw))) {
        float f[4];
        std::memcpy(f, raw, sizeof(f));
        Quat q{f[0], f[1], f[2], f[3]};
        float len = q.length();
        if (q.is_finite() && len >= 0.5f && len <= 1.5f) {
            return q.normalized();
        }
    }
    return current_aim(mem, local);
}

bool write_aim(ProcessMem &mem, uint64_t local, const Quat &rotation) {
    auto normalized = rotation.normalized();
    if (!normalized) {
        return false;
    }
    float f[4] = {normalized->x, normalized->y, normalized->z, normalized->w};
    return mem.write(local + OFF_CURRENT_AIM_ROTATION, f, sizeof(f));
}

AimOrigin aim_origin(const ProcessMem &mem, TransformReader &reader, uint64_t local,
                     const std::optional<Vec3> &root) {
    AimOrigin origin;
    uint64_t managed = 0;
    if (mem.read_u64(local + OFF_MAIN_CAMERA_TRANSFORM, managed)) {
        auto native = managed_to_native(mem, managed);
        if (native) {
            origin.camera = reader.world_position(mem, *native);
        }
    }
    if (origin.camera && origin.camera->is_finite()) {
        if (!root || origin.camera->sub(*root).length() <= 6.0f) {
            origin.pos = origin.camera;
            origin.source = "MainCameraTransform@0x460";
            return origin;
        }
    }
    if (root) {
        origin.pos = root->add({0.0f, 1.45f, 0.0f});
        origin.source = "root+1.45";
        return origin;
    }
    if (origin.camera && origin.camera->is_finite()) {
        origin.pos = origin.camera;
        origin.source = "MainCameraTransform(jauh)";
        return origin;
    }
    origin.source = "unavailable";
    return origin;
}

std::optional<std::string> read_il2cpp_string(const Memory &mem, uint64_t managed) {
    if (!is_user_ptr(managed) || (managed & 3) != 0) {
        return std::nullopt;
    }
    uint8_t len_bytes[4];
    if (!mem.read(managed + 0x10, len_bytes, 4)) {
        return std::nullopt;
    }
    int32_t length = static_cast<int32_t>(
        static_cast<uint32_t>(len_bytes[0]) | (static_cast<uint32_t>(len_bytes[1]) << 8) |
        (static_cast<uint32_t>(len_bytes[2]) << 16) | (static_cast<uint32_t>(len_bytes[3]) << 24));
    if (length <= 0 || length > 96) {
        return std::nullopt;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(length) * 2);
    if (!mem.read(managed + 0x14, raw.data(), raw.size())) {
        return std::nullopt;
    }
    std::string out;
    out.reserve(static_cast<size_t>(length) * 2);
    auto unit_at = [&](size_t i) -> uint32_t {
        return static_cast<uint32_t>(raw[i * 2]) | (static_cast<uint32_t>(raw[i * 2 + 1]) << 8);
    };
    auto append_utf8 = [&](uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    };
    for (size_t i = 0; i < static_cast<size_t>(length); ++i) {
        uint32_t c = unit_at(i);
        uint32_t cp = c;
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 >= static_cast<size_t>(length)) {
                return std::nullopt;
            }
            uint32_t low = unit_at(i + 1);
            if (low < 0xDC00 || low > 0xDFFF) {
                return std::nullopt;
            }
            cp = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            ++i;
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            return std::nullopt;
        }
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
            return std::nullopt;
        }
        append_utf8(cp);
        if (out.size() > 256) {
            return std::nullopt;
        }
    }
    std::string trimmed = trim_ascii(out);
    if (trimmed.empty()) {
        return std::nullopt;
    }
    return trimmed;
}

std::string read_player_name(const ProcessMem &mem, uint64_t player, std::string *source) {
    uint64_t managed = 0;
    if (mem.read_u64(player + OFF_ORIGINAL_NICKNAME, managed)) {
        if (auto name = read_il2cpp_string(mem, managed)) {
            if (source) *source = "OriginalNickName@0x510";
            return *name;
        }
    }
    EmuOutcome out;
    if (call_method(mem, RVA_GET_NICKNAME, {player}, MAX_PLAYER_METHOD_STEPS, out)) {
        if (auto name = read_il2cpp_string(mem, out.x0)) {
            if (source) *source = "get_NickName@0x7219684";
            return *name;
        }
    }
    if (source) *source = "unavailable";
    return {};
}

namespace {

std::string normalize_weapon_token(const std::string &name) {
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

} // namespace

bool weapon_name_in_whitelist(const std::string &name, uint64_t mask, bool all_weapons) {
    if (all_weapons) {
        return true;
    }
    std::string normalized = normalize_weapon_token(name);
    if (normalized.empty()) {
        return false;
    }
    for (size_t i = 0; i < WEAPON_WHITELIST.size(); ++i) {
        if ((mask & (uint64_t{1} << i)) == 0) {
            continue;
        }
        const WeaponWhitelistEntry &entry = WEAPON_WHITELIST[i];
        for (const char *candidate : {entry.label, entry.alias, entry.alias2}) {
            if (!candidate) {
                continue;
            }
            std::string token = normalize_weapon_token(candidate);
            if (!token.empty() && normalized.find(token) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

std::vector<uint64_t> read_weapon_profile_ptrs(const Memory &mem, uint64_t weapon) {
    std::vector<uint64_t> out;
    auto add = [&](uint64_t ptr) {
        if (!is_user_ptr(ptr) || (ptr & 7) != 0) {
            return;
        }
        if (std::find(out.begin(), out.end(), ptr) == out.end()) {
            out.push_back(ptr);
        }
    };
    if (!is_user_ptr(weapon)) {
        return out;
    }
    if (auto profile = mem_u64(mem, weapon + OFF_WEAPON_GUN_FEEL_PROFILE)) {
        add(*profile);
    }
    if (auto gun_feel = mem_u64(mem, weapon + OFF_WEAPON_GUN_FEEL)) {
        if (is_user_ptr(*gun_feel) && (*gun_feel & 7) == 0) {
            if (auto profile = mem_u64(mem, *gun_feel + 0x18)) {
                add(*profile);
            }
            if (auto profile = mem_u64(mem, *gun_feel + 0x20)) {
                add(*profile);
            }
        }
    }
    return out;
}

std::optional<uint64_t> read_player_weapon_ptr(const ProcessMem &mem, uint64_t player,
                                               std::string *source) {
    if (!is_user_ptr(player)) {
        if (source) *source = "weapon:unavailable";
        return std::nullopt;
    }
    if (auto holder = mem_u64(mem, player + OFF_ACTIVE_UI_SIGHTING_WEAPON)) {
        if (is_user_ptr(*holder) && (*holder & 7) == 0) {
            if (source) *source = "ActiveUISightingWeapon@0x678";
            return *holder;
        }
    }
    EmuOutcome out;
    if (call_method(mem, RVA_GET_ACTIVE_WEAPON, {player}, MAX_PLAYER_METHOD_STEPS, out) &&
        is_user_ptr(out.x0) && (out.x0 & 7) == 0) {
        if (source) *source = "GetActiveWeapon";
        return out.x0;
    }
    if (call_method(mem, RVA_GET_WEAPON_ON_HAND, {player}, MAX_PLAYER_METHOD_STEPS, out) &&
        is_user_ptr(out.x0) && (out.x0 & 7) == 0) {
        if (source) *source = "GetWeaponOnHand";
        return out.x0;
    }
    if (source) *source = "weapon:unavailable";
    return std::nullopt;
}

std::string read_weapon_name(const ProcessMem &mem, uint64_t weapon, std::string *source) {
    if (!is_user_ptr(weapon)) {
        if (source) *source = "name-unavailable";
        return {};
    }
    EmuOutcome out;
    if (call_method(mem, RVA_GET_RESOLVED_WEAPON_NAME, {weapon}, MAX_WEAPON_NAME_STEPS, out)) {
        if (auto name = read_il2cpp_string(mem, out.x0)) {
            if (source) *source = "GetResolvedWeaponName";
            return *name;
        }
    }
    for (uint64_t off : WEAPON_STRING_FIELDS) {
        uint64_t managed = 0;
        if (!mem.read_u64(weapon + off, managed)) {
            continue;
        }
        if (auto name = read_il2cpp_string(mem, managed)) {
            if (source) {
                *source = fmt("field@0x%llX", static_cast<unsigned long long>(off));
            }
            return *name;
        }
    }
    if (source) *source = "name-unavailable";
    return {};
}

std::string read_player_weapon(const ProcessMem &mem, uint64_t player, std::string *source) {
    std::string weapon_source;
    auto weapon = read_player_weapon_ptr(mem, player, &weapon_source);
    if (!weapon) {
        if (source) *source = "weapon:unavailable";
        return {};
    }
    std::string name_source;
    std::string name = read_weapon_name(mem, *weapon, &name_source);
    if (source) *source = weapon_source + "/" + name_source;
    return name;
}

std::vector<AimColliderCandidate> read_aim_assist_colliders(const Memory &mem, uint64_t local) {
    std::vector<AimColliderCandidate> out;
    if (!is_user_ptr(local)) {
        return out;
    }
    auto read_u64_at = [&](uint64_t addr, uint64_t &value) {
        return mem.read(addr, &value, sizeof(value));
    };
    auto read_i32_at = [&](uint64_t addr, int32_t &value) {
        return mem.read(addr, &value, sizeof(value));
    };
    auto add_from_assist = [&](uint64_t assist) {
        if (!is_user_ptr(assist) || (assist & 7) != 0) {
            return;
        }
        for (uint64_t list_off : OFF_AIM_ASSIST_SCAN_LISTS) {
            if (out.size() >= 64) {
                return;
            }
            uint64_t list = 0;
            if (!read_u64_at(assist + list_off, list) || !is_user_ptr(list) ||
                (list & 7) != 0) {
                continue;
            }
            uint64_t items = 0;
            int32_t size = 0;
            if (!read_u64_at(list + OFF_LIST_ITEMS, items) || !is_user_ptr(items) ||
                (items & 7) != 0 || !read_i32_at(list + OFF_LIST_SIZE, size)) {
                continue;
            }
            int32_t array_len = 0;
            if (size <= 0 || size > 128 || !read_i32_at(items + 0x18, array_len) ||
                array_len < 0 || size > array_len) {
                continue;
            }
            for (int32_t i = 0; i < size && out.size() < 64; ++i) {
                uint64_t item = 0;
                if (!read_u64_at(items + 0x20 + static_cast<uint64_t>(i) * 8, item) ||
                    !is_user_ptr(item) || (item & 7) != 0) {
                    continue;
                }
                uint64_t collider = 0;
                if (!read_u64_at(item + OFF_SCAN_COLLIDER, collider) ||
                    !is_user_ptr(collider) || (collider & 7) != 0) {
                    continue;
                }
                float xyz[3]{};
                if (!mem.read(item + OFF_SCAN_POINT, xyz, sizeof(xyz))) {
                    continue;
                }
                Vec3 point{xyz[0], xyz[1], xyz[2]};
                if (!point.is_finite()) {
                    continue;
                }
                bool duplicate = false;
                for (const auto &existing : out) {
                    if (existing.collider == collider) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) {
                    out.push_back({collider, point});
                }
            }
        }
    };
    uint64_t assist = 0;
    if (read_u64_at(local + OFF_PLAYER_AIM_ASSIST, assist)) {
        add_from_assist(assist);
    }
    if (read_u64_at(local + OFF_PLAYER_AIM_ASSIST_SIGHTING, assist)) {
        add_from_assist(assist);
    }
    return out;
}

std::optional<uint64_t> select_aim_collider_near(
    const std::vector<AimColliderCandidate> &candidates, const Vec3 &part_point,
    float max_distance) {
    if (!part_point.is_finite() || !(max_distance > 0.0f)) {
        return std::nullopt;
    }
    std::optional<uint64_t> best;
    float best_dist = max_distance;
    for (const auto &candidate : candidates) {
        if (!candidate.collider || !candidate.point.is_finite()) {
            continue;
        }
        float dist = candidate.point.sub(part_point).length();
        if (std::isfinite(dist) && dist <= best_dist) {
            best_dist = dist;
            best = candidate.collider;
        }
    }
    return best;
}

bool AimColliderWriter::apply(ProcessMem &mem, uint64_t target, uint64_t collider) {
    if (!is_user_ptr(target) || !is_user_ptr(collider) || (target & 7) != 0 ||
        (collider & 7) != 0) {
        return false;
    }
    if (target_ != 0 && (target_ != target || collider_ != collider)) {
        release(mem);
    }
    uint64_t current = 0;
    if (!mem.read_u64(target + OFF_ATTACKABLE_LOCKED_AIM_COLLIDER, current) ||
        !is_user_ptr(current)) {
        return false;
    }
    if (current == collider) {
        return true;
    }
    if (!wrote_) {
        original_ = current;
    }
    if (!mem.write(target + OFF_ATTACKABLE_LOCKED_AIM_COLLIDER, &collider, sizeof(collider))) {
        return false;
    }
    uint64_t check = 0;
    if (!mem.read_u64(target + OFF_ATTACKABLE_LOCKED_AIM_COLLIDER, check) || check != collider) {
        return false;
    }
    target_ = target;
    collider_ = collider;
    wrote_ = true;
    return true;
}

void AimColliderWriter::release(ProcessMem &mem) {
    if (wrote_ && target_ != 0 && collider_ != 0) {
        uint64_t current = 0;
        if (mem.read_u64(target_ + OFF_ATTACKABLE_LOCKED_AIM_COLLIDER, current) &&
            current == collider_) {
            mem.write(target_ + OFF_ATTACKABLE_LOCKED_AIM_COLLIDER, &original_, sizeof(original_));
        }
    }
    reset();
}

void AimColliderWriter::reset() {
    target_ = 0;
    collider_ = 0;
    original_ = 0;
    wrote_ = false;
}

std::string AimAssistModeTuner::update(ProcessMem &mem, uint64_t local, bool enabled) {
    if (!is_user_ptr(local) || (local & 7) != 0) {
        if (patched_) {
            restore(mem);
        }
        return {};
    }
    if (local_ != 0 && local_ != local) {
        restore(mem);
    }
    if (!enabled) {
        if (patched_) {
            restore(mem);
            return "sniper aim assist: off";
        }
        return {};
    }
    int32_t mode = 0;
    if (!mem.read_i32(local + OFF_PLAYER_AIM_ASSIST_MODE, mode)) {
        return {};
    }
    if (mode == 0) {
        if (!patched_) {
            local_ = local;
            original_ = 0;
            patched_ = true;
            return "sniper aim assist: AllOn";
        }
        return {};
    }
    if (!patched_) {
        local_ = local;
        original_ = mode;
    }
    int32_t all_on = 0;
    if (!mem.write(local + OFF_PLAYER_AIM_ASSIST_MODE, &all_on, sizeof(all_on))) {
        return {};
    }
    int32_t check = 1;
    if (!mem.read_i32(local + OFF_PLAYER_AIM_ASSIST_MODE, check) || check != 0) {
        return {};
    }
    if (!patched_) {
        patched_ = true;
        return fmt("sniper aim assist: mode %d -> AllOn", original_);
    }
    return {};
}

void AimAssistModeTuner::restore(ProcessMem &mem) {
    if (patched_ && local_ != 0) {
        int32_t current = 0;
        if (mem.read_i32(local_ + OFF_PLAYER_AIM_ASSIST_MODE, current) && current == 0) {
            mem.write(local_ + OFF_PLAYER_AIM_ASSIST_MODE, &original_, sizeof(original_));
        }
    }
    reset();
}

void AimAssistModeTuner::reset() {
    local_ = 0;
    original_ = 0;
    patched_ = false;
}

namespace {

bool weapon_profile_bool_block_valid(const Memory &mem, uint64_t profile) {
    if (!is_user_ptr(profile) || (profile & 7) != 0) {
        return false;
    }
    uint8_t block[9]{};
    if (!mem.read(profile + OFF_GUN_FEEL_ENABLE_RECOIL, block, sizeof(block))) {
        return false;
    }
    for (uint8_t b : block) {
        if (b > 1) {
            return false;
        }
    }
    return true;
}

} // namespace

std::string WeaponTuner::update(ProcessMem &mem, uint64_t player, bool no_spread, bool no_recoil,
                                bool all_weapons, uint64_t whitelist_mask) {
    if (!is_user_ptr(player) || (!no_spread && !no_recoil)) {
        bool had_state = !patches_.empty() || weapon_ != 0;
        restore(mem);
        reset();
        return had_state ? "weapon tuner: off" : std::string();
    }

    std::string weapon_source;
    auto weapon = read_player_weapon_ptr(mem, player, &weapon_source);
    if (!weapon) {
        bool had_state = !patches_.empty() || weapon_ != 0;
        restore(mem);
        reset();
        return had_state ? "weapon tuner: no active weapon" : std::string();
    }
    if (*weapon != weapon_) {
        restore(mem);
        reset();
        weapon_ = *weapon;
        resolved_weapon_ = weapon_;
        std::string name_source;
        weapon_name_ = read_weapon_name(mem, weapon_, &name_source);
    }

    const bool eligible = weapon_name_in_whitelist(weapon_name_, whitelist_mask, all_weapons);
    const std::string key =
        fmt("%llX|%d%d|%d|%llX", static_cast<unsigned long long>(weapon_), no_spread ? 1 : 0,
            no_recoil ? 1 : 0, all_weapons ? 1 : 0,
            static_cast<unsigned long long>(whitelist_mask));
    const bool key_changed = key != status_key_;
    const bool had_active = !patches_.empty();
    if (key_changed) {
        restore(mem);
        status_key_ = key;
    } else if (!patches_.empty()) {
        bool intact = true;
        for (const Patch &patch : patches_) {
            uint8_t value = 1;
            if (!mem.read(patch.addr, &value, 1) || value != 0) {
                intact = false;
                break;
            }
        }
        if (intact) {
            return {};
        }
        restore(mem);
    }

    const std::string label = weapon_name_.empty() ? "unknown" : weapon_name_;
    if (!eligible) {
        return key_changed ? "weapon tuner: " + label + " not whitelisted" : std::string();
    }

    std::vector<uint64_t> offsets;
    if (no_recoil) {
        offsets.push_back(OFF_GUN_FEEL_ENABLE_RECOIL);
        offsets.push_back(OFF_GUN_FEEL_ENABLE_VISUAL_RECOIL);
    }
    if (no_spread) {
        offsets.push_back(OFF_GUN_FEEL_ENABLE_SPREAD);
    }
    for (uint64_t profile : read_weapon_profile_ptrs(mem, weapon_)) {
        if (!weapon_profile_bool_block_valid(mem, profile)) {
            continue;
        }
        for (uint64_t off : offsets) {
            const uint64_t addr = profile + off;
            uint8_t current = 0;
            if (!mem.read(addr, &current, 1) || current == 0) {
                continue;
            }
            const uint8_t zero = 0;
            if (!mem.write(addr, &zero, 1)) {
                continue;
            }
            patches_.push_back({addr, current});
        }
    }

    if (key_changed || (!had_active && !patches_.empty())) {
        if (patches_.empty()) {
            return "weapon tuner: " + label + " profile unavailable or already off";
        }
        return fmt("weapon tuner: %s spread=%s recoil=%s", label.c_str(),
                   no_spread ? "off" : "keep", no_recoil ? "off" : "keep");
    }
    return {};
}

void WeaponTuner::restore(ProcessMem &mem) {
    for (auto it = patches_.rbegin(); it != patches_.rend(); ++it) {
        mem.write(it->addr, &it->original, 1);
    }
    patches_.clear();
}

void WeaponTuner::reset() {
    patches_.clear();
    weapon_ = 0;
    resolved_weapon_ = 0;
    weapon_name_.clear();
    status_key_.clear();
}

CameraMatrix resolve_camera(const ProcessMem &mem, TransformReader &reader,
                            uint64_t match_game, uint64_t local_player,
                            const std::vector<Vec3> &references, std::string *note) {
    CameraMatrix result;
    uint64_t manager = 0;
    if (!mem.read_u64(match_game + OFF_MATCH_GAME_CAMERA_MANAGER, manager) ||
        !is_user_ptr(manager) || (manager & 7) != 0) {
        if (note) {
            *note = fmt("m_CameraControllerManager invalid (0x%llX)",
                        static_cast<unsigned long long>(manager));
        }
        return result;
    }

    std::vector<std::pair<std::string, uint64_t>> candidates;
    EmuOutcome out;
    std::string emu_err;
    // get_GameCamera hanya mengembalikan field manager+0x20; baca langsung dulu.
    uint64_t field_a = 0, field_b = 0;
    if (mem.read_u64(manager + OFF_CAMERA_FIELD_A, field_a)) {
        candidates.emplace_back("field@0x20", field_a);
    }
    if (mem.read_u64(manager + OFF_CAMERA_FIELD_B, field_b)) {
        candidates.emplace_back("field@0x28", field_b);
    }
    if (call_method(mem, RVA_GET_GAME_CAMERA, {manager}, MAX_PLAYER_METHOD_STEPS, out)) {
        candidates.emplace_back("get_GameCamera", out.x0);
    }

    thread_local CameraMatrix last_good;
    std::vector<uint64_t> tried;
    std::string reasons;
    for (const auto &candidate : candidates) {
        uint64_t managed = candidate.second;
        if (managed == 0) {
            continue;
        }
        if (std::find(tried.begin(), tried.end(), managed) != tried.end()) {
            continue;
        }
        tried.push_back(managed);
        uint64_t field_offset = 0;
        if (candidate.first == "field@0x20") field_offset = OFF_CAMERA_FIELD_A;
        if (candidate.first == "field@0x28") field_offset = OFF_CAMERA_FIELD_B;
        std::string why;
        if (try_managed_camera(mem, reader, managed, candidate.first, field_offset,
                               local_player, references, result, why)) {
            last_good = result;
            if (note) *note = result.source;
            return result;
        }
        if (!reasons.empty()) reasons += " | ";
        reasons += why;
    }
    if (last_good.valid) {
        result = last_good;
        result.source += "/stale";
        if (note) *note = result.source;
        return result;
    }
    if (note) {
        if (reasons.empty()) {
            reasons = emu_err.empty() ? "tidak ada kandidat camera" : emu_err;
        }
        *note = "camera tidak valid: " + reasons;
    }
    return result;
}

namespace {

std::optional<Vec3> ai_managed_position(const ProcessMem &mem, TransformReader &reader,
                                        uint64_t managed_transform) {
    if (!is_user_ptr(managed_transform)) {
        return std::nullopt;
    }
    auto native = managed_to_native(mem, managed_transform);
    if (!native) {
        return std::nullopt;
    }
    auto pos = reader.world_position(mem, *native);
    if (!pos || !pos->is_finite()) {
        return std::nullopt;
    }
    return pos;
}

std::vector<Vec3> ai_pawn_positions(const ProcessMem &mem, TransformReader &reader,
                                    uint64_t pawn) {
    std::vector<Vec3> positions;
    auto add = [&](const std::optional<Vec3> &pos) {
        if (!pos) {
            return;
        }
        for (const auto &existing : positions) {
            if (existing.sub(*pos).length() < 0.05f) {
                return;
            }
        }
        positions.push_back(*pos);
    };
    for (uint64_t off : {OFF_AI_NODE_A, OFF_AI_NODE_B}) {
        auto wrapper = mem_u64(mem, pawn + off);
        if (!wrapper || !is_user_ptr(*wrapper)) {
            continue;
        }
        auto managed = mem_u64(mem, *wrapper + OFF_ITRANSFORM_NODE_TRANSFORM);
        if (managed) {
            add(ai_managed_position(mem, reader, *managed));
        }
    }
    for (uint64_t rva : {RVA_AI_GET_HEAD_TF, RVA_AI_GET_HIP_TF}) {
        EmuOutcome out;
        if (call_method(mem, rva, {pawn}, MAX_PLAYER_METHOD_STEPS, out)) {
            add(ai_managed_position(mem, reader, out.x0));
        }
    }
    if (auto direct = mem_u64(mem, pawn + OFF_AI_TRANSFORM)) {
        add(ai_managed_position(mem, reader, *direct));
    }
    return positions;
}

std::optional<uint32_t> ai_uint_method(const ProcessMem &mem, uint64_t rva, uint64_t pawn) {
    EmuOutcome out;
    if (!call_method(mem, rva, {pawn}, MAX_PLAYER_METHOD_STEPS, out)) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(out.x0);
}

} // namespace

EspCollection collect_esp(const ProcessMem &mem, const StaticInfo &info, const GameState &state,
                          TransformReader &reader, bool verbose, const LogSink &log) {
    EspCollection col;
    col.in_match = true;
    auto vlog = [&](const std::string &line) {
        if (verbose && log) {
            log(line);
        }
    };

    auto local_root = player_root_position(mem, reader, state.local_player);
    if (local_root) {
        col.local_root = local_root->first;
        vlog(fmt("[local] root=(%.2f,%.2f,%.2f) via %s", local_root->first.x, local_root->first.y,
                 local_root->first.z, local_root->second));
    } else {
        vlog("[local] root tidak terbaca");
    }
    col.origin = aim_origin(mem, reader, state.local_player, col.local_root);
    if (col.origin.pos) {
        vlog(fmt("[local] origin=(%.2f,%.2f,%.2f) via %s", col.origin.pos->x, col.origin.pos->y,
                 col.origin.pos->z, col.origin.source.c_str()));
    } else {
        vlog("[local] origin tidak tersedia");
    }
    vlog(fmt("[local] transform layout=%s", reader.layout_name()));

    const bool teamless = is_teamless_mode(state.game_mode);
    TeamJudge judge = make_team_judge(mem, state.local_player, state.match_game, state.game_mode);
    if (judge.local_team) {
        vlog(fmt("[team] local_team=%d", *judge.local_team));
    } else {
        vlog(fmt("[team] local_team tidak terbaca: %s", judge.local_team_error.c_str()));
    }

    PlayerCandidates scan = scan_players(mem, state.match_ctx);
    for (const auto &note : scan.notes) {
        vlog("[scan] " + note);
    }
    std::string player_list;
    for (size_t i = 0; i < scan.players.size(); ++i) {
        if (i) player_list += ", ";
        player_list += fmt("0x%llX", static_cast<unsigned long long>(scan.players[i]));
    }
    vlog(fmt("[scan] total=%zu players=[%s]", scan.players.size(), player_list.c_str()));

    for (uint64_t player : scan.players) {
        if (player == state.local_player) {
            vlog(fmt("[player] 0x%llX local=1 skip", static_cast<unsigned long long>(player)));
            continue;
        }
        col.candidates++;
        if (!player_is_plausible(mem, player)) {
            col.team_unknown++;
            vlog(fmt("[player] 0x%llX implausible", static_cast<unsigned long long>(player)));
            continue;
        }
        std::string team_err;
        if (!teamless) {
            auto same_opt = is_teammate(mem, judge, player, &team_err);
            if (!same_opt) {
                col.team_unknown++;
                vlog(fmt("[player] 0x%llX team? (%s) -> skip",
                         static_cast<unsigned long long>(player), team_err.c_str()));
                continue;
            }
            if (*same_opt) {
                col.teammates++;
                vlog(fmt("[player] 0x%llX same_team=1 -> skip",
                         static_cast<unsigned long long>(player)));
                continue;
            }
        }

        LifeCheck life = player_life(mem, player);
        bool dead_getter =
            life.really_dead ? *life.really_dead : life.is_dead.value_or(false);
        bool knocked = life.knocked;
        int32_t hp = 0;
        if (dead_getter) {
            col.dead_or_knocked++;
            vlog(fmt("[player] 0x%llX dead (really_dead=%d is_dead=%d hp=%d) -> skip",
                     static_cast<unsigned long long>(player),
                     life.really_dead.value_or(false) ? 1 : 0,
                     life.is_dead.value_or(false) ? 1 : 0, life.cur_hp.value_or(-1)));
            continue;
        }
        if (knocked) {
            hp = std::max<int32_t>(0, life.cur_hp.value_or(0));
        } else if (!life.cur_hp) {
            col.life_unknown++;
            vlog(fmt("[player] 0x%llX life? (CurHP tidak terbaca) -> tetap tampil",
                     static_cast<unsigned long long>(player)));
            hp = 0;
        } else if (*life.cur_hp <= 0) {
            if (life.is_dead.has_value() && !*life.is_dead) {
                col.life_unknown++;
                vlog(fmt("[player] 0x%llX hp=0 tapi IsDead=0 -> tetap tampil",
                         static_cast<unsigned long long>(player)));
                hp = 0;
            } else {
                col.dead_or_knocked++;
                vlog(fmt("[player] 0x%llX dead (hp=%d) -> skip",
                         static_cast<unsigned long long>(player), *life.cur_hp));
                continue;
            }
        } else {
            hp = *life.cur_hp;
        }
        int32_t max_hp = (life.max_hp && *life.max_hp > 0) ? *life.max_hp : std::max<int32_t>(100, hp);
        if (max_hp < hp) {
            max_hp = hp;
        }

        VisibilityCheck vis = player_visibility(mem, player);
        bool visible = vis.visible.value_or(false);
        if (!vis.visible) {
            col.visibility_unknown++;
        } else if (!*vis.visible) {
            col.invisible++;
        }
        SkillState skill = player_skill_state(mem, player);

        std::string name_source;
        std::string weapon_source;
        std::string name = read_player_name(mem, player, &name_source);
        std::string weapon = read_player_weapon(mem, player, &weapon_source);

        auto root = player_root_position(mem, reader, player);
        if (!root) {
            col.head_failed++;
            vlog(fmt("[player] 0x%llX root gagal -> skip",
                     static_cast<unsigned long long>(player)));
            continue;
        }
        HeadCheck head = player_head_position(mem, reader, player, root->first);
        if (!head.world) {
            col.head_failed++;
            vlog(fmt("[player] 0x%llX head gagal (%s) -> skip",
                     static_cast<unsigned long long>(player), head.source.c_str()));
            continue;
        }
        float distance = -1.0f;
        if (col.origin.pos) {
            float d = head.world->sub(*col.origin.pos).length();
            if (std::isfinite(d)) {
                distance = d;
            }
        }

        EspEntity entity;
        entity.player = player;
        entity.name = std::move(name);
        entity.weapon = std::move(weapon);
        entity.head = *head.world;
        entity.root = root->first;
        entity.hp = hp;
        entity.max_hp = max_hp;
        entity.knocked = knocked;
        entity.visible = visible;
        entity.in_skill_transform = skill.in_skill_transform;
        entity.in_invincible_transform = skill.in_invincible_transform;
        entity.wearing_camouflage = skill.wearing_camouflage;
        entity.in_stealth = skill.in_stealth;
        entity.distance = distance;
        entity.head_handle = head.handle;
        col.entities.push_back(entity);

        vlog(fmt("[player] 0x%llX enemy=1 team_ok=1 hp=%d/%d knocked=%d vis=%d(%s) "
                 "skill=%d invincible=%d camo=%d stealth=%d(%d) "
                 "name=\"%s\"(%s) weapon=\"%s\"(%s) root=(%.2f,%.2f,%.2f via %s) "
                 "head=(%.2f,%.2f,%.2f via %s) dist=%.2f",
                 static_cast<unsigned long long>(player), entity.hp, entity.max_hp,
                 knocked ? 1 : 0, visible ? 1 : 0, vis.source.c_str(),
                 entity.in_skill_transform ? 1 : 0, entity.in_invincible_transform ? 1 : 0,
                 entity.wearing_camouflage ? 1 : 0, entity.in_stealth ? 1 : 0,
                 skill.stealth_count.value_or(-1),
                 entity.name.c_str(), name_source.c_str(), entity.weapon.c_str(),
                 weapon_source.c_str(), entity.root.x, entity.root.y, entity.root.z,
                 root->second, entity.head.x, entity.head.y, entity.head.z, head.source.c_str(),
                 distance));
    }

    for (uint64_t pawn : scan.ai_pawns) {
        col.candidates++;
        if (!is_user_ptr(pawn)) {
            col.head_failed++;
            continue;
        }
        auto positions = ai_pawn_positions(mem, reader, pawn);
        if (positions.empty()) {
            col.head_failed++;
            vlog(fmt("[ai] 0x%llX no transform -> skip",
                     static_cast<unsigned long long>(pawn)));
            continue;
        }
        std::sort(positions.begin(), positions.end(),
                  [](const Vec3 &a, const Vec3 &b) { return a.y < b.y; });
        Vec3 root = positions.front();
        Vec3 head = positions.back();
        if (positions.size() == 1) {
            head = root.add(Vec3{0.0f, 1.6f, 0.0f});
        } else if (head.sub(root).length() > 3.0f) {
            head = root.add(Vec3{0.0f, 1.6f, 0.0f});
        }

        auto max_hp = ai_uint_method(mem, RVA_AI_GET_MAX_HP, pawn);
        auto cur_hp = ai_uint_method(mem, RVA_AI_GET_CUR_HP, pawn);
        int32_t hp = 100;
        int32_t max = 100;
        if (max_hp && *max_hp > 0) {
            max = static_cast<int32_t>(*max_hp);
        }
        if (cur_hp) {
            hp = static_cast<int32_t>(*cur_hp);
        }
        if (max < hp) {
            max = hp;
        }

        std::string name;
        if (auto str = mem_u64(mem, pawn + OFF_AI_NAME)) {
            if (auto parsed = read_il2cpp_string(mem, *str)) {
                name = *parsed;
            }
        }
        if (name.empty()) {
            name = "Dummy";
        }

        EspEntity entity;
        entity.player = pawn;
        entity.is_ai = true;
        entity.name = std::move(name);
        entity.head = head;
        entity.root = root;
        entity.hp = hp;
        entity.max_hp = max;
        entity.visible = true;
        float distance = -1.0f;
        if (col.origin.pos) {
            float d = head.sub(*col.origin.pos).length();
            if (std::isfinite(d)) {
                distance = d;
            }
        }
        entity.distance = distance;
        col.entities.push_back(entity);
        vlog(fmt("[ai] 0x%llX dummy=1 hp=%d/%d dist=%.2f name=\"%s\"",
                 static_cast<unsigned long long>(pawn), hp, max, distance, entity.name.c_str()));
    }

    std::vector<Vec3> camera_refs;
    for (const auto &entity : col.entities) {
        camera_refs.push_back(entity.head);
        if (camera_refs.size() >= 4) {
            break;
        }
    }
    if (col.local_root) {
        camera_refs.push_back(*col.local_root);
    }
    std::string camera_note;
    col.camera = resolve_camera(mem, reader, state.match_game, state.local_player, camera_refs,
                                &camera_note);
    if (col.camera.valid) {
        vlog(fmt("[camera] valid managed=0x%llX native=0x%llX source=%s",
                 static_cast<unsigned long long>(col.camera.managed_camera),
                 static_cast<unsigned long long>(col.camera.native_camera),
                 col.camera.source.c_str()));
    } else {
        vlog("[camera] " + camera_note);
    }
    vlog(fmt("[collect] candidates=%zu enemies=%zu tim=%zu dead=%zu life?=%zu vis?=%zu "
             "invisible=%zu team?=%zu head?=%zu layout=%s",
             col.candidates, col.entities.size(), col.teammates, col.dead_or_knocked,
             col.life_unknown, col.visibility_unknown, col.invisible, col.team_unknown,
             col.head_failed, reader.layout_name()));
    (void)info;
    return col;
}

bool parse_launcher_component(const std::string &stdout_text, std::string &component) {
    const std::string prefix = std::string(GAME_PACKAGE) + "/";
    std::string found;
    size_t pos = 0;
    while (pos <= stdout_text.size()) {
        size_t nl = stdout_text.find('\n', pos);
        std::string line = stdout_text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        line = trim_ascii(line);
        if (line.rfind(prefix, 0) == 0) {
            found = line;
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    if (!found.empty() && valid_component(found)) {
        component = found;
        return true;
    }
    return false;
}

bool launch_game(std::string &how, std::string &err) {
    CommandResult resolved = run_command(
        {"/system/bin/cmd", "package", "resolve-activity", "--brief", "-a",
         "android.intent.action.MAIN", "-c", "android.intent.category.LAUNCHER", GAME_PACKAGE},
        true, false);
    if (resolved.ok) {
        std::string component;
        if (parse_launcher_component(resolved.output, component)) {
            CommandResult started =
                run_command({"/system/bin/am", "start", "-n", component.c_str()}, false, false);
            if (started.ok) {
                how = "am start -n " + component;
                return true;
            }
        }
    }
    CommandResult monkey =
        run_command({"/system/bin/monkey", "-p", GAME_PACKAGE, "-c",
                     "android.intent.category.LAUNCHER", "1"},
                    false, false);
    if (monkey.ok) {
        how = "monkey";
        return true;
    }
    err = "gagal meluncurkan game lewat am start maupun monkey";
    return false;
}



} // namespace esp
