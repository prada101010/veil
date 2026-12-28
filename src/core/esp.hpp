#pragma once

#include <cstdint>
#include <string>

#include "core/transform.hpp"

namespace esp {

struct ProjectedPoint {
    float x = 0.0f;
    float y = 0.0f;
    float ndc_x = 0.0f;
    float ndc_y = 0.0f;
    float clip_w = 0.0f;
};

bool valid_view_proj(const float m[16]);
bool looks_like_projection(const float m[16]);
bool looks_like_rigid_affine(const float m[16]);
bool invert_rigid_matrix(const float m[16], float out[16]);
void multiply_matrix4(const float a[16], const float b[16], float out[16]);
bool view_matrix_from_pose(const Vec3 &camera_pos, const Quat &camera_rot, float out[16]);
bool compose_view_projection(const float projection[16], const Vec3 &camera_pos,
                             const Quat &camera_rot, float out[16]);
bool project_world(const float m[16], const Vec3 &world, float screen_width, float screen_height,
                   ProjectedPoint &out);
float fov_circle_radius(const float m[16], float screen_width, float screen_height,
                        float fov_deg);

struct CameraMatrix {
    bool valid = false;
    float m[16]{};
    uint64_t managed_camera = 0;
    uint64_t native_camera = 0;
    uint64_t field_offset = 0;
    uint64_t matrix_offset = 0;
    std::string source;
};

} // namespace esp
