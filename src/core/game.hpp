#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/arm64.hpp"
#include "core/esp.hpp"
#include "core/mem.hpp"
#include "core/transform.hpp"

namespace esp {

// GameFacade static getters and static-field layout for Free Fire 1.135.1.
constexpr uint64_t RVA_GAMEFACADE_MAP_ID = 0x73EEE4C;
constexpr uint64_t RVA_GAMEFACADE_GAME_MODE = 0x73EEECC;
constexpr uint64_t RVA_GAMEFACADE_LOCAL_UID = 0x73F4D64;
constexpr uint64_t RVA_IL2CPP_METADATA_REGISTRATION = 0xAD05788;
constexpr uint64_t RVA_IL2CPP_INIT_GUARD_COUNTER = 0xAD05F68;
constexpr uint64_t RVA_IL2CPP_METADATA_USAGE_MAP_ID = 0xA97B770;
constexpr uint64_t RVA_GAMEFACADE_MAP_ID_GUARD = 0xACEE83A;
constexpr uint64_t OFF_STATIC_CURRENT_MATCH_GAME = 0x8;
constexpr uint64_t OFF_STATIC_LOCAL_UID = 0x58;
constexpr uint64_t OFF_STATIC_MAP_ID = 0x110;
constexpr uint64_t OFF_STATIC_GAME_MODE = 0x114;

constexpr uint64_t RVA_LOCAL_TEAM_INDEX = 0x73F6B14;
constexpr uint64_t RVA_IS_SAME_TEAM = 0x73F5788;

constexpr uint64_t OFF_MATCH_GAME_MATCH = 0x90;
constexpr uint64_t OFF_MATCH_GAME_CAMERA_MANAGER = 0xE0;
constexpr uint64_t OFF_MATCH_TEAM_DICT = 0x358;
constexpr uint64_t OFF_CAMERA_FIELD_A = 0x20;
constexpr uint64_t OFF_CAMERA_FIELD_B = 0x28;
constexpr uint64_t OFF_MATCH_LOCAL_PLAYER = 0xD8;
constexpr uint64_t OFF_MATCH_DICT_A = 0x128;
constexpr uint64_t OFF_MATCH_DICT_B = 0x130;
constexpr uint64_t OFF_MATCH_DICT_C = 0x140;
constexpr uint64_t OFF_MATCH_DICT_BYTE = 0x148;
constexpr uint64_t OFF_MATCH_DICT_D = 0x150;
constexpr uint64_t OFF_MATCH_DICT_E = 0x5E8;
constexpr uint64_t OFF_MATCH_DICT_F = 0x5F0;
constexpr uint64_t OFF_MATCH_LIST_A = 0x158;
constexpr uint64_t OFF_MATCH_LIST_B = 0x160;
constexpr uint64_t OFF_MATCH_LIST_C = 0x580;
constexpr uint64_t OFF_MATCH_HASHSET = 0x668;
constexpr uint64_t OFF_MATCH_PLAYER = 0x680;
constexpr uint64_t OFF_MATCH_DICT_AI = 0x168;

// NetworkAIPawn (training dummies / bots) field + method RVAs.
constexpr uint64_t OFF_AI_PLAYER_ID = 0xB0;
constexpr uint64_t OFF_AI_TEAM_INDEX = 0xC8;
constexpr uint64_t OFF_AI_NODE_A = 0xE8;
constexpr uint64_t OFF_AI_NODE_B = 0xF0;
constexpr uint64_t OFF_AI_TRANSFORM = 0x228;
constexpr uint64_t OFF_AI_NAME = 0x208;
constexpr uint64_t RVA_AI_GET_HEAD_TF = 0x7F887EC;
constexpr uint64_t RVA_AI_GET_HIP_TF = 0x7F888D4;
constexpr uint64_t RVA_AI_GET_MAX_HP = 0x7F88BB8;
constexpr uint64_t RVA_AI_GET_CUR_HP = 0x7F88C00;

constexpr uint64_t OFF_PLAYER_TEAM_INDEX = 0x4A8;
constexpr uint64_t OFF_PLAYER_ID = 0x480;
constexpr uint64_t OFF_PLAYER_ID_TEAM = 0x488;
constexpr uint64_t OFF_PLAYER_IS_DEAD = 0x7C;
constexpr uint64_t OFF_PLAYER_IS_PENDING_REVIVE = 0xB04;
constexpr uint64_t OFF_PLAYER_PRI_DATA_POOL = 0x70;
constexpr uint64_t OFF_PRI_DATAS = 0x10;
constexpr uint64_t OFF_PRI_MAX_VAR_COUNT = 0x18;
constexpr uint64_t OFF_PRI_DATA_VALUE = 0x18;
constexpr uint32_t PRI_VAR_CUR_HP = 0;
constexpr uint32_t PRI_VAR_MAX_HP = 1;
constexpr uint32_t PRI_VAR_FACTION_ID = 0x22;
constexpr uint32_t PRI_VAR_IS_KNOCK_DOWN_FROM_PRI = 0x109;
constexpr uint32_t GAME_MODE_FACTION = 58; // GameServerGameMode == 0x3A

constexpr uint64_t OFF_PLAYER_SKILL_TRANSFORM = 0x13F4;
constexpr uint64_t OFF_PLAYER_WEARING_CAMOUFLAGE = 0xB60;
constexpr uint64_t OFF_PLAYER_STEALTH_DICT = 0x2628;
constexpr uint64_t OFF_DICT_ENTRIES = 0x18;
constexpr uint64_t OFF_DICT_COUNT = 0x20;
constexpr uint64_t OFF_DICT_FREE_COUNT = 0x28;
constexpr uint64_t OFF_ARRAY_LENGTH = 0x18;
constexpr uint64_t OFF_ARRAY_DATA = 0x20;
constexpr uint64_t DICT_PLAYER_ENTRY_STRIDE = 0x28;
constexpr uint64_t DICT_PLAYER_VALUE_OFFSET = 0x20;
constexpr uint64_t DICT_BYTE_PLAYER_ENTRY_STRIDE = 0x18;
constexpr uint64_t DICT_BYTE_PLAYER_VALUE_OFFSET = 0x10;
constexpr uint64_t DICT_TEAM_ENTRY_STRIDE = 0x28;
constexpr uint64_t DICT_TEAM_KEY_OFFSET = 0x8;
constexpr uint64_t DICT_TEAM_VALUE_OFFSET = 0x20;

constexpr uint64_t OFF_ROOT_NODE_WRAPPER = 0x748;
constexpr uint64_t OFF_PLAIN_ROOT_TRANSFORM = 0x780;
constexpr uint64_t OFF_HEAD_TF_NODE = 0x720;
constexpr uint64_t OFF_HEAD_BONE_NODE = 0xA98;
constexpr uint64_t OFF_ITRANSFORM_NODE_TRANSFORM = 0x10;

constexpr uint64_t RVA_GET_TEAM_INDEX = 0x7219530;
constexpr uint64_t RVA_GET_IS_REALLY_DEAD = 0x7220334;
constexpr uint64_t RVA_GET_IS_DEAD = 0x7495014;
constexpr uint64_t RVA_GET_CUR_HP = 0x7288DD0;
constexpr uint64_t RVA_GET_MAX_HP = 0x71FD5A8;
constexpr uint64_t RVA_GET_IS_KNOCK_DOWN_FROM_PRI = 0x7342518;
constexpr uint64_t RVA_IS_VISIBLE = 0x722309C;
constexpr uint64_t RVA_ROOT_TF = 0x721CF34;
constexpr uint64_t RVA_GET_ROOT_TRANSFORM = 0x7203FEC;
constexpr uint64_t RVA_GET_HEAD_TF = 0x72A5E34;
constexpr uint64_t RVA_GET_HEAD_BONE_TRANSFORM = 0x7222278;
constexpr uint64_t RVA_IS_IN_SKILL_TRANSFORM = 0x71FD6A0;
constexpr uint64_t RVA_IS_IN_INVINCIBLE_TRANSFORM = 0x72D3050;
constexpr uint64_t RVA_IS_WEARING_CAMOUFLAGE = 0x7222D80;
constexpr uint64_t RVA_IS_IN_STEALTH = 0x720ED88;
constexpr uint64_t RVA_IS_REALLY_IN_STEALTH = 0x730FB74;
constexpr uint64_t RVA_CAN_BE_AIM_ASSIST_BY_STEALTH = 0x72D7EB8;

constexpr uint64_t RVA_GET_HIP_TF = 0x72A5FC0;
constexpr uint64_t RVA_GET_LEFT_ANKLE_TF = 0x72A63B4;
constexpr uint64_t RVA_GET_RIGHT_ANKLE_TF = 0x72A649C;
constexpr uint64_t RVA_GET_LEFT_TOE_TF = 0x72A6584;
constexpr uint64_t RVA_GET_RIGHT_TOE_TF = 0x72A6674;
constexpr uint64_t RVA_GET_LEFT_HAND_TF = 0x721DE6C;
constexpr uint64_t RVA_GET_RIGHT_HAND_TF = 0x721DF4C;
constexpr uint64_t RVA_GET_LEFT_FOREARM_TF = 0x721E02C;
constexpr uint64_t RVA_GET_RIGHT_FOREARM_TF = 0x721E10C;
constexpr uint64_t RVA_GET_SPINE_BONE_TRANSFORM = 0x7217BA8;
constexpr uint64_t RVA_GET_BIP_TRANSFORM = 0x7221C74;
constexpr uint64_t RVA_GET_SHOULDER_BONE_TRANSFORM = 0x7205864;
constexpr uint64_t RVA_GET_HIPS_BONE_TRANSFORM = 0x7222010;
constexpr uint64_t RVA_GET_BIP_BONE_TRANSFORM = 0x7222144;
constexpr uint64_t RVA_GET_LEG_BONE_LEFT = 0x73A1E28;
constexpr uint64_t RVA_GET_LEG_BONE_RIGHT = 0x73A1F70;
constexpr uint64_t RVA_GET_ARM_BONE_LEFT = 0x73A20B8;
constexpr uint64_t RVA_GET_ARM_BONE_RIGHT = 0x73A2200;
constexpr uint64_t RVA_GET_FOOT_BONE_LEFT = 0x73A2348;
constexpr uint64_t RVA_GET_FOOT_BONE_RIGHT = 0x73A2490;
constexpr uint64_t RVA_GET_HAND_BONE_LEFT = 0x73A25D8;
constexpr uint64_t RVA_GET_HAND_BONE_RIGHT = 0x73A2720;
constexpr uint64_t RVA_GET_NECK_BONE = 0x73A2868;

constexpr uint64_t OFF_CURRENT_AIM_ROTATION = 0x68C;
constexpr uint64_t OFF_CAMERA_AIM_ROTATION = 0x6A8;
constexpr uint64_t OFF_LOCK_CAMERA_ROTATION = 0x2300;
constexpr uint64_t RVA_GET_GAME_CAMERA = 0x74B0158;
constexpr uint64_t RVA_GET_NICKNAME = 0x7219684;
constexpr uint64_t RVA_GET_ACTIVE_WEAPON = 0x72007C0;
constexpr uint64_t RVA_GET_WEAPON_ON_HAND = 0x7200ADC;
constexpr uint64_t RVA_GET_RESOLVED_WEAPON_NAME = 0x4FEECEC;

constexpr uint64_t OFF_PLAYER_AIM_ASSIST = 0x6B8;
constexpr uint64_t OFF_PLAYER_AIM_ASSIST_MODE = 0x6E0;
constexpr uint64_t OFF_PLAYER_AIM_ASSIST_SIGHTING = 0x6E8;
constexpr uint64_t OFF_PLAYER_LOCKED_AIM_TARGET = 0x6A0;
constexpr uint64_t OFF_ATTACKABLE_LOCKED_AIM_COLLIDER = 0x80;
constexpr std::array<uint64_t, 3> OFF_AIM_ASSIST_SCAN_LISTS = {0x40, 0x48, 0x50};
constexpr uint64_t OFF_SCAN_COLLIDER = 0x20;
constexpr uint64_t OFF_SCAN_POINT = 0x28;
// WeaponGunFeelProfileData booleans gating recoil/spread in the gun-feel model.
constexpr uint64_t OFF_WEAPON_GUN_FEEL = 0x320;
constexpr uint64_t OFF_WEAPON_GUN_FEEL_PROFILE = 0x328;
constexpr uint64_t OFF_GUN_FEEL_ENABLE_RECOIL = 0x214;
constexpr uint64_t OFF_GUN_FEEL_ENABLE_VISUAL_RECOIL = 0x215;
constexpr uint64_t OFF_GUN_FEEL_ENABLE_SPREAD = 0x21A;

struct WeaponWhitelistEntry {
    const char *label;
    const char *alias;
    const char *alias2;
};

inline constexpr std::array<WeaponWhitelistEntry, 31> WEAPON_WHITELIST = {{
    {"Hawk", nullptr, nullptr},
    {"M7", nullptr, nullptr},
    {"Skorp", "Skorpion", nullptr},
    {"RKP", "RPK", nullptr},
    {"AK47", "AK", nullptr},
    {"M4A1", "M4", nullptr},
    {"SCAR", nullptr, nullptr},
    {"M16A4", "M16", nullptr},
    {"FAMAS", nullptr, nullptr},
    {"AUG", nullptr, nullptr},
    {"Groza", nullptr, nullptr},
    {"Parafal", nullptr, nullptr},
    {"AN94", nullptr, nullptr},
    {"M14", nullptr, nullptr},
    {"G36", nullptr, nullptr},
    {"Kingfisher", nullptr, nullptr},
    {"Woodpecker", nullptr, nullptr},
    {"SVD", nullptr, nullptr},
    {"Kar98K", "Kar98", nullptr},
    {"M82B", nullptr, nullptr},
    {"AWM", nullptr, nullptr},
    {"M60", nullptr, nullptr},
    {"M249", nullptr, nullptr},
    {"RPD", nullptr, nullptr},
    {"MP40", nullptr, nullptr},
    {"MP5", nullptr, nullptr},
    {"UMP", "UMP45", nullptr},
    {"Vector", nullptr, nullptr},
    {"P90", nullptr, nullptr},
    {"Thompson", nullptr, nullptr},
    {"VSS", nullptr, nullptr},
}};
constexpr int WEAPON_WHITELIST_COUNT = static_cast<int>(WEAPON_WHITELIST.size());

constexpr uint64_t OFF_CACHED_TRANSFORM = 0x58;
constexpr uint64_t OFF_IS_FROZEN_KNOCK_DOWN = 0xE8;
constexpr uint64_t OFF_ORIGINAL_NICKNAME = 0x510;
constexpr uint64_t OFF_ACTIVE_UI_SIGHTING_WEAPON = 0x678;
constexpr uint64_t OFF_MAIN_CAMERA_TRANSFORM = 0x460;
constexpr uint64_t OFF_IS_KNOCKED_DOWN_BLEED = 0x13D0;
constexpr uint64_t OFF_IS_KNOCK_DOWN_BLEEDING_FROM_GS = 0x13D1;
constexpr uint64_t OFF_VISIBLE_ARRAY_A = 0xB68;
constexpr uint64_t OFF_VISIBLE_ARRAY_B = 0xB78;
constexpr uint64_t OFF_VISIBLE_ARRAY_C = 0x11D8;

constexpr uint64_t OFF_CAMERA_MATRIX_202X = 0x100;
constexpr uint64_t OFF_CAMERA_MATRIX_UNITY6 = 0xF0;

constexpr std::array<uint64_t, 35> PLAYER_ITRANSFORM_NODE_OFFSETS = {
    0x718, 0x720, 0x728, 0x730, 0x738, 0x740, 0x748, 0x750, 0x758, 0x760,
    0x768, 0x770, 0x778, 0x788, 0x790, 0x798, 0x7A0, 0x7A8, 0x7B0, 0xA80,
    0xA88, 0xA90, 0xA98, 0xAA0, 0xAA8, 0xAB0, 0x2588, 0x2590, 0x2598, 0x25A0,
    0x25A8, 0x25B0, 0x25B8, 0x25C0, 0x25C8,
};

constexpr std::array<uint64_t, 6> WEAPON_STRING_FIELDS = {
    0x628, 0x620, 0x610, 0x658, 0x668, 0x678,
};

struct BitArrayBool {
    uint32_t value = 0;
    bool initial = false;
    uint32_t mode = 0;

