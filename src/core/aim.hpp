#pragma once

#include <chrono>
#include <optional>
#include <vector>

#include "core/game.hpp"

namespace esp {

constexpr uint64_t RVA_GET_LAST_START_FIRE_TIME = 0x7216510;
constexpr uint64_t RVA_GET_IS_PREPARE_ATTACK = 0x721EDAC;
constexpr uint64_t OFF_AIM_COUNT = 0x5C4;
constexpr uint64_t OFF_NEXT_FIRE_ACTION_FROM_AUX_BUTTON = 0x688;
constexpr uint64_t OFF_CALL_SET_AIM_ROTATION_COUNT = 0x890;
constexpr uint64_t OFF_LAST_SMART_FIRE_TIME = 0xEB8;
constexpr uint64_t OFF_IS_LAST_SMART_FIRE = 0xEBC;
constexpr uint64_t OFF_LAST_FIRE_BTN_DOWN_TIME = 0x19F4;
constexpr uint64_t OFF_LAST_START_FIRE_TIME = 0x3F4;
constexpr uint64_t OFF_IS_PREPARE_ATTACK = 0x8C8;

using FireClock = std::chrono::steady_clock;

struct FireSnapshot {
    std::optional<float> last_fire_btn_down_time;
    std::optional<float> last_smart_fire_time;
    std::optional<bool> is_last_smart_fire;
    std::optional<uint32_t> aim_count;
    std::optional<uint32_t> call_set_aim_rotation_count;
    std::optional<bool> next_fire_action_from_aux_button;
    std::optional<float> last_start_fire_time;
    std::optional<bool> is_prepare_attack;

    static FireSnapshot capture(const ProcessMem &mem, uint64_t local);
};

struct FireDelta {
    std::vector<const char *> changed;
    bool prepare_attack = false;

    bool empty() const { return changed.empty() && !prepare_attack; }
};

FireDelta diff_fire(const FireSnapshot &prev, const FireSnapshot &cur);

class FireTracker {
public:
    explicit FireTracker(std::chrono::milliseconds hold = std::chrono::milliseconds(250));

    bool update(const FireSnapshot &snap, FireClock::time_point now);
    bool armed(FireClock::time_point now) const;
    void reset();
    bool has_prev() const { return prev_.has_value(); }
    const FireDelta &last_delta() const { return last_delta_; }

private:
    std::optional<FireSnapshot> prev_;
    std::optional<FireClock::time_point> armed_until_;
    std::chrono::milliseconds hold_;
    FireDelta last_delta_;
};

struct AimTarget {
    uint64_t player = 0;
    Vec3 position;
    Quat rotation;
    float angle_rad = 0.0f;
    float distance = 0.0f;
    std::optional<HeadHandle> handle;
};

struct AimEntityFilter {
    bool ignore_knockdown = true;
    bool ignore_morse = true;
    bool ignore_wukong = true;
    bool ignore_orion = true;
};

// Silent aim: musuh harus terlihat dan tidak knockdown; filter skill bisa diatur.
bool aim_entity_eligible(const EspEntity &entity, const AimEntityFilter &filter = {});

// Memilih musuh terlihat (fail-closed), hidup, bukan tim, tidak knockdown,
// serta mengikuti filter skill (Morse/Wukong/Orion) dengan sudut terkecil dari
// arah bidik saat ini pada hit part yang dipilih.
// Team check dan visible check selalu aktif; filter knockdown/skill bisa diatur.
std::optional<AimTarget> select_aim_target(const ProcessMem &mem, TransformReader &reader,
                                           const std::vector<EspEntity> &entities,
                                           const Vec3 &origin, const Quat &aim, float fov_deg,
                                           HitPart part, const AimEntityFilter &filter = {});

// Menulis rotasi aim saat pelatuk terdeteksi lalu mengembalikan rotasi awal
// ketika tembakan selesai atau match berakhir.
class SilentAimWriter {
public:
    bool apply(ProcessMem &mem, uint64_t local, const Quat &rotation);
    void release(ProcessMem &mem, uint64_t local);
    void reset();
    bool active() const { return original_.has_value(); }
    bool wrote_once() const { return wrote_once_; }

private:
    std::optional<Quat> original_;
    std::optional<Quat> written_;
    std::optional<Quat> original_camera_;
    uint64_t lock_addr_ = 0;
    uint32_t lock_original_ = 0;
    uint64_t lock_ptr_addr_ = 0;
    uint64_t lock_saved_ptr_ = 0;
    uint32_t lock_saved_value_ = 0;
    int lock_kind_ = 0; // 0 none, 1 bitarray OR, 2 raw, 3 hash, 4 borrowed bitarray, 5 already
    bool lock_tried_ = false;
    bool wrote_once_ = false;
};

} // namespace esp
