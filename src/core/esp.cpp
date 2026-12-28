#include "core/esp.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace esp {

namespace {

bool matrix_max_abs_ok(const float m[16]) {
    float max_abs = 0.0f;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) {
            return false;
        }
        max_abs = std::max(max_abs, std::fabs(m[i]));
    }
    return max_abs >= 1e-6f && max_abs <= 1e8f;
}

float mat_get(const float m[16], int row, int col) { return m[col * 4 + row]; }
void mat_set(float m[16], int row, int col, float v) { m[col * 4 + row] = v; }

} // namespace

bool valid_view_proj(const float m[16]) {
    if (!matrix_max_abs_ok(m)) {
        return false;
    }
    // Column-major perspective view-projection. Bottom-row xyz is the negated
    // third view row (unit length); rows 0 and 1 stay orthogonal after rotation.
    const float w_len = std::sqrt(m[3] * m[3] + m[7] * m[7] + m[11] * m[11]);
    const float r0 = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
    const float r1 = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
    if (!(w_len > 0.1f) || !(r0 > 1e-4f) || !(r1 > 1e-4f) || !std::isfinite(w_len) ||
        !std::isfinite(r0) || !std::isfinite(r1)) {
        return false;
    }
    const float dot01 = m[0] * m[1] + m[4] * m[5] + m[8] * m[9];
    if (std::fabs(dot01) > 0.25f * r0 * r1) {
        return false;
    }
    return true;
}

bool looks_like_projection(const float m[16]) {
    if (!matrix_max_abs_ok(m)) {
        return false;
    }
    if (std::fabs(m[3]) > 0.05f || std::fabs(m[7]) > 0.05f ||
        std::fabs(m[15]) > 0.05f) {
        return false;
    }
    if (std::fabs(m[11]) < 0.5f || std::fabs(m[11]) > 2.0f) {
        return false;
    }
    if (!(std::fabs(m[0]) > 1e-4f) || !(std::fabs(m[5]) > 1e-4f)) {
        return false;
    }
    for (float v : {m[1], m[2], m[4], m[6], m[12], m[13]}) {
        if (std::fabs(v) > 0.05f) {
            return false;
        }
    }
    if (std::fabs(m[8]) > 0.2f || std::fabs(m[9]) > 0.2f) {
        return false;
    }
    return true;
}

bool looks_like_rigid_affine(const float m[16]) {
    if (!matrix_max_abs_ok(m)) {
        return false;
    }
    if (std::fabs(m[3]) > 0.02f || std::fabs(m[7]) > 0.02f ||
        std::fabs(m[11]) > 0.02f || std::fabs(m[15] - 1.0f) > 0.05f) {
        return false;
    }
    Vec3 r0{m[0], m[4], m[8]};
    Vec3 r1{m[1], m[5], m[9]};
    Vec3 r2{m[2], m[6], m[10]};
    const float n0 = r0.length();
    const float n1 = r1.length();
    const float n2 = r2.length();
    if (n0 < 0.9f || n0 > 1.1f || n1 < 0.9f || n1 > 1.1f || n2 < 0.9f || n2 > 1.1f) {
        return false;
    }
    if (std::fabs(r0.dot(r1)) > 0.05f || std::fabs(r0.dot(r2)) > 0.05f ||
        std::fabs(r1.dot(r2)) > 0.05f) {
        return false;
    }
    return std::isfinite(m[12]) && std::isfinite(m[13]) && std::isfinite(m[14]);
}

bool invert_rigid_matrix(const float m[16], float out[16]) {
    if (!looks_like_rigid_affine(m) || out == m) {
        return false;
    }
    float inv_r[3][3]{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            inv_r[r][c] = mat_get(m, c, r);
        }
    }
    float t[3] = {m[12], m[13], m[14]};
    float inv_t[3]{};
    for (int r = 0; r < 3; ++r) {
        inv_t[r] = -(inv_r[r][0] * t[0] + inv_r[r][1] * t[1] + inv_r[r][2] * t[2]);
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            mat_set(out, r, c, inv_r[r][c]);
        }
        mat_set(out, r, 3, 0.0f);
    }
    for (int c = 0; c < 3; ++c) {
        mat_set(out, 3, c, 0.0f);
    }
    for (int r = 0; r < 3; ++r) {
        mat_set(out, r, 3, inv_t[r]);
    }
    mat_set(out, 3, 3, 1.0f);
    return true;
}

