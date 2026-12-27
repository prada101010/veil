#include "core/esp.hpp"

#include <algorithm>
#include <cmath>

namespace esp {

bool valid_view_proj(const float m[16]) {
    float max_abs = 0.0f;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) {
            return false;
        }
        max_abs = std::max(max_abs, std::fabs(m[i]));
    }
    if (max_abs < 1e-6f || max_abs > 1e8f) {
        return false;
    }
    // Column-major perspective view-projection: m[3]/m[7] are the projection
    // center, m[11] is the -1 (or +1) w row entry, m[15] is zero.
    if (std::fabs(m[11]) < 0.1f || std::fabs(m[15]) > 0.05f) {
        return false;
    }
    return true;
}

bool project_world(const float m[16], const Vec3 &world, float screen_width, float screen_height,
                   ProjectedPoint &out) {
    if (screen_width <= 1.0f || screen_height <= 1.0f) {
        return false;
    }
    float clip_x = m[0] * world.x + m[4] * world.y + m[8] * world.z + m[12];
    float clip_y = m[1] * world.x + m[5] * world.y + m[9] * world.z + m[13];
    float clip_z = m[2] * world.x + m[6] * world.y + m[10] * world.z + m[14];
    float clip_w = m[3] * world.x + m[7] * world.y + m[11] * world.z + m[15];
    (void)clip_z;
    if (!(clip_w > 0.001f) || !std::isfinite(clip_w) || !std::isfinite(clip_x) ||
        !std::isfinite(clip_y)) {
        return false;
    }
    float ndc_x = clip_x / clip_w;
    float ndc_y = clip_y / clip_w;
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y) || std::fabs(ndc_x) > 4.0f ||
        std::fabs(ndc_y) > 4.0f) {
        return false;
    }
    out.ndc_x = ndc_x;
    out.ndc_y = ndc_y;
    out.clip_w = clip_w;
    out.x = (ndc_x + 1.0f) * 0.5f * screen_width;
    out.y = (1.0f - ndc_y) * 0.5f * screen_height;
    return true;
}

} // namespace esp
