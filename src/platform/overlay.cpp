#include "platform/overlay.hpp"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <android/native_window.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "ANativeWindowCreator.h"
#include "core/aim.hpp"
#include "core/anticheat.hpp"
#include "core/esp.hpp"
#include "core/game.hpp"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "platform/input.hpp"

#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x00000040
#endif

namespace esp {

namespace {

constexpr float NEARBY_RADIUS_M = 50.0f;
constexpr auto LAUNCH_RETRY = std::chrono::seconds(15);
constexpr auto STATE_REFRESH = std::chrono::milliseconds(500);
constexpr auto ESP_REFRESH = std::chrono::milliseconds(25);
constexpr auto AIM_TARGET_REFRESH = std::chrono::milliseconds(40);
constexpr auto AIM_COLLIDER_REFRESH = std::chrono::milliseconds(8);
constexpr auto AIM_HOLD = std::chrono::milliseconds(250);

std::atomic<bool> g_running{true};

struct DisplayInfo {
    int width = 0;
    int height = 0;
    int rotation = 0;
};

struct Snapshot {
    bool connected = false;
    bool in_match = false;
    CameraMatrix camera;
    std::vector<EspEntity> entities;
    std::string status = "Starting...";
};

struct SharedSnapshot {
    std::mutex mutex;
    Snapshot snapshot;
};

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

void publish(SharedSnapshot *shared, Snapshot &&snapshot) {
    std::lock_guard<std::mutex> lock(shared->mutex);
    shared->snapshot = std::move(snapshot);
}

void on_signal(int) {
    g_running.store(false);
}

void log_line(const std::string &line) {
    std::fprintf(stderr, "[inclinatur] %s\n", line.c_str());
    std::fflush(stderr);
}

void collector_loop(int forced_pid, SharedSnapshot *shared, EspOptions &options) {
    std::optional<ProcessMem> mem;
    StaticInfo static_info;
    bool have_static = false;
    std::optional<GameState> state;
    TransformReader reader;
    auto last_launch = FireClock::time_point{};
    auto next_state_refresh = FireClock::now();
    auto next_anticheat_refresh = FireClock::time_point{};
    AntiCheatPatcher anticheat;
    int state_errors = 0;
    std::string last_connect_error;

    FireTracker tracker(AIM_HOLD);
    SilentAimWriter aim_writer;
    WeaponTuner weapon_tuner;
    AimColliderWriter aim_collider_writer;
    AimAssistModeTuner aim_assist_tuner;
    uint64_t aim_local = 0;
    std::optional<Quat> aim_base;
    std::optional<AimTarget> aim_target;
    EspCollection last_col;
    bool have_col = false;
    uint64_t collected_local = 0;
    auto last_entities_time = FireClock::time_point{};
    auto next_collect = FireClock::time_point{};
    auto next_aim_target = FireClock::time_point{};
    auto next_aim_collider = FireClock::time_point{};
    bool aim_was_armed = false;
    bool aim_logged = false;
    bool aim_collider_logged = false;

    auto release_aim = [&]() {
        if (aim_writer.active() && aim_local != 0 && mem) {
            aim_writer.release(*mem, aim_local);
        } else {
            aim_writer.reset();
        }
        aim_local = 0;
        tracker.reset();
        aim_base.reset();
        aim_target.reset();
        aim_was_armed = false;
        aim_logged = false;
    };
    auto restore_weapon = [&]() {
        if (mem) {
            weapon_tuner.restore(*mem);
        }
        weapon_tuner.reset();
    };
    auto release_aim_collider = [&]() {
        if (mem) {
            aim_collider_writer.release(*mem);
        }
        aim_collider_writer.reset();
        aim_collider_logged = false;
    };
    auto restore_aim_assist = [&]() {
        if (mem) {
            aim_assist_tuner.restore(*mem);
        }
        aim_assist_tuner.reset();
    };
    auto reset_match_cache = [&]() {
        last_col = EspCollection{};
        have_col = false;
        collected_local = 0;
        last_entities_time = FireClock::time_point{};
        next_collect = FireClock::time_point{};
        next_aim_target = FireClock::time_point{};
    };

    while (g_running.load()) {
        if (!mem) {
            release_aim();
            restore_weapon();
            release_aim_collider();
            restore_aim_assist();
            std::string err;
            bool connected = false;
            if (forced_pid > 0) {
                ProcessMem candidate;
                if (candidate.connect(forced_pid, err)) {
                    mem.emplace(std::move(candidate));
                    connected = true;
                }
            } else {
                std::vector<int> pids = find_game_pids();
                std::string last_err;
                for (int pid : pids) {
                    ProcessMem candidate;
                    std::string connect_err;
                    if (!candidate.connect(pid, connect_err)) {
                        last_err = "pid " + std::to_string(pid) + ": " + connect_err;
                        continue;
                    }
                    if (!il2cpp_metadata_ready(candidate)) {
                        last_err = fmt("pid %d libil2cpp not ready (base 0x%llX, "
                                       "s_TypeInfoTable=0)",
                                       pid, static_cast<unsigned long long>(candidate.base));
                        continue;
                    }
                    mem.emplace(std::move(candidate));
                    connected = true;
                    break;
                }
                if (!connected && !pids.empty()) {
                    err = last_err;
                }
                if (!connected && pids.empty()) {
                    auto now = FireClock::now();
                    if (last_launch.time_since_epoch().count() == 0 ||
                        now - last_launch >= LAUNCH_RETRY) {
                        last_launch = now;
                        std::string how;
                        std::string launch_err;
                        if (launch_game(how, launch_err)) {
                            log_line("game not running; launched via " + how);
                            Snapshot snap;
                            snap.status = "Game launched via " + how + ", waiting for process...";
                            publish(shared, std::move(snap));
                        } else {
                            log_line(launch_err);
                        }
                    }
                    Snapshot snap;
                    snap.status = "Waiting for game to start...";
                    publish(shared, std::move(snap));
                    if (!g_running.load()) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }
            }
            if (!connected) {
                if (err != last_connect_error) {
                    log_line("connection failed: " + err);
                    last_connect_error = err;
                }
                Snapshot snap;
                snap.status = forced_pid > 0 ? fmt("Waiting for pid %d: %s", forced_pid, err.c_str())
                                             : "Game process found but not ready: " + err;
                publish(shared, std::move(snap));
                if (!g_running.load()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            last_connect_error.clear();
            anticheat.reset();
            next_anticheat_refresh = FireClock::time_point{};
            have_static = false;
            state.reset();
            state_errors = 0;
            reader.reset();
            reset_match_cache();
            log_line(fmt("connected to pid %d (base 0x%llX)", mem->pid,
                         static_cast<unsigned long long>(mem->base)));
            Snapshot snap;
            snap.connected = true;
            snap.status = fmt("Connected to pid %d, preparing offsets...", mem->pid);
            publish(shared, std::move(snap));
        }

        auto now = FireClock::now();

        if (now >= next_anticheat_refresh) {
            std::string msg = anticheat.apply(*mem);
            if (!msg.empty()) {
                log_line(msg);
            }
            next_anticheat_refresh = now + std::chrono::milliseconds(100);
        }

        if (!have_static) {
            StaticInfo found;
            std::string err;
            if (!resolve_static_fields(*mem, found, err)) {
                log_line("static resolution failed: " + err);
                Snapshot snap;
                snap.connected = true;
                snap.status = "GameFacade offsets do not match: " + err;
                publish(shared, std::move(snap));
                if (!g_running.load()) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::seconds(1));
                continue;
            }
            static_info = std::move(found);
            have_static = true;
            log_line(fmt("static fields verified at 0x%llX",
                         static_cast<unsigned long long>(static_info.block)));
        }

        if (!state || now >= next_state_refresh) {
            next_state_refresh = now + STATE_REFRESH;
            std::optional<GameState> next;
            std::string err;
            bool refreshed = true;
            if (!resolve_state(*mem, static_info, next, err)) {
                ++state_errors;
                if (state_errors >= 5) {
                    release_aim();
                    restore_weapon();
                    release_aim_collider();
                    restore_aim_assist();
                    reset_match_cache();
                    state.reset();
                    log_line("state unreadable, reconnecting: " + err);
                    mem.reset();
                    have_static = false;
                    state_errors = 0;
                    continue;
                }
                if (!state) {
                    Snapshot snap;
                    snap.connected = true;
                    snap.status = "Game state not readable yet: " + err;
                    publish(shared, std::move(snap));
                    if (!g_running.load()) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    continue;
                }
                // Transient read error: keep last match snapshot to avoid FOV/ESP flicker.
                refreshed = false;
            } else {
                state_errors = 0;
            }
            if (refreshed) {
                if (next) {
                    if (!state || state->local_player != next->local_player) {
                        release_aim();
                        restore_weapon();
                        release_aim_collider();
                        restore_aim_assist();
                        reset_match_cache();
                    }
                    state = *next;
                } else {
                    if (state) {
                        release_aim();
                        restore_weapon();
                        release_aim_collider();
                        restore_aim_assist();
                        reset_match_cache();
                        log_line("match ended/inactive; features disabled automatically");
                    }
                    state.reset();
                }
            }
        }

        if (!state) {
            Snapshot snap;
            snap.connected = true;
            snap.in_match = false;
            snap.status = fmt("Waiting for active match (pid %d) - features disabled", mem->pid);
            publish(shared, std::move(snap));
            if (!g_running.load()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        now = FireClock::now();
        if (!have_col || collected_local != state->local_player || now >= next_collect) {
            std::string tuner_msg = weapon_tuner.update(
                *mem, state->local_player, options.no_spread.load(), options.no_recoil.load(),
                options.weapon_all.load(), options.weapon_mask.load());
            if (!tuner_msg.empty()) {
                log_line(tuner_msg);
            }
            EspCollection fresh = collect_esp(*mem, static_info, *state, reader, false);
            if (!fresh.camera.valid && have_col && last_col.camera.valid) {
                fresh.camera = last_col.camera;
            }
            const bool keep_old =
                fresh.entities.empty() && have_col && !last_col.entities.empty() &&
                last_entities_time.time_since_epoch().count() != 0 &&
                now - last_entities_time < std::chrono::milliseconds(750);
            if (keep_old) {
                fresh.entities = last_col.entities;
                fresh.local_root = last_col.local_root;
                fresh.origin = last_col.origin;
            } else if (!fresh.entities.empty()) {
                last_entities_time = now;
            }
            last_col = std::move(fresh);
            have_col = true;
            collected_local = state->local_player;
            now = FireClock::now();
            next_collect = now + ESP_REFRESH;

            Snapshot snap;
            snap.connected = true;
            snap.in_match = true;
            snap.camera = last_col.camera;
            snap.entities = last_col.entities;
            if (last_col.camera.valid) {
                snap.status = fmt("Match active (mode %u) - enemies %zu - team %zu - dead/knock %zu",
                                  state->game_mode, snap.entities.size(), last_col.teammates,
                                  last_col.dead_or_knocked);
            } else {
                snap.status = fmt("Match active - enemies %zu - camera not valid yet",
                                  snap.entities.size());
            }
            if (options.silent_aim.load()) {
                snap.status += " | silent aim";
            }
            publish(shared, std::move(snap));
        }

        std::string sniper_msg =
            aim_assist_tuner.update(*mem, state->local_player, options.sniper_aim_assist.load());
        if (!sniper_msg.empty()) {
            log_line(sniper_msg);
        }

        now = FireClock::now();
        if (options.aim_collider.load()) {
            if (now >= next_aim_collider) {
                next_aim_collider = now + AIM_COLLIDER_REFRESH;
                uint64_t target = 0;
                uint64_t current_collider = 0;
                const EspEntity *enemy = nullptr;
                if (mem->read_u64(state->local_player + OFF_PLAYER_LOCKED_AIM_TARGET, target) &&
                    is_user_ptr(target) &&
                    mem->read_u64(target + OFF_ATTACKABLE_LOCKED_AIM_COLLIDER, current_collider) &&
                    is_user_ptr(current_collider)) {
                    for (const auto &e : last_col.entities) {
                        if (!e.is_ai && e.player == target) {
                            enemy = &e;
                            break;
                        }
                    }
                }
                const HitPart cpart = hit_part_at(options.aim_collider_part.load());
                bool applied = false;
                if (enemy) {
                    auto part_chk = player_hit_part_position(
                        *mem, reader, target, cpart, enemy->root, enemy->head, false);
                    if (part_chk.world) {
                        auto candidates = read_aim_assist_colliders(*mem, state->local_player);
                        auto collider =
                            select_aim_collider_near(candidates, *part_chk.world, 0.6f);
                        if (collider) {
                            applied = aim_collider_writer.apply(*mem, target, *collider);
                        }
                    }
                }
                if (applied) {
                    if (!aim_collider_logged) {
                        aim_collider_logged = true;
                        log_line(fmt("aim collider -> %s", hit_part_id(cpart)));
                    }
                } else if (aim_collider_writer.active()) {
                    aim_collider_writer.release(*mem);
                }
            }
        } else if (aim_collider_writer.active()) {
            release_aim_collider();
        }

        const bool silent_enabled = options.silent_aim.load();
        bool armed = false;
        if (silent_enabled) {
            now = FireClock::now();
            FireSnapshot fs = FireSnapshot::capture(*mem, state->local_player);
            armed = tracker.update(fs, now);
            if (armed && !aim_was_armed) {
                // Simpan aim visual asli sebelum menulis.
                aim_base = current_visual_aim(*mem, state->local_player);
                aim_target.reset();
                next_aim_target = now;
                std::string changed;
                for (const char *name : tracker.last_delta().changed) {
                    if (!changed.empty()) changed += ",";
                    changed += name;
                }
                if (tracker.last_delta().prepare_attack) {
                    if (!changed.empty()) changed += ",";
                    changed += "IsPrepareAttack";
                }
                log_line(fmt("fire detected (%s)", changed.c_str()));
            }
            aim_was_armed = armed;

            if (armed) {
                if (auto live = current_visual_aim(*mem, state->local_player)) {
                    aim_base = live;
                }
                if (aim_base && now >= next_aim_target) {
                    auto origin = aim_origin(*mem, reader, state->local_player,
                                             last_col.local_root);
                    if (origin.pos) {
                        AimEntityFilter filter;
                        filter.ignore_knockdown = options.aim_ignore_knockdown.load();
                        filter.ignore_morse = options.aim_ignore_morse.load();
                        filter.ignore_wukong = options.aim_ignore_wukong.load();
                        filter.ignore_orion = options.aim_ignore_orion.load();
                        aim_target = select_aim_target(
                            *mem, reader, last_col.entities, *origin.pos, *aim_base,
                            options.aim_fov.load(), hit_part_at(options.aim_part.load()),
                            filter);
                    } else {
                        aim_target.reset();
                    }
                    // Jangan ulang seleksi tiap 2ms saat tidak ada target.
                    next_aim_target = now + AIM_TARGET_REFRESH;
                }
                if (aim_target) {
                    std::optional<Vec3> target_pos = aim_target->position;
                    if (aim_target->handle) {
                        target_pos =
                            resolve_head_handle(*mem, reader, aim_target->player,
                                                *aim_target->handle);
                    }
                    auto origin = aim_origin(*mem, reader, state->local_player,
                                             last_col.local_root);
                    if (target_pos && origin.pos) {
                        auto rotation = Quat::look_rotation(target_pos->sub(*origin.pos),
                                                            Vec3{0.0f, 1.0f, 0.0f});
                        if (rotation) {
                            aim_local = state->local_player;
                            if (aim_writer.apply(*mem, aim_local, *rotation)) {
                                if (!aim_logged) {
                                    aim_logged = true;
                                    log_line(fmt("silent aim wrote rotation to %s player 0x%llX "
                                                 " (distance %.1fm)",
                                                 hit_part_id(hit_part_at(options.aim_part.load())),
                                                 static_cast<unsigned long long>(
                                                     aim_target->player),
                                                 target_pos->sub(*origin.pos).length()));
                                }
                            } else if (!aim_logged) {
                                aim_logged = true;
                                log_line("silent aim write failed (check /proc/pid/mem access)");
                            }
                        }
                    } else if (aim_target->handle) {
                        // Transform target hilang/berpindah; seleksi ulang di tick berikut.
                        aim_target.reset();
                        next_aim_target = now + AIM_TARGET_REFRESH;
                    }
                }
            } else {
                if (aim_writer.active()) {
                    aim_writer.release(*mem, aim_local);
                }
                aim_local = 0;
                aim_base.reset();
                aim_target.reset();
                aim_logged = false;
            }
        } else {
            if (aim_writer.active()) {
                aim_writer.release(*mem, aim_local);
                aim_local = 0;
            }
            if (tracker.has_prev()) {
                tracker.reset();
            }
            aim_base.reset();
            aim_target.reset();
            aim_was_armed = false;
            aim_logged = false;
        }

        if (!g_running.load()) {
            break;
        }
        auto now_end = FireClock::now();
        auto wake = next_collect;
        if (options.aim_collider.load() || options.sniper_aim_assist.load()) {
            auto feature_wake = now_end + std::chrono::milliseconds(8);
            if (feature_wake < wake) {
                wake = feature_wake;
            }
        }
        if (silent_enabled) {
            auto aim_wake = now_end + std::chrono::milliseconds(armed ? 2 : 15);
            if (aim_wake < wake) {
                wake = aim_wake;
            }
        }
        if (wake > now_end) {
            std::this_thread::sleep_for(wake - now_end);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    release_aim();
    restore_weapon();
    release_aim_collider();
    restore_aim_assist();
}
void apply_theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 5.0f;
    style.GrabRounding = 5.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TouchExtraPadding = ImVec2(2.0f, 2.0f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.06f, 0.09f, 0.88f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.16f, 0.22f, 0.90f);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.24f, 0.32f, 0.95f);
    style.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.30f, 0.40f, 1.00f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.35f, 0.90f, 0.55f, 1.00f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.32f, 0.14f, 0.16f, 0.95f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.45f, 0.18f, 0.20f, 1.00f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.55f, 0.20f, 0.22f, 1.00f);
    style.Colors[ImGuiCol_Border] = ImVec4(0.35f, 0.40f, 0.50f, 0.75f);
    style.ScaleAllSizes(1.0f);
}

void draw_text_shadow(ImDrawList *draw, float x, float y, ImU32 color, const char *text) {
    draw->AddText(ImVec2(x + 1.0f, y + 1.0f), IM_COL32(0, 0, 0, 210), text);
    draw->AddText(ImVec2(x, y), color, text);
}

bool menu_checkbox(const char *label, std::atomic<bool> &value) {
    bool local = value.load();
    if (ImGui::Checkbox(label, &local)) {
        value.store(local);
        return true;
    }
    return false;
}

void render_menu(const Snapshot &snap, EspOptions &options, float font_scale) {
    const float pos = 12.0f * font_scale;
    ImGui::SetNextWindowPos(ImVec2(pos, pos), ImGuiCond_FirstUseEver);
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float max_width = std::max(280.0f, display.x - 24.0f);
    const float max_height = std::max(240.0f, display.y - 24.0f);
    ImGui::SetNextWindowSize(
        ImVec2(std::min(400.0f, max_width), std::min(500.0f, max_height)),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(280.0f, 220.0f),
                                        ImVec2(max_width, max_height));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings;
    if (!ImGui::Begin("inclinatur", nullptr, flags)) {
        ImGui::End();
        return;
    }

    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 18.0f);
    ImGui::TextUnformatted(snap.status.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Separator();

    if (ImGui::BeginTabBar("inclinatur_tabs")) {
        if (ImGui::BeginTabItem("ESP")) {
            menu_checkbox("ESP enabled", options.esp_enabled);
            menu_checkbox("Box", options.show_box);
            menu_checkbox("Name", options.show_name);
            menu_checkbox("Health bar", options.show_health);
            menu_checkbox("Distance", options.show_distance);
            menu_checkbox("Weapon", options.show_weapon);
            menu_checkbox("Nearby enemy alert", options.show_alert);
            ImGui::Separator();
            menu_checkbox("Visible only", options.visible_only);
            menu_checkbox("Ignore knockdown", options.ignore_knockdown);
            ImGui::Separator();
            menu_checkbox("Ignore Morse", options.esp_ignore_morse);
            menu_checkbox("Ignore Wukong", options.esp_ignore_wukong);
            menu_checkbox("Ignore Orion", options.esp_ignore_orion);
            ImGui::TextDisabled("ESP team check: always active");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Aim")) {
            menu_checkbox("Silent aim", options.silent_aim);
            menu_checkbox("Show FOV", options.show_fov);
            const bool silent = options.silent_aim.load();
            const bool show_fov = options.show_fov.load();
            ImGui::BeginDisabled(!silent && !show_fov);
            float fov = options.aim_fov.load();
            if (ImGui::SliderFloat("FOV", &fov, 1.0f, 180.0f, "%.0f deg")) {
                options.aim_fov.store(std::clamp(fov, 1.0f, 180.0f));
            }
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!silent);
            int part_index = std::clamp(options.aim_part.load(), 0, HIT_PART_COUNT - 1);
            if (ImGui::BeginCombo("Hit part", hit_part_label(hit_part_at(part_index)))) {
                for (int i = 0; i < HIT_PART_COUNT; ++i) {
                    const HitPart part = hit_part_at(i);
                    const bool selected = i == part_index;
                    if (ImGui::Selectable(hit_part_label(part), selected)) {
                        options.aim_part.store(i);
                    }
                    if (selected) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::Separator();
            menu_checkbox("Sniper aim assist", options.sniper_aim_assist);
            menu_checkbox("Aim Collider", options.aim_collider);
            ImGui::BeginDisabled(!options.aim_collider.load());
            int collider_part = std::clamp(options.aim_collider_part.load(), 0,
                                           HIT_PART_COUNT - 1);
            if (ImGui::BeginCombo("Collider part",
                                  hit_part_label(hit_part_at(collider_part)))) {
                for (int i = 0; i < HIT_PART_COUNT; ++i) {
                    const HitPart part = hit_part_at(i);
                    const bool selected = i == collider_part;
                    if (ImGui::Selectable(hit_part_label(part), selected)) {
                        options.aim_collider_part.store(i);
                    }
                    if (selected) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("Override game aim-assist target collider");
            ImGui::Separator();
            ImGui::BeginDisabled(!silent);
            menu_checkbox("Ignore knockdown", options.aim_ignore_knockdown);
            menu_checkbox("Ignore Morse", options.aim_ignore_morse);
            menu_checkbox("Ignore Wukong", options.aim_ignore_wukong);
            menu_checkbox("Ignore Orion", options.aim_ignore_orion);
            ImGui::EndDisabled();
            ImGui::TextDisabled("Team check and visible check: always active");
            ImGui::TextDisabled("Aim active only during a match");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Weapon")) {
            menu_checkbox("No Spread", options.no_spread);
            menu_checkbox("No Recoil", options.no_recoil);
            ImGui::Separator();
            menu_checkbox("All weapons", options.weapon_all);
            ImGui::BeginDisabled(options.weapon_all.load());
            ImGui::TextDisabled("Weapon whitelist");
            ImGui::BeginChild("weapon_whitelist", ImVec2(0.0f, 170.0f), true);
            uint64_t mask = options.weapon_mask.load();
            for (int i = 0; i < WEAPON_WHITELIST_COUNT; ++i) {
                bool checked = (mask & (uint64_t{1} << i)) != 0;
                if (ImGui::Checkbox(WEAPON_WHITELIST[i].label, &checked)) {
                    if (checked) {
                        mask |= uint64_t{1} << i;
                    } else {
                        mask &= ~(uint64_t{1} << i);
                    }
                    options.weapon_mask.store(mask);
                }
            }
            ImGui::EndChild();
            ImGui::EndDisabled();
            ImGui::TextDisabled("Active local weapon only; restores on switch");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("System")) {
            ImGui::TextDisabled("Features active only during a match");
            ImGui::Separator();
            if (ImGui::Button("Exit", ImVec2(-FLT_MIN, 0.0f))) {
                g_running.store(false);
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void render_esp(const Snapshot &snap, EspOptions &options, const DisplayInfo &display,
                float font_scale) {
    const bool esp_enabled = options.esp_enabled.load();
    const bool ignore_knockdown = options.ignore_knockdown.load();
    const bool visible_only = options.visible_only.load();
    const bool ignore_morse = options.esp_ignore_morse.load();
    const bool ignore_wukong = options.esp_ignore_wukong.load();
    const bool ignore_orion = options.esp_ignore_orion.load();
    auto passes_filter = [&](const EspEntity &e) {
        if (ignore_knockdown && e.knocked) {
            return false;
        }
        if (ignore_morse && e.in_stealth) {
            return false;
        }
        if (ignore_wukong && e.wearing_camouflage) {
            return false;
        }
        if (ignore_orion && e.in_skill_transform) {
            return false;
        }
        if (visible_only && !e.visible && !e.in_skill_transform && !e.wearing_camouflage) {
            return false;
        }
        return true;
    };

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    const float width = static_cast<float>(display.width);
    const float height = static_cast<float>(display.height);

    if (esp_enabled) {
        size_t nearby = 0;
        for (const auto &e : snap.entities) {
            if (passes_filter(e) && e.distance >= 0.0f && e.distance <= NEARBY_RADIUS_M) {
                ++nearby;
            }
        }

        if (snap.in_match && options.show_alert.load()) {
            char alert[96];
            std::snprintf(alert, sizeof(alert), "Nearby enemies <=%.0fm: %zu", NEARBY_RADIUS_M,
                          nearby);
            ImVec2 text_size = ImGui::CalcTextSize(alert);
            const float pad_x = 10.0f * font_scale;
            const float pad_y = 5.0f * font_scale;
            const float x = (width - text_size.x) * 0.5f;
            const float y = 8.0f * font_scale;
            const ImU32 border =
                nearby > 0 ? IM_COL32(255, 80, 80, 235) : IM_COL32(160, 170, 190, 180);
            const ImU32 text_color =
                nearby > 0 ? IM_COL32(255, 110, 110, 255) : IM_COL32(220, 225, 235, 230);
            draw->AddRectFilled(ImVec2(x - pad_x, y - pad_y),
                                ImVec2(x + text_size.x + pad_x, y + text_size.y + pad_y),
                                IM_COL32(12, 14, 20, 205), 6.0f * font_scale);
            draw->AddRect(ImVec2(x - pad_x, y - pad_y),
                          ImVec2(x + text_size.x + pad_x, y + text_size.y + pad_y), border,
                          6.0f * font_scale, 0, 1.5f * font_scale);
            draw->AddText(ImVec2(x, y), text_color, alert);
        }
    }

    if (!snap.in_match || !snap.camera.valid) {
        return;
    }

    if (options.show_fov.load()) {
        const float radius =
            fov_circle_radius(snap.camera.m, width, height, options.aim_fov.load());
        if (radius > 0.0f) {
            draw->AddCircle(ImVec2(width * 0.5f, height * 0.5f), radius,
                            IM_COL32(255, 255, 255, 255), 0, 1.5f * font_scale);
        }
    }

    if (!esp_enabled) {
        return;
    }

    const bool show_box = options.show_box.load();
    const bool show_name = options.show_name.load();
    const bool show_health = options.show_health.load();
    const bool show_distance = options.show_distance.load();
    const bool show_weapon = options.show_weapon.load();
    const bool draw_box_any = show_box || show_name || show_health || show_distance || show_weapon;
    const float line_height = ImGui::GetFontSize();

    for (const auto &e : snap.entities) {
        if (!passes_filter(e)) {
            continue;
        }
        if (!draw_box_any) {
            continue;
        }

        ProjectedPoint head_point;
        ProjectedPoint root_point;
        if (!project_world(snap.camera.m, e.head, width, height, head_point) ||
            !project_world(snap.camera.m, e.root, width, height, root_point)) {
            continue;
        }
        if (!(root_point.y > head_point.y + 2.0f)) {
            continue;
        }
        const float top = head_point.y;
        const float bottom = root_point.y;
        const float box_height = bottom - top;
        if (box_height > height * 2.5f) {
            continue;
        }
        const float box_width = std::clamp(box_height * 0.45f, 4.0f, width * 0.5f);
        const float center_x = (head_point.x + root_point.x) * 0.5f;
        const float x0 = center_x - box_width * 0.5f;
        const float x1 = center_x + box_width * 0.5f;

        if (x1 < 0.0f || x0 > width || bottom < 0.0f || top > height) {
            continue;
        }

        const ImU32 color = e.knocked ? IM_COL32(255, 190, 60, 255)
                                      : (e.visible ? IM_COL32(80, 255, 120, 255)
                                                   : IM_COL32(255, 90, 90, 255));
        if (show_box) {
            draw->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), color, 0.0f, 0,
                          1.6f * font_scale);
        }

        if (show_health) {
            const float max_hp = static_cast<float>(std::max(1, e.max_hp));
            const float ratio = std::clamp(static_cast<float>(e.hp) / max_hp, 0.0f, 1.0f);
            const float bar_width = std::max(3.0f, box_width * 0.08f);
            const float gap = std::max(2.0f, box_width * 0.06f);
            const float bx0 = x0 - gap - bar_width;
            const float bx1 = x0 - gap;
            draw->AddRectFilled(ImVec2(bx0, top), ImVec2(bx1, bottom),
                                IM_COL32(8, 8, 10, 210));
            const ImU32 hp_color = IM_COL32(static_cast<int>(255.0f * (1.0f - ratio)),
                                            static_cast<int>(255.0f * ratio), 60, 255);
            draw->AddRectFilled(ImVec2(bx0, bottom - box_height * ratio),
                                ImVec2(bx1, bottom), hp_color);
            draw->AddRect(ImVec2(bx0, top), ImVec2(bx1, bottom), IM_COL32(0, 0, 0, 220), 0.0f,
                          0, 1.0f);
        }

        if (show_name && (!e.name.empty() || e.knocked)) {
            std::string label = (e.name.empty() ? std::string("?") : e.name) +
                                (e.knocked ? std::string(" [KNOCK]") : std::string());
            ImVec2 size = ImGui::CalcTextSize(label.c_str());
            draw_text_shadow(draw, center_x - size.x * 0.5f,
                             top - line_height - 3.0f * font_scale,
                             IM_COL32(240, 243, 250, 255), label.c_str());
        }

        float below_y = bottom + 3.0f * font_scale;
        if (show_weapon) {
            std::string weapon_label = e.weapon.empty() ? "-" : e.weapon;
            ImVec2 size = ImGui::CalcTextSize(weapon_label.c_str());
            draw_text_shadow(draw, center_x - size.x * 0.5f, below_y,
                             IM_COL32(255, 210, 120, 255), weapon_label.c_str());
            below_y += line_height + 1.0f * font_scale;
        }
        if (show_distance && e.distance >= 0.0f) {
            char dist_text[32];
            std::snprintf(dist_text, sizeof(dist_text), "%.0fm", e.distance);
            ImVec2 size = ImGui::CalcTextSize(dist_text);
            draw_text_shadow(draw, center_x - size.x * 0.5f, below_y,
                             IM_COL32(200, 220, 255, 255), dist_text);
        }
    }
}

bool open_surface(ANativeWindow *&window, const DisplayInfo &display) {
    window = android::ANativeWindowCreator::Create("SurfaceView", display.width,
                                                   display.height, false);
    if (!window) {
        log_line("failed to create overlay surface");
        return false;
    }
    return true;
}

void close_surface(ANativeWindow *&window) {
    if (window) {
        android::ANativeWindowCreator::Destroy(window);
        window = nullptr;
    }
    android::ANativeWindowCreator::Cleanup();
}

class GlOverlay {
public:
    ~GlOverlay() { shutdown(); }

    bool init(ANativeWindow *window, const DisplayInfo &display) {
        window_ = window;
        display_ = display;
        ANativeWindow_acquire(window_);

        if (!create_context()) {
            shutdown();
            return false;
        }

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(static_cast<float>(display_.width),
                                static_cast<float>(display_.height));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;
        apply_theme();
        io.FontGlobalScale = 1.0f;

        if (!ImGui_ImplOpenGL3_Init("#version 300 es")) {
            log_line("ImGui_ImplOpenGL3_Init failed");
            ImGui::DestroyContext();
            shutdown();
            return false;
        }
        imgui_ready_ = true;
        log_line(fmt("overlay ready %dx%d rot=%d", display_.width,
                     display_.height, display_.rotation));
        return true;
    }

    void shutdown() {
        if (imgui_ready_) {
            imgui_ready_ = false;
            ImGui_ImplOpenGL3_Shutdown();
            ImGui::DestroyContext();
        }
        if (egl_display_ != EGL_NO_DISPLAY) {
            eglMakeCurrent(egl_display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (egl_context_ != EGL_NO_CONTEXT) {
                eglDestroyContext(egl_display_, egl_context_);
            }
            if (egl_surface_ != EGL_NO_SURFACE) {
                eglDestroySurface(egl_display_, egl_surface_);
            }
            eglTerminate(egl_display_);
            egl_display_ = EGL_NO_DISPLAY;
            egl_surface_ = EGL_NO_SURFACE;
            egl_context_ = EGL_NO_CONTEXT;
        }
        if (window_) {
            ANativeWindow_release(window_);
            window_ = nullptr;
        }
    }

    void frame(const Snapshot &snap, EspOptions &options) {
        ImGuiIO &io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(display_.width),
                                static_cast<float>(display_.height));
        input_drain(io);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();

        render_esp(snap, options, display_, 1.0f);
        render_menu(snap, options, 1.0f);

        ImGui::Render();
        glViewport(0, 0, display_.width, display_.height);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        eglSwapBuffers(egl_display_, egl_surface_);
        update_hit_rects();
        android::ANativeWindowCreator::ProcessMirrorDisplay();
    }

private:
    bool create_context() {
        const EGLint config_attributes[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 16,
            EGL_NONE,
        };
        egl_display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (egl_display_ == EGL_NO_DISPLAY ||
            eglInitialize(egl_display_, nullptr, nullptr) != EGL_TRUE) {
            log_line("eglInitialize failed");
            return false;
        }

        EGLint config_count = 0;
        EGLConfig config = nullptr;
        if (eglChooseConfig(egl_display_, config_attributes, &config, 1, &config_count) !=
                EGL_TRUE ||
            config_count < 1) {
            log_line("eglChooseConfig failed");
            return false;
        }

        EGLint native_format = 0;
        eglGetConfigAttrib(egl_display_, config, EGL_NATIVE_VISUAL_ID, &native_format);
        ANativeWindow_setBuffersGeometry(window_, display_.width, display_.height, native_format);

        const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        egl_context_ = eglCreateContext(egl_display_, config, EGL_NO_CONTEXT,
                                        context_attributes);
        egl_surface_ = eglCreateWindowSurface(egl_display_, config, window_, nullptr);
        if (egl_context_ == EGL_NO_CONTEXT || egl_surface_ == EGL_NO_SURFACE) {
            log_line("eglCreateContext/eglCreateWindowSurface failed");
            return false;
        }
        if (eglMakeCurrent(egl_display_, egl_surface_, egl_surface_, egl_context_) != EGL_TRUE) {
            log_line("eglMakeCurrent failed");
            return false;
        }
        eglSwapInterval(egl_display_, 0);
        glViewport(0, 0, display_.width, display_.height);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        return true;
    }

    ANativeWindow *window_ = nullptr;
    DisplayInfo display_;
    EGLDisplay egl_display_ = EGL_NO_DISPLAY;
    EGLSurface egl_surface_ = EGL_NO_SURFACE;
    EGLContext egl_context_ = EGL_NO_CONTEXT;
    bool imgui_ready_ = false;
};

bool refresh_display(DisplayInfo &display) {
    auto info = android::ANativeWindowCreator::GetDisplayInfo();
    if (info.width <= 0 || info.height <= 0) {
        return false;
    }
    if (info.width == display.width && info.height == display.height &&
        info.orientation == display.rotation) {
        return false;
    }
    display.width = info.width;
    display.height = info.height;
    display.rotation = info.orientation;
    input_set_display(display.width, display.height, display.rotation);
    log_line(fmt("display changed: %dx%d rot=%d", display.width, display.height,
                 display.rotation));
    return true;
}

} // namespace

int run_overlay(int forced_pid, EspOptions &options) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    auto info = android::ANativeWindowCreator::GetDisplayInfo();
    DisplayInfo display;
    if (info.width > 0 && info.height > 0) {
        display.width = info.width;
        display.height = info.height;
        display.rotation = info.orientation;
    } else {
        display.width = 1080;
        display.height = 1920;
    }
    input_set_display(display.width, display.height, display.rotation);

    ANativeWindow *window = nullptr;
    if (!open_surface(window, display)) {
        android::ANativeWindowCreator::Cleanup();
        return 1;
    }

    GlOverlay renderer;
    if (!renderer.init(window, display)) {
        close_surface(window);
        return 1;
    }

    input_init();

    SharedSnapshot shared;
    std::thread collector(collector_loop, forced_pid, &shared, std::ref(options));

    auto last = std::chrono::steady_clock::now();
    auto last_display_check = last;
    while (g_running.load()) {
        auto now = std::chrono::steady_clock::now();
        if (now - last_display_check >= std::chrono::milliseconds(250)) {
            last_display_check = now;
            if (refresh_display(display)) {
                renderer.shutdown();
                close_surface(window);
                if (!open_surface(window, display) || !renderer.init(window, display)) {
                    g_running.store(false);
                    break;
                }
            }
        }

        Snapshot snapshot;
        {
            std::lock_guard<std::mutex> lock(shared.mutex);
            snapshot = shared.snapshot;
        }
        renderer.frame(snapshot, options);

        now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - last).count();
        if (elapsed < 16000) {
            std::this_thread::sleep_for(std::chrono::microseconds(16000 - elapsed));
        }
        last = now;
    }

    g_running.store(false);
    if (collector.joinable()) {
        collector.join();
    }
    input_shutdown();
    renderer.shutdown();
    close_surface(window);
    return 0;
}

} // namespace esp
