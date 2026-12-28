#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

#include "core/mem.hpp"

namespace esp {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3 add(const Vec3 &o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 sub(const Vec3 &o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 scale(float s) const { return {x * s, y * s, z * s}; }
    Vec3 mul_component(const Vec3 &o) const { return {x * o.x, y * o.y, z * o.z}; }
    float dot(const Vec3 &o) const { return x * o.x + y * o.y + z * o.z; }
    Vec3 cross(const Vec3 &o) const {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
    float length_sq() const { return dot(*this); }
    float length() const { return std::sqrt(length_sq()); }
    bool is_finite() const {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
    }
    std::optional<Vec3> normalized() const {
        float len = length();
        if (!std::isfinite(len) || len < 1e-6f) {
            return std::nullopt;
        }
        Vec3 out = scale(1.0f / len);
        if (!out.is_finite()) {
            return std::nullopt;
        }
        return out;
    }
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    bool is_finite() const {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(w);
    }
    float length() const {
        return std::sqrt(x * x + y * y + z * z + w * w);
    }
    std::optional<Quat> normalized() const {
        float len = length();
        if (!std::isfinite(len) || len < 1e-6f) {
            return std::nullopt;
        }
        float s = 1.0f / len;
        Quat q{x * s, y * s, z * s, w * s};
        if (!q.is_finite()) {
            return std::nullopt;
        }
        return q;
    }
    Vec3 rotate_vec(const Vec3 &v) const {
        Vec3 qv{x, y, z};
        Vec3 t = qv.cross(v).scale(2.0f);
        return v.add(t.scale(w)).add(qv.cross(t));
    }
    Quat mul(const Quat &o) const {
        return {w * o.x + x * o.w + y * o.z - z * o.y,
                w * o.y - x * o.z + y * o.w + z * o.x,
                w * o.z + x * o.y - y * o.x + z * o.w,
                w * o.w - x * o.x - y * o.y - z * o.z};
    }
    Vec3 forward() const { return rotate_vec({0.0f, 0.0f, 1.0f}); }

    static std::optional<Quat> look_rotation(const Vec3 &forward, const Vec3 &up);
};

struct TransformLayout {
    uint64_t state_ptr = 0;
    uint64_t index = 0;
    uint64_t state_node_data = 0;
    uint64_t state_parent_indices = 0;
    uint64_t node_stride = 0;

    bool operator==(const TransformLayout &o) const {
        return state_ptr == o.state_ptr && index == o.index &&
               state_node_data == o.state_node_data &&
               state_parent_indices == o.state_parent_indices &&
               node_stride == o.node_stride;
    }
};

inline constexpr TransformLayout UNITY_202X_LAYOUT{0x38, 0x40, 0x18, 0x20, 0x30};
inline constexpr TransformLayout UNITY_6_LAYOUT{0x28, 0x30, 0x18, 0x20, 0x30};

std::optional<uint64_t> managed_to_native(const Memory &mem, uint64_t managed);
struct TransformPose {
    Vec3 position;
    Quat rotation;
};
std::optional<Vec3> world_position_with_layout(const Memory &mem, uint64_t native,
                                               const TransformLayout &layout);
std::optional<TransformPose> world_pose_with_layout(const Memory &mem, uint64_t native,
                                                    const TransformLayout &layout);

class TransformReader {
public:
    std::optional<TransformLayout> layout() const { return layout_; }
    const char *layout_name() const;
    std::optional<Vec3> world_position(const Memory &mem, uint64_t native);
    std::optional<TransformPose> world_pose(const Memory &mem, uint64_t native);
    void reset() { layout_.reset(); }

private:
    std::optional<TransformLayout> layout_;
};

} // namespace esp
