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
