#include "core/aim.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace esp {

namespace {

constexpr uint32_t FIRE_METHOD_STEPS = 4096;
constexpr float kPi = 3.14159265358979323846f;

std::optional<bool> read_bool_field(const ProcessMem &mem, uint64_t addr) {
    uint8_t value = 0;
    if (!mem.read_u8(addr, value)) {
        return std::nullopt;
    }
    return value != 0;
}

std::optional<uint32_t> read_u32_field(const ProcessMem &mem, uint64_t addr) {
    uint32_t value = 0;
    if (!mem.read_u32(addr, value)) {
        return std::nullopt;
    }
    return value;
}

std::optional<float> read_finite_f32_field(const ProcessMem &mem, uint64_t addr) {
    float value = 0.0f;
    if (!mem.read_f32(addr, value) || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

bool quat_close(const Quat &a, const Quat &b, float dot_threshold) {
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    return std::fabs(dot) >= dot_threshold;
}

std::optional<Quat> read_quat_at(const ProcessMem &mem, uint64_t addr) {
    float f[4]{};
    if (!mem.read(addr, f, sizeof(f))) {
        return std::nullopt;
    }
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

bool write_quat_at(ProcessMem &mem, uint64_t addr, const Quat &q) {
    auto normalized = q.normalized();
    if (!normalized) {
        return false;
    }
    float f[4] = {normalized->x, normalized->y, normalized->z, normalized->w};
    return mem.write(addr, f, sizeof(f));
}

} // namespace

FireSnapshot FireSnapshot::capture(const ProcessMem &mem, uint64_t local) {
    FireSnapshot snap;
    snap.last_fire_btn_down_time =
        read_finite_f32_field(mem, local + OFF_LAST_FIRE_BTN_DOWN_TIME);
    snap.last_smart_fire_time = read_finite_f32_field(mem, local + OFF_LAST_SMART_FIRE_TIME);
    snap.is_last_smart_fire = read_bool_field(mem, local + OFF_IS_LAST_SMART_FIRE);
    snap.aim_count = read_u32_field(mem, local + OFF_AIM_COUNT);
    snap.call_set_aim_rotation_count =
        read_u32_field(mem, local + OFF_CALL_SET_AIM_ROTATION_COUNT);
    snap.next_fire_action_from_aux_button =
        read_bool_field(mem, local + OFF_NEXT_FIRE_ACTION_FROM_AUX_BUTTON);
    snap.last_start_fire_time = read_finite_f32_field(mem, local + OFF_LAST_START_FIRE_TIME);
    snap.is_prepare_attack = read_bool_field(mem, local + OFF_IS_PREPARE_ATTACK);

    EmuOutcome out;
    if (!snap.last_start_fire_time &&
        call_method(mem, RVA_GET_LAST_START_FIRE_TIME, {local}, FIRE_METHOD_STEPS, out) &&
        std::isfinite(out.s0)) {
        snap.last_start_fire_time = out.s0;
    }
    if (!snap.is_prepare_attack &&
        call_method(mem, RVA_GET_IS_PREPARE_ATTACK, {local}, FIRE_METHOD_STEPS, out)) {
        snap.is_prepare_attack = (out.x0 & 0xFF) != 0;
    }
    return snap;
}

FireDelta diff_fire(const FireSnapshot &prev, const FireSnapshot &cur) {
    FireDelta delta;
    auto f_changed = [](const std::optional<float> &a, const std::optional<float> &b) {
        return a && b && std::isfinite(*a) && std::isfinite(*b) && *a != *b;
    };
    if (f_changed(prev.last_fire_btn_down_time, cur.last_fire_btn_down_time)) {
        delta.changed.push_back("LastFireBtnDownTime");
    }
    if (f_changed(prev.last_smart_fire_time, cur.last_smart_fire_time)) {
        delta.changed.push_back("LastSmartFireTime");
    }
    if (prev.is_last_smart_fire != cur.is_last_smart_fire) {
        delta.changed.push_back("IsLastSmartFire");
    }
    if (prev.next_fire_action_from_aux_button != cur.next_fire_action_from_aux_button) {
        delta.changed.push_back("NextFireActionFromAuxButton");
    }
    if (f_changed(prev.last_start_fire_time, cur.last_start_fire_time)) {
        delta.changed.push_back("LastStartFireTime");
    }
    // AimCount / CallSetAimRotationCount bergerak juga saat kamera digeser,
    // jadi hanya diagnostik dan tidak boleh memicu snap.
    delta.prepare_attack = cur.is_prepare_attack == true;
    return delta;
}

FireTracker::FireTracker(std::chrono::milliseconds hold) : hold_(hold) {}

bool FireTracker::update(const FireSnapshot &snap, FireClock::time_point now) {
    FireDelta delta = prev_ ? diff_fire(*prev_, snap) : FireDelta{};
    prev_ = snap;
    if (!delta.empty()) {
        armed_until_ = now + hold_;
    }
    last_delta_ = std::move(delta);
    return armed(now);
}

bool FireTracker::armed(FireClock::time_point now) const {
    return armed_until_ && now < *armed_until_;
}

void FireTracker::reset() {
    prev_.reset();
    armed_until_.reset();
    last_delta_ = FireDelta{};
}

bool aim_entity_eligible(const EspEntity &entity, const AimEntityFilter &filter) {
    if (!entity.visible) {
        return false;
    }
    if (filter.ignore_knockdown && entity.knocked) {
        return false;
    }
    if (filter.ignore_morse && entity.in_stealth) {
        return false;
    }
    if (filter.ignore_wukong && entity.wearing_camouflage) {
        return false;
    }
    if (filter.ignore_orion && entity.in_skill_transform) {
        return false;
    }
    return true;
}

std::optional<AimTarget> select_aim_target(const ProcessMem &mem, TransformReader &reader,
                                           const std::vector<EspEntity> &entities,
                                           const Vec3 &origin, const Quat &aim, float fov_deg,
                                           HitPart part, const AimEntityFilter &filter) {
    if (!origin.is_finite()) {
        return std::nullopt;
    }
    auto aim_unit = aim.forward().normalized();
    if (!aim_unit) {
        return std::nullopt;
    }
    Vec3 aim_forward = *aim_unit;
    fov_deg = std::clamp(fov_deg, 1.0f, 180.0f);
    const float max_angle = fov_deg * 0.5f * kPi / 180.0f;

    std::optional<AimTarget> best;
    for (const auto &entity : entities) {
        // Fail-closed: team check done during collection; visible check is always
        // active, knockdown/skill filters follow menu options.
        if (!aim_entity_eligible(entity, filter)) {
            continue;
        }
        std::optional<Vec3> part_pos;
        std::optional<HeadHandle> handle;
        if (entity.is_ai) {
            float t = 0.7f;
            switch (part) {
                case HitPart::Head:
                case HitPart::Neck:
                    t = 1.0f;
                    break;
                case HitPart::Chest:
                    t = 0.72f;
                    break;
                case HitPart::Hips:
                    t = 0.5f;
                    break;
                case HitPart::LeftArm:
                case HitPart::LeftForeArm:
                case HitPart::RightArm:
                case HitPart::RightForeArm:
                case HitPart::LeftHand:
                case HitPart::RightHand:
                case HitPart::LeftClav:
                case HitPart::RightClav:
                    t = 0.7f;
                    break;
                case HitPart::LeftUpLeg:
                case HitPart::LeftLeg:
                case HitPart::RightUpLeg:
                case HitPart::RightLeg:
                    t = 0.3f;
                    break;
                case HitPart::LeftFoot:
                case HitPart::RightFoot:
                    t = 0.08f;
                    break;
                default:
                    t = 0.7f;
                    break;
            }
            part_pos = entity.root.add(entity.head.sub(entity.root).scale(t));
        } else {
            auto check = player_hit_part_position(mem, reader, entity.player, part, entity.root,
                                                  entity.head, false);
            part_pos = check.world;
            handle = check.handle;
        }
        if (!part_pos) {
            continue;
        }
        Vec3 dir = part_pos->sub(origin);
        float distance = dir.length();
        auto dir_norm = dir.normalized();
        if (!std::isfinite(distance) || !dir_norm) {
            continue;
        }
        float dot = std::clamp(aim_forward.dot(*dir_norm), -1.0f, 1.0f);
        float angle = std::acos(dot);
        if (angle > max_angle) {
            continue;
        }
        auto rotation = Quat::look_rotation(*dir_norm, Vec3{0.0f, 1.0f, 0.0f});
        if (!rotation) {
            continue;
        }
        bool better = !best;
        if (best) {
            if (angle < best->angle_rad - 1e-5f) {
                better = true;
            } else if (std::fabs(angle - best->angle_rad) <= 1e-5f &&
                       distance < best->distance) {
                better = true;
            }
        }
        if (better) {
            AimTarget target;
            target.player = entity.player;
            target.position = *part_pos;
            target.rotation = *rotation;
            target.angle_rad = angle;
            target.distance = distance;
            target.handle = handle;
            best = target;
        }
    }
    return best;
}

bool SilentAimWriter::apply(ProcessMem &mem, uint64_t local, const Quat &rotation) {
    auto current = current_aim(mem, local);
    if (!current) {
        return false;
    }
    auto normalized = rotation.normalized();
    if (!normalized) {
        return false;
    }
    if (!original_) {
        original_ = *current;
    }
    if (quat_close(*current, *normalized, 0.999999f)) {
        written_ = *normalized;
        return true;
    }
    if (!original_camera_) {
        original_camera_ = read_quat_at(mem, local + OFF_CAMERA_AIM_ROTATION);
    }
    if (!lock_tried_) {
        lock_tried_ = true;
        uint64_t lock_obj = 0;
        if (mem.read_u64(local + OFF_LOCK_CAMERA_ROTATION, lock_obj) &&
            is_user_ptr(lock_obj)) {
            bool already_active = false;
            uint64_t bit_ptr = 0;
            if (mem.read_u64(lock_obj + 0x10, bit_ptr) && is_user_ptr(bit_ptr)) {
                uint32_t value = 0, mode = 0;
                if (mem.read_u32(bit_ptr + 0x10, value) &&
                    mem.read_u32(bit_ptr + 0x18, mode)) {
                    if (mode == 1) {
                        if (value != 0) {
                            already_active = true;
                        } else {
                            uint32_t one = 1;
                            if (mem.write(bit_ptr + 0x10, &one, sizeof(one))) {
                                lock_addr_ = bit_ptr + 0x10;
                                lock_original_ = value;
                                lock_kind_ = 1;
                            }
                        }
                    } else if (mode == 0) {
                        if (value == 0xFFFFFFFFu) {
                            already_active = true;
                        } else {
                            uint32_t all = 0xFFFFFFFFu;
                            if (mem.write(bit_ptr + 0x10, &all, sizeof(all))) {
                                lock_addr_ = bit_ptr + 0x10;
                                lock_original_ = value;
                                lock_kind_ = 2;
                            }
                        }
                    }
                }
            }
            if (already_active && lock_kind_ == 0) {
                lock_kind_ = 5;
            }
            if (lock_kind_ == 0) {
                uint64_t hash_ptr = 0;
                if (mem.read_u64(lock_obj + 0x18, hash_ptr) && is_user_ptr(hash_ptr)) {
                    int32_t count = 0;
                    if (mem.read_i32(hash_ptr + 0x20, count)) {
                        if (count > 0) {
                            lock_kind_ = 5;
                        } else {
                            int32_t one = 1;
                            if (mem.write(hash_ptr + 0x20, &one, sizeof(one))) {
                                lock_addr_ = hash_ptr + 0x20;
                                lock_original_ = static_cast<uint32_t>(count);
                                lock_kind_ = 3;
                            }
                        }
                    }
                }
            }
            if (lock_kind_ == 0) {
                // Borrow an existing BitArrayBoolean (visibility flag) as a valid
                // lock object if the game has not allocated the lock's own one yet.
                for (uint64_t field_off : {OFF_VISIBLE_ARRAY_A, OFF_VISIBLE_ARRAY_B,
                                           OFF_VISIBLE_ARRAY_C}) {
                    uint64_t borrowed = 0;
                    if (!mem.read_u64(local + field_off, borrowed) ||
                        !is_user_ptr(borrowed)) {
                        continue;
                    }
                    uint32_t value = 0, mode = 0;
                    if (!mem.read_u32(borrowed + 0x10, value) ||
                        !mem.read_u32(borrowed + 0x18, mode)) {
                        continue;
                    }
                    uint32_t forced = 0;
                    if (mode == 1) {
                        forced = 1;
                    } else if (mode == 0) {
                        forced = 0xFFFFFFFFu;
                    } else {
                        continue;
                    }
                    uint64_t old_ptr = 0;
                    mem.read_u64(lock_obj + 0x10, old_ptr);
                    if (mem.write(lock_obj + 0x10, &borrowed, sizeof(borrowed)) &&
                        mem.write(borrowed + 0x10, &forced, sizeof(forced))) {
                        lock_addr_ = borrowed + 0x10;
                        lock_original_ = forced;
                        lock_ptr_addr_ = lock_obj + 0x10;
                        lock_saved_ptr_ = old_ptr;
                        lock_saved_value_ = value;
                        lock_kind_ = 4;
                    }
                    break;
                }
            }
        }
    }
    // Keep visual/camera aux aim rotation fixed while firing uses aim rotation.
    if (original_camera_) {
        write_quat_at(mem, local + OFF_CAMERA_AIM_ROTATION, *original_camera_);
    }
    if (!write_aim(mem, local, *normalized)) {
        return false;
    }
    written_ = *normalized;
    wrote_once_ = true;
    return true;
}

void SilentAimWriter::release(ProcessMem &mem, uint64_t local) {
    if (original_ && written_) {
        auto current = current_aim(mem, local);
        if (current && quat_close(*current, *written_, 0.999f)) {
            write_aim(mem, local, *original_);
        }
    }
    if (original_camera_) {
        write_quat_at(mem, local + OFF_CAMERA_AIM_ROTATION, *original_camera_);
    }
    if (lock_kind_ == 1 && lock_addr_) {
        uint32_t value = 0;
        if (mem.read_u32(lock_addr_, value)) {
            value &= ~1u;
            mem.write(lock_addr_, &value, sizeof(value));
        }
    } else if (lock_kind_ == 2 && lock_addr_) {
        uint32_t value = lock_original_;
        mem.write(lock_addr_, &value, sizeof(value));
    } else if (lock_kind_ == 3 && lock_addr_) {
        int32_t value = static_cast<int32_t>(lock_original_);
        mem.write(lock_addr_, &value, sizeof(value));
    } else if (lock_kind_ == 4 && lock_ptr_addr_ && lock_addr_) {
        uint32_t value = lock_saved_value_;
        mem.write(lock_addr_, &value, sizeof(value));
        mem.write(lock_ptr_addr_, &lock_saved_ptr_, sizeof(lock_saved_ptr_));
    }
    reset();
}

void SilentAimWriter::reset() {
    original_.reset();
    written_.reset();
    original_camera_.reset();
    lock_addr_ = 0;
    lock_original_ = 0;
    lock_ptr_addr_ = 0;
    lock_saved_ptr_ = 0;
    lock_saved_value_ = 0;
    lock_kind_ = 0;
    lock_tried_ = false;
    wrote_once_ = false;
}

} // namespace esp