void multiply_matrix4(const float a[16], const float b[16], float out[16]) {
    float tmp[16]{};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += mat_get(a, r, k) * mat_get(b, k, c);
            }
            mat_set(tmp, r, c, sum);
        }
    }
    std::memcpy(out, tmp, sizeof(tmp));
}

bool view_matrix_from_pose(const Vec3 &camera_pos, const Quat &camera_rot, float out[16]) {
    if (!camera_pos.is_finite() || !camera_rot.is_finite()) {
        return false;
    }
    auto rot = camera_rot.normalized();
    if (!rot) {
        return false;
    }
    const Vec3 right = rot->rotate_vec({1.0f, 0.0f, 0.0f});
    const Vec3 up = rot->rotate_vec({0.0f, 1.0f, 0.0f});
    const Vec3 fwd = rot->rotate_vec({0.0f, 0.0f, 1.0f});
    if (!right.is_finite() || !up.is_finite() || !fwd.is_finite()) {
        return false;
    }
    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    // Unity camera space: local +Z is forward, view space looks down -Z.
    mat_set(out, 0, 0, right.x);
    mat_set(out, 0, 1, right.y);
    mat_set(out, 0, 2, right.z);
    mat_set(out, 0, 3, -right.dot(camera_pos));
    mat_set(out, 1, 0, up.x);
    mat_set(out, 1, 1, up.y);
    mat_set(out, 1, 2, up.z);
    mat_set(out, 1, 3, -up.dot(camera_pos));
    mat_set(out, 2, 0, -fwd.x);
    mat_set(out, 2, 1, -fwd.y);
    mat_set(out, 2, 2, -fwd.z);
    mat_set(out, 2, 3, fwd.dot(camera_pos));
    mat_set(out, 3, 3, 1.0f);
    return true;
}

bool compose_view_projection(const float projection[16], const Vec3 &camera_pos,
                             const Quat &camera_rot, float out[16]) {
    if (!looks_like_projection(projection)) {
        return false;
    }
    float view[16]{};
    if (!view_matrix_from_pose(camera_pos, camera_rot, view)) {
        return false;
    }
    multiply_matrix4(projection, view, out);
    return valid_view_proj(out);
}

float fov_circle_radius(const float m[16], float screen_width, float screen_height,
                        float fov_deg) {
    if (!valid_view_proj(m) || screen_width <= 1.0f || screen_height <= 1.0f ||
        !std::isfinite(fov_deg)) {
        return 0.0f;
    }
    const float w_row = std::sqrt(m[3] * m[3] + m[7] * m[7] + m[11] * m[11]);
    if (!(w_row > 1e-6f)) {
        return 0.0f;
    }
    // Row norms of the view-projection upper 3x3 give the projection focal scale
    // independent of camera rotation; w_row normalizes away projection scaling.
    const float row0 = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]) / w_row;
    const float row1 = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]) / w_row;
    const float focal = (row0 * screen_width * 0.5f + row1 * screen_height * 0.5f) * 0.5f;
    if (!std::isfinite(focal) || focal <= 0.0f) {
        return 0.0f;
    }
    const float angle =
        std::clamp(fov_deg, 1.0f, 178.0f) * 0.5f * 3.14159265358979323846f / 180.0f;
    float radius = std::tan(angle) * focal;
    if (!std::isfinite(radius) || radius <= 0.0f) {
        return 0.0f;
    }
    const float max_radius = std::hypot(screen_width, screen_height) * 2.0f;
    return std::min(radius, max_radius);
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
