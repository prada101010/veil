#include "core/transform.hpp"

#include <algorithm>
#include <cstring>

namespace esp {

namespace {

constexpr int32_t kMaxNodeIndex = 1 << 22;
constexpr int kMaxHierarchyDepth = 64;

bool read_exact(const Memory &mem, uint64_t addr, void *out, size_t len) {
    if (addr < 0x1000 || addr > UINT64_MAX - len) {
        return false;
    }
    return mem.read(addr, out, len);
}

std::optional<int32_t> read_i32(const Memory &mem, uint64_t addr) {
    int32_t v = 0;
    if (!read_exact(mem, addr, &v, sizeof(v))) {
        return std::nullopt;
    }
    return v;
}

std::optional<uint64_t> read_u64(const Memory &mem, uint64_t addr) {
    uint64_t v = 0;
    if (!read_exact(mem, addr, &v, sizeof(v))) {
        return std::nullopt;
    }
    return v;
}

struct LocalNode {
    Vec3 translation;
    Quat rotation;
    Vec3 scale;
};

std::optional<LocalNode> read_node(const Memory &mem, uint64_t node_data, int32_t index,
                                   uint64_t stride) {
    if (index < 0) {
        return std::nullopt;
    }
    uint64_t offset = static_cast<uint64_t>(index) * stride;
    if (offset > UINT64_MAX - node_data) {
        return std::nullopt;
    }
    uint8_t raw[48];
    if (!read_exact(mem, node_data + offset, raw, sizeof(raw))) {
        return std::nullopt;
    }
    auto f = [&](size_t off) {
        float v = 0.0f;
        std::memcpy(&v, raw + off, sizeof(v));
        return v;
    };
    LocalNode node;
    node.translation = {f(0), f(4), f(8)};
    node.rotation = {f(16), f(20), f(24), f(28)};
    node.scale = {f(32), f(36), f(40)};
    if (!node.translation.is_finite() || !node.scale.is_finite() ||
        !node.rotation.is_finite()) {
        return std::nullopt;
    }
    auto normalized = node.rotation.normalized();
    if (!normalized) {
        return std::nullopt;
    }
    node.rotation = *normalized;
    return node;
}

struct Hierarchy {
    uint64_t node_data = 0;
    uint64_t parent_indices = 0;
    int32_t index = 0;
};

std::optional<Hierarchy> read_hierarchy(const Memory &mem, uint64_t native,
                                        const TransformLayout &layout) {
    if (!is_user_ptr(native)) {
        return std::nullopt;
    }
    auto state = read_u64(mem, native + layout.state_ptr);
    if (!state || !is_user_ptr(*state)) {
        return std::nullopt;
    }
    auto node_data = read_u64(mem, *state + layout.state_node_data);
    auto parents = read_u64(mem, *state + layout.state_parent_indices);
    auto index = read_i32(mem, native + layout.index);
    if (!node_data || !parents || !is_user_ptr(*node_data) || !is_user_ptr(*parents) || !index) {
        return std::nullopt;
    }
    if (*index < 0 || *index > kMaxNodeIndex) {
        return std::nullopt;
    }
    return Hierarchy{*node_data, *parents, *index};
}

} // namespace

std::optional<Quat> Quat::look_rotation(const Vec3 &forward, const Vec3 &up) {
    auto f = forward.normalized();
    auto up_n = up.normalized();
    if (!f || !up_n) {
        return std::nullopt;
    }
    auto r = up_n->cross(*f).normalized();
    if (!r) {
        return std::nullopt;
    }
    auto u = f->cross(*r).normalized();
    if (!u) {
        return std::nullopt;
    }

    float m00 = r->x, m01 = u->x, m02 = f->x;
    float m10 = r->y, m11 = u->y, m12 = f->y;
    float m20 = r->z, m21 = u->z, m22 = f->z;

    float trace = m00 + m11 + m22;
    Quat q;
    if (trace > 0.0f) {
        float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s};
    } else if (m00 > m11 && m00 > m22) {
        float s = std::sqrt(std::max(0.0f, 1.0f + m00 - m11 - m22)) * 2.0f;
        q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
    } else if (m11 > m22) {
        float s = std::sqrt(std::max(0.0f, 1.0f + m11 - m00 - m22)) * 2.0f;
        q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s};
    } else {
        float s = std::sqrt(std::max(0.0f, 1.0f + m22 - m00 - m11)) * 2.0f;
        q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s};
    }
    return q.normalized();
}