    std::optional<bool> eval() const {
        if (mode == 0) {
            return value == UINT32_MAX;
        }
        if (mode == 1) {
            return value != 0;
        }
        return std::nullopt;
    }
};

struct VisibilityCheck {
    std::optional<bool> method;
    std::array<std::optional<BitArrayBool>, 3> arrays;
    std::string source = "unavailable";
    std::optional<bool> visible;
};

struct LifeCheck {
    std::optional<bool> really_dead;
    std::optional<bool> is_dead;
    std::optional<int32_t> cur_hp;
    std::optional<int32_t> max_hp;
    std::optional<bool> knock_down_from_pri;
    std::optional<bool> frozen_knock_down;
    std::optional<bool> knocked_down_bleed;
    std::optional<bool> knock_down_bleeding_from_gs;
    bool knocked = false;
    std::optional<bool> alive;
    std::vector<std::string> notes;
};

struct HeadHandle {
    enum class Kind { Managed, NodeField };
    Kind kind = Kind::Managed;
    uint64_t value = 0;
};

struct HeadCheck {
    std::optional<Vec3> world;
    std::string source = "unavailable";
    std::optional<uint64_t> managed_transform;
    std::optional<HeadHandle> handle;
    std::vector<std::string> notes;
};

struct TeamJudge {
    uint64_t local = 0;
    uint64_t match_game = 0;
    uint32_t game_mode = 0;
    bool faction_mode = false;
    bool match_dict_present = false;
    std::optional<int32_t> local_team;
    std::optional<uint8_t> local_faction;
    std::optional<uint8_t> local_match_team;
    std::optional<uint8_t> local_pid_team;
    std::string local_team_error;
};

struct MatchTeamLookup {
    bool dict_present = false;
    bool found = false;
    uint8_t value = 0xFF;
};

struct StaticInfo {
    uint64_t block = 0;
    std::vector<std::string> votes;
    uint32_t map_id = 0;
    uint32_t game_mode = 0;
    uint64_t local_user_id = 0;
    uint64_t current_match_game = 0;
    std::vector<std::pair<uint64_t, std::vector<std::string>>> candidates;
    std::vector<std::string> notes;
};

struct GameState {
    uint64_t static_fields = 0;
    uint32_t map_id = 0;
    uint32_t game_mode = 0;
    uint64_t local_user_id = 0;
    uint64_t match_game = 0;
    uint64_t match_ctx = 0;
    uint64_t local_player = 0;
};

struct PlayerCandidates {
    std::vector<uint64_t> players;
    std::vector<uint64_t> ai_pawns;
    std::vector<std::string> notes;
};

struct AimOrigin {
    std::optional<Vec3> pos;
    std::string source = "unavailable";
    std::optional<Vec3> camera;
};

// PlayerColliderChecker.HitPart (dump 1.135.1), tanpa NoFlag/None yang bukan
// bagian tubuh. Urutan ini dipakai sebagai indeks combo menu.
enum class HitPart : int {
    Head = 0,
    Neck,
    Chest,
    Hips,
    LeftArm,
    LeftForeArm,
    RightArm,
    RightForeArm,
    LeftUpLeg,
    LeftLeg,
    RightUpLeg,
    RightLeg,
    LeftFoot,
    RightFoot,
    LeftHand,
    RightHand,
    LeftClav,
    RightClav,
    WeakPoint,
    Count,
};

constexpr int HIT_PART_COUNT = static_cast<int>(HitPart::Count);

const char *hit_part_id(HitPart part);
const char *hit_part_label(HitPart part);
HitPart hit_part_at(int index);

struct HitPartCheck {
    std::optional<Vec3> world;
    std::string source = "unavailable";
    std::optional<HeadHandle> handle;
    std::vector<std::string> notes;
};

struct SkillState {
    std::optional<int32_t> transform;
    std::optional<bool> camouflaged;
    std::optional<int32_t> stealth_count;
    bool in_skill_transform = false;      // Orion / Monkey transform
    bool in_invincible_transform = false; // Orion invincible
    bool wearing_camouflage = false;      // Wukong bush camouflage
    bool in_stealth = false;              // Morse stealth
};

struct EspEntity {
    uint64_t player = 0;
    bool is_ai = false;
    std::string name;
    std::string weapon;
    Vec3 head;
    Vec3 root;
    int32_t hp = 0;
    int32_t max_hp = 100;
    bool knocked = false;
    bool visible = false;
    bool in_skill_transform = false;
    bool in_invincible_transform = false;
    bool wearing_camouflage = false;
    bool in_stealth = false;
    float distance = -1.0f;
    std::optional<HeadHandle> head_handle;
};

struct EspCollection {
    bool in_match = false;
    std::optional<Vec3> local_root;
    AimOrigin origin;
    CameraMatrix camera;
    std::vector<EspEntity> entities;
    size_t candidates = 0;
    size_t teammates = 0;
    size_t dead_or_knocked = 0;
    size_t life_unknown = 0;
    size_t visibility_unknown = 0;
    size_t invisible = 0;
    size_t head_failed = 0;
    size_t team_unknown = 0;
};

using LogSink = std::function<void(const std::string &)>;

bool call_method(const ProcessMem &mem, uint64_t rva, const std::vector<uint64_t> &args,
                 uint32_t max_steps, EmuOutcome &out, std::string *err = nullptr);
bool resolve_static_fields(const ProcessMem &mem, StaticInfo &out, std::string &err);
bool resolve_state(const ProcessMem &mem, const StaticInfo &info,
                   std::optional<GameState> &out, std::string &err);

bool player_is_plausible(const Memory &mem, uint64_t player);
PlayerCandidates scan_players(const Memory &mem, uint64_t match_ctx);
std::optional<int32_t> read_player_team_field(const Memory &mem, uint64_t player);
std::optional<uint8_t> read_player_id_team_field(const Memory &mem, uint64_t player);
MatchTeamLookup lookup_match_team_raw(const Memory &mem, uint64_t match_game, uint64_t player);
std::optional<uint8_t> lookup_match_team(const Memory &mem, uint64_t match_game, uint64_t player);
std::optional<uint8_t> read_player_faction_id(const Memory &mem, uint64_t player);
std::optional<int32_t> player_team(const ProcessMem &mem, uint64_t player, std::string *err = nullptr);
TeamJudge make_team_judge(const ProcessMem &mem, uint64_t local, uint64_t match_game = 0,
                          uint32_t game_mode = 0);
bool is_teamless_mode(uint32_t game_mode);
std::optional<bool> is_teammate(const ProcessMem &mem, const TeamJudge &judge, uint64_t enemy,
                                std::string *err = nullptr);

bool weapon_name_in_whitelist(const std::string &name, uint64_t mask, bool all_weapons);
std::vector<uint64_t> read_weapon_profile_ptrs(const Memory &mem, uint64_t weapon);
struct AimColliderCandidate {
    uint64_t collider = 0;
    Vec3 point;
};
// Reads the current aim-assist scan results (OJEPLDGCFEF/OOHBDOBKPCP lists) and
// collects collider pointers with their raycast hit points.
std::vector<AimColliderCandidate> read_aim_assist_colliders(const Memory &mem, uint64_t local);
// Selects the collider whose hit point is closest to the chosen body part.
std::optional<uint64_t> select_aim_collider_near(
    const std::vector<AimColliderCandidate> &candidates, const Vec3 &part_point,
    float max_distance);
// Points target.LockedAimingCollider at the chosen part collider, restoring the
// previous pointer when disabled or on match end.
class AimColliderWriter {
public:
    bool apply(ProcessMem &mem, uint64_t target, uint64_t collider);
    void release(ProcessMem &mem);
    void reset();
    bool active() const { return wrote_ && target_ != 0 && collider_ != 0; }
    uint64_t target() const { return target_; }
    uint64_t collider() const { return collider_; }
private:
    uint64_t target_ = 0;
    uint64_t collider_ = 0;
    uint64_t original_ = 0;
    bool wrote_ = false;
};
// Forces Player.AEMKEONCNGA (EAimAssist) to AllOn so on-sighting/crosshair aim
// assist behaves like other weapons, restoring the original mode on disable.
class AimAssistModeTuner {
public:
    std::string update(ProcessMem &mem, uint64_t local, bool enabled);
    void restore(ProcessMem &mem);
    void reset();
    bool active() const { return patched_; }
private:
    uint64_t local_ = 0;
    int32_t original_ = 0;
    bool patched_ = false;
};

VisibilityCheck read_player_visibility_fields(const Memory &mem, uint64_t player);
VisibilityCheck player_visibility(const ProcessMem &mem, uint64_t player);
LifeCheck read_player_life_fields(const Memory &mem, uint64_t player);
LifeCheck player_life(const ProcessMem &mem, uint64_t player);
SkillState read_player_skill_state(const Memory &mem, uint64_t player);
SkillState player_skill_state(const ProcessMem &mem, uint64_t player);
std::optional<std::pair<Vec3, const char *>> player_root_position(const ProcessMem &mem,
                                                                  TransformReader &reader,
                                                                  uint64_t player);
HeadCheck player_head_position(const ProcessMem &mem, TransformReader &reader, uint64_t player,
                               const std::optional<Vec3> &root);
HitPartCheck player_hit_part_position(const ProcessMem &mem, TransformReader &reader,
                                      uint64_t player, HitPart part,
                                      const std::optional<Vec3> &root,
                                      const std::optional<Vec3> &head, bool with_notes = false);
std::optional<Vec3> resolve_head_handle(const ProcessMem &mem, TransformReader &reader,
                                        uint64_t player, const HeadHandle &handle);
AimOrigin aim_origin(const ProcessMem &mem, TransformReader &reader, uint64_t local,
                     const std::optional<Vec3> &root);
std::optional<Quat> current_aim(const ProcessMem &mem, uint64_t local);
std::optional<Quat> current_visual_aim(const ProcessMem &mem, uint64_t local);
bool write_aim(ProcessMem &mem, uint64_t local, const Quat &rotation);

std::optional<std::string> read_il2cpp_string(const Memory &mem, uint64_t managed);
std::string read_player_name(const ProcessMem &mem, uint64_t player, std::string *source = nullptr);
std::optional<uint64_t> read_player_weapon_ptr(const ProcessMem &mem, uint64_t player,
                                               std::string *source = nullptr);
std::string read_weapon_name(const ProcessMem &mem, uint64_t weapon,
                             std::string *source = nullptr);
std::string read_player_weapon(const ProcessMem &mem, uint64_t player,
                               std::string *source = nullptr);

// Patches the active weapon's gun-feel profile booleans, restoring originals on
// weapon switch, toggle-off, or match end.
class WeaponTuner {
public:
    std::string update(ProcessMem &mem, uint64_t player, bool no_spread, bool no_recoil,
                       bool all_weapons, uint64_t whitelist_mask);
    void restore(ProcessMem &mem);
    void reset();
    bool active() const { return !patches_.empty(); }
    uint64_t weapon() const { return weapon_; }
    const std::string &weapon_name() const { return weapon_name_; }

private:
    struct Patch {
        uint64_t addr = 0;
        uint8_t original = 0;
    };
    std::vector<Patch> patches_;
    uint64_t weapon_ = 0;
    uint64_t resolved_weapon_ = 0;
    std::string weapon_name_;
    std::string status_key_;
};
CameraMatrix resolve_camera(const ProcessMem &mem, TransformReader &reader,
                            uint64_t match_game, uint64_t local_player = 0,
                            const std::vector<Vec3> &references = {},
                            std::string *note = nullptr);

EspCollection collect_esp(const ProcessMem &mem, const StaticInfo &info, const GameState &state,
                          TransformReader &reader, bool verbose = false,
                          const LogSink &log = {});

bool parse_launcher_component(const std::string &stdout_text, std::string &component);
bool launch_game(std::string &how, std::string &err);

} // namespace esp