std::optional<uint64_t> managed_to_native(const Memory &mem, uint64_t managed) {
    if (!is_user_ptr(managed) || managed > UINT64_MAX - 0x10) {
        return std::nullopt;
    }
    auto native = read_u64(mem, managed + 0x10);
    if (!native || !is_user_ptr(*native)) {
        return std::nullopt;
    }
    return native;
}

std::optional<TransformPose> world_pose_with_layout(const Memory &mem, uint64_t native,
                                                    const TransformLayout &layout) {
    auto h = read_hierarchy(mem, native, layout);
    if (!h) {
        return std::nullopt;
    }
    auto self = read_node(mem, h->node_data, h->index, layout.node_stride);
    if (!self) {
        return std::nullopt;
    }
    Vec3 acc = self->translation;
    Quat rot = self->rotation;

    uint64_t parent_addr = h->parent_indices + static_cast<uint64_t>(h->index) * 4;
    if (parent_addr < h->parent_indices) {
        return std::nullopt;
    }
    auto parent = read_i32(mem, parent_addr);
    if (!parent) {
        return std::nullopt;
    }
    int depth = 0;
    while (*parent >= 0) {
        if (*parent > kMaxNodeIndex || depth >= kMaxHierarchyDepth) {
            return std::nullopt;
        }
        auto pnode = read_node(mem, h->node_data, *parent, layout.node_stride);
        if (!pnode) {
            return std::nullopt;
        }
        Vec3 scaled = acc.mul_component(pnode->scale);
        Vec3 rotated = pnode->rotation.rotate_vec(scaled);
        acc = pnode->translation.add(rotated);
        if (!acc.is_finite()) {
            return std::nullopt;
        }
        auto combined = pnode->rotation.mul(rot).normalized();
        if (!combined) {
            return std::nullopt;
        }
        rot = *combined;
        uint64_t next_addr = h->parent_indices + static_cast<uint64_t>(*parent) * 4;
        if (next_addr < h->parent_indices) {
            return std::nullopt;
        }
        auto next = read_i32(mem, next_addr);
        if (!next) {
            return std::nullopt;
        }
        *parent = *next;
        ++depth;
    }
    if (!acc.is_finite() || !rot.is_finite()) {
        return std::nullopt;
    }
    return TransformPose{acc, rot};
}

std::optional<Vec3> world_position_with_layout(const Memory &mem, uint64_t native,
                                               const TransformLayout &layout) {
    auto pose = world_pose_with_layout(mem, native, layout);
    if (!pose) {
        return std::nullopt;
    }
    return pose->position;
}

const char *TransformReader::layout_name() const {
    if (!layout_) {
        return "unset";
    }
    return *layout_ == UNITY_202X_LAYOUT ? "unity-202x" : "unity-6";
}

std::optional<TransformPose> TransformReader::world_pose(const Memory &mem, uint64_t native) {
    if (!is_user_ptr(native)) {
        return std::nullopt;
    }
    if (layout_) {
        if (auto p = world_pose_with_layout(mem, native, *layout_)) {
            return p;
        }
        TransformLayout other = (*layout_ == UNITY_202X_LAYOUT) ? UNITY_6_LAYOUT : UNITY_202X_LAYOUT;
        if (auto p = world_pose_with_layout(mem, native, other)) {
            layout_ = other;
            return p;
        }
        return std::nullopt;
    }
    for (const TransformLayout &candidate : {UNITY_202X_LAYOUT, UNITY_6_LAYOUT}) {
        if (auto p = world_pose_with_layout(mem, native, candidate)) {
            layout_ = candidate;
            return p;
        }
    }
    return std::nullopt;
}

std::optional<Vec3> TransformReader::world_position(const Memory &mem, uint64_t native) {
    auto pose = world_pose(mem, native);
    if (!pose) {
        return std::nullopt;
    }
    return pose->position;
}

} // namespace esp
