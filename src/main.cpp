#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/prctl.h>
#include <optional>
#include <string>
#include <vector>

#include "core/aim.hpp"
#include "core/game.hpp"
#include "platform/overlay.hpp"

namespace {

using namespace esp;

struct Config {
    std::optional<int> pid;
    bool diag = false;
    bool once = false;
    bool help = false;
};

const char *HELP =
    "inclinatur - Free Fire 1.135.1 utility overlay (arm64, root)\n"
    "\n"
    "Usage: inclinatur [options]\n"
    "\n"
    "Options:\n"
    "  --pid <pid>   Use a specific game process (default: auto-detect; if the\n"
    "                game is not running, launch via am start / monkey)\n"
    "  --diag        One-shot verbose read-only diagnostics, no game launch\n"
    "  --once        One read-only ESP collection pass then exit (no menu/launch)\n"
    "  -h, --help    Show this help\n";

bool parse_args(int argc, char **argv, Config &cfg, std::string &err) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--diag") {
            cfg.diag = true;
        } else if (arg == "--once") {
            cfg.once = true;
        } else if (arg == "-h" || arg == "--help") {
            cfg.help = true;
        } else if (arg == "--pid") {
            if (i + 1 >= argc) {
                err = "--pid requires a pid number";
                return false;
            }
            const char *raw = argv[++i];
            char *end = nullptr;
            errno = 0;
            long value = std::strtol(raw, &end, 10);
            if (errno != 0 || end == raw || *end != '\0' || value <= 0 || value > INT_MAX) {
                err = std::string("invalid pid: ") + raw;
                return false;
            }
            cfg.pid = static_cast<int>(value);
        } else {
            err = "unknown argument: " + arg;
            return false;
        }
    }
    if (cfg.diag && cfg.once) {
        err = "--diag and --once cannot be combined";
        return false;
    }
    return true;
}

enum class ConnectKind { Connected, NoProcess, Error };

struct ConnectOutcome {
    ConnectKind kind = ConnectKind::Error;
    ProcessMem mem;
    std::string err;
};

ConnectOutcome connect_only(const Config &cfg) {
    ConnectOutcome out;
    if (cfg.pid) {
        std::string err;
        if (out.mem.connect(*cfg.pid, err)) {
            out.kind = ConnectKind::Connected;
            return out;
        }
        out.kind = ConnectKind::Error;
        out.err = err;
        return out;
    }

    std::vector<int> pids = find_game_pids();
    if (pids.empty()) {
        out.kind = ConnectKind::NoProcess;
        out.err = std::string("process ") + GAME_PACKAGE + " not found";
        return out;
    }
    std::string last_err;
    std::optional<ProcessMem> fallback;
    for (int pid : pids) {
        ProcessMem candidate;
        std::string err;
        if (!candidate.connect(pid, err)) {
            last_err = "pid " + std::to_string(pid) + ": " + err;
            continue;
        }
        if (il2cpp_metadata_ready(candidate)) {
            out.kind = ConnectKind::Connected;
            out.mem = std::move(candidate);
            return out;
        }
        if (!fallback) {
            fallback.emplace(std::move(candidate));
        }
    }
    if (fallback) {
        out.kind = ConnectKind::Connected;
        out.mem = std::move(*fallback);
        return out;
    }
    out.kind = ConnectKind::Error;
    out.err = last_err;
    return out;
}

void print_static_info(const StaticInfo &info) {
    std::string votes;
    for (size_t i = 0; i < info.votes.size(); ++i) {
        if (i) votes += "+";
        votes += info.votes[i];
    }
    std::printf("[static] block=0x%llX votes=%s map_id=0x%X game_mode=0x%X uid=0x%llX "
                "match_game=0x%llX\n",
                static_cast<unsigned long long>(info.block), votes.c_str(), info.map_id,
                info.game_mode, static_cast<unsigned long long>(info.local_user_id),
                static_cast<unsigned long long>(info.current_match_game));
    if (info.candidates.size() > 1) {
        std::printf("[static] other candidates:");
        for (size_t i = 0; i < info.candidates.size(); ++i) {
            if (i) std::printf(",");
            std::printf(" 0x%llX:", static_cast<unsigned long long>(info.candidates[i].first));
            for (size_t j = 0; j < info.candidates[i].second.size(); ++j) {
                if (j) std::printf("+");
                std::printf("%s", info.candidates[i].second[j].c_str());
            }
        }
        std::printf("\n");
    }
    for (const auto &note : info.notes) {
        std::printf("[static] %s\n", note.c_str());
    }
}

std::string opt_bool(const std::optional<bool> &v) {
    if (!v) return "?";
    return *v ? "true" : "false";
}

std::string opt_i32(const std::optional<int32_t> &v) {
    if (!v) return "?";
    return std::to_string(*v);
}

std::string opt_f32(const std::optional<float> &v) {
    if (!v) return "?";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", *v);
    return buf;
}

std::string opt_u32(const std::optional<uint32_t> &v) {
    if (!v) return "?";
    return std::to_string(*v);
}

int print_error(const char *prefix, const std::string &err) {
    std::fprintf(stderr, "%s%s\n", prefix, err.c_str());
    return 1;
}

int run_diag(const Config &cfg) {
    ConnectOutcome conn = connect_only(cfg);
    if (conn.kind == ConnectKind::NoProcess) {
        return print_error("[diag] ", conn.err + " (--diag does not launch the game)");
    }
    if (conn.kind != ConnectKind::Connected) {
        return print_error("[diag] ", conn.err);
    }
    const ProcessMem &mem = conn.mem;
    std::printf("[diag] pid=%d base=0x%llX exec_segments=%zu\n", mem.pid,
                static_cast<unsigned long long>(mem.base), mem.exec_ranges.size());

    StaticInfo info;
    std::string err;
    if (!resolve_static_fields(mem, info, err)) {
        return print_error("[diag] ", err);
    }
    print_static_info(info);

    std::optional<GameState> state;
    if (!resolve_state(mem, info, state, err)) {
        return print_error("[diag] ", err);
    }
    if (!state) {
        std::printf("[diag] no active match yet (CurrentMatchGame/m_Match/local player empty)\n");
        return 0;
    }
    std::printf("[state] match_game=0x%llX match_ctx=0x%llX local=0x%llX\n",
                static_cast<unsigned long long>(state->match_game),
                static_cast<unsigned long long>(state->match_ctx),
                static_cast<unsigned long long>(state->local_player));

    TransformReader reader;
    auto local_root = player_root_position(mem, reader, state->local_player);
    if (local_root) {
        std::printf("[local] root=(%.2f,%.2f,%.2f) via %s\n", local_root->first.x,
                    local_root->first.y, local_root->first.z, local_root->second);
    } else {
        std::printf("[local] root unreadable\n");
    }
    AimOrigin origin =
        aim_origin(mem, reader, state->local_player,
                   local_root ? std::optional<Vec3>(local_root->first) : std::nullopt);
    std::printf("[local] origin=%s", origin.source.c_str());
    if (origin.pos) {
        std::printf(" (%.2f,%.2f,%.2f)", origin.pos->x, origin.pos->y, origin.pos->z);
    }
    std::printf(" camera=");
    if (origin.camera) {
        std::printf("(%.2f,%.2f,%.2f)", origin.camera->x, origin.camera->y, origin.camera->z);
    } else {
        std::printf("-");
    }
    std::printf(" layout=%s\n", reader.layout_name());
    if (auto aim = current_aim(mem, state->local_player)) {
        std::printf("[aim] current=(%.4f,%.4f,%.4f,%.4f) forward=(%.4f,%.4f,%.4f)\n", aim->x,
                    aim->y, aim->z, aim->w, aim->forward().x, aim->forward().y,
                    aim->forward().z);
    } else {
        std::printf("[aim] current: unreadable/invalid\n");
    }
    FireSnapshot fire = FireSnapshot::capture(mem, state->local_player);
    std::printf("[fire] btn_down=%s smart_time=%s is_last_smart=%s aim_count=%s "
                "set_aim_count=%s next_aux=%s last_start=%s prepare=%s\n",
                opt_f32(fire.last_fire_btn_down_time).c_str(),
                opt_f32(fire.last_smart_fire_time).c_str(),
                opt_bool(fire.is_last_smart_fire).c_str(),
                opt_u32(fire.aim_count).c_str(),
                opt_u32(fire.call_set_aim_rotation_count).c_str(),
                opt_bool(fire.next_fire_action_from_aux_button).c_str(),
                opt_f32(fire.last_start_fire_time).c_str(),
                opt_bool(fire.is_prepare_attack).c_str());

    TeamJudge judge = make_team_judge(mem, state->local_player);
    std::printf("[team] local_team=%s error=%s\n", opt_i32(judge.local_team).c_str(),
                judge.local_team_error.empty() ? "-" : judge.local_team_error.c_str());

    PlayerCandidates scan = scan_players(mem, state->match_ctx);
    for (const auto &note : scan.notes) {
        std::printf("[scan] %s\n", note.c_str());
    }
    std::printf("[scan] total=%zu players=[", scan.players.size());
    for (size_t i = 0; i < scan.players.size(); ++i) {
        std::printf("%s0x%llX", i ? ", " : "",
                    static_cast<unsigned long long>(scan.players[i]));
    }
    std::printf("]\n");

    for (uint64_t player : scan.players) {
        const bool is_local = player == state->local_player;
        const bool plausible = player_is_plausible(mem, player);
        std::printf("[player] 0x%llX local=%d plausible=%d\n",
                    static_cast<unsigned long long>(player), is_local ? 1 : 0,
                    plausible ? 1 : 0);
        if (!is_local && plausible) {
            std::string team_err;
            std::string same_err;
            auto team = player_team(mem, player, &team_err);
            auto same = is_teammate(mem, judge, player, &same_err);
            std::printf("  team=%s same_team=%s team_err=%s same_err=%s\n",
                        opt_i32(team).c_str(), opt_bool(same).c_str(),
                        team_err.empty() ? "-" : team_err.c_str(),
                        same_err.empty() ? "-" : same_err.c_str());
        }

        LifeCheck life = player_life(mem, player);
        std::printf("  life: alive=%s knocked=%d really_dead=%s is_dead=%s hp=%s max_hp=%s "
                    "knock_pri=%s frozen=%s bleed=%s bleed_gs=%s\n",
                    opt_bool(life.alive).c_str(), life.knocked ? 1 : 0,
                    opt_bool(life.really_dead).c_str(), opt_bool(life.is_dead).c_str(),
                    opt_i32(life.cur_hp).c_str(), opt_i32(life.max_hp).c_str(),
                    opt_bool(life.knock_down_from_pri).c_str(),
                    opt_bool(life.frozen_knock_down).c_str(),
                    opt_bool(life.knocked_down_bleed).c_str(),
                    opt_bool(life.knock_down_bleeding_from_gs).c_str());
        for (const auto &note : life.notes) {
            std::printf("  life-note: %s\n", note.c_str());
        }

        VisibilityCheck vis = player_visibility(mem, player);
        std::printf("  visible=%s via %s method=%s\n", opt_bool(vis.visible).c_str(),
                    vis.source.c_str(), opt_bool(vis.method).c_str());
        for (const auto &arr : vis.arrays) {
            if (arr) {
                auto eval = arr->eval();
                std::printf("  bitarray value=0x%X initial=%d mode=%u eval=%s\n", arr->value,
                            arr->initial ? 1 : 0, arr->mode, opt_bool(eval).c_str());
            } else {
                std::printf("  bitarray -\n");
            }
        }

        std::string name_source;
        std::string weapon_source;
        std::string name = read_player_name(mem, player, &name_source);
        std::string weapon = read_player_weapon(mem, player, &weapon_source);
        std::printf("  name=\"%s\" (%s) weapon=\"%s\" (%s)\n", name.c_str(),
                    name_source.c_str(), weapon.c_str(), weapon_source.c_str());

        auto root = player_root_position(mem, reader, player);
        if (root) {
            std::printf("  root=(%.2f,%.2f,%.2f) via %s\n", root->first.x, root->first.y,
                        root->first.z, root->second);
        } else {
            std::printf("  root: unreadable\n");
        }
        HeadCheck head =
            player_head_position(mem, reader, player,
                                 root ? std::optional<Vec3>(root->first) : std::nullopt);
        if (head.world) {
            std::printf("  head=(%.3f,%.3f,%.3f) via %s", head.world->x, head.world->y,
                        head.world->z, head.source.c_str());
            if (head.managed_transform) {
                std::printf(" managed=0x%llX",
                            static_cast<unsigned long long>(*head.managed_transform));
            }
            std::printf("\n");
        } else {
            std::printf("  head: unreadable (%s)\n", head.source.c_str());
        }
        for (const auto &note : head.notes) {
            std::printf("  head-note: %s\n", note.c_str());
        }
        if (origin.pos && head.world) {
            std::printf("  distance=%.2fm\n", head.world->sub(*origin.pos).length());
        }
        if (plausible) {
            std::optional<Vec3> root_opt =
                root ? std::optional<Vec3>(root->first) : std::nullopt;
            for (int i = 0; i < HIT_PART_COUNT; ++i) {
                const HitPart part = hit_part_at(i);
                HitPartCheck pc = player_hit_part_position(mem, reader, player, part, root_opt,
                                                           head.world, true);
                if (pc.world) {
                    std::printf("  part[%02d] %-17s=(%.3f,%.3f,%.3f) via %s\n", i,
                                hit_part_id(part), pc.world->x, pc.world->y, pc.world->z,
                                pc.source.c_str());
                } else {
                    const std::string why = pc.notes.empty() ? "-" : pc.notes.front();
                    std::printf("  part[%02d] %-17s: failed (%s)\n", i, hit_part_id(part),
                                why.c_str());
                }
            }
        }
    }

    std::string camera_note;
    std::vector<Vec3> camera_refs;
    if (local_root) {
        camera_refs.push_back(local_root->first);
    }
    CameraMatrix camera = resolve_camera(mem, reader, state->match_game, state->local_player,
                                         camera_refs, &camera_note);
    if (camera.valid) {
        std::printf("[camera] valid managed=0x%llX native=0x%llX source=%s\n",
                    static_cast<unsigned long long>(camera.managed_camera),
                    static_cast<unsigned long long>(camera.native_camera),
                    camera.source.c_str());
        for (int row = 0; row < 4; ++row) {
            std::printf("[camera] m[%d]=[%.5f %.5f %.5f %.5f]\n", row,
                        camera.m[row], camera.m[4 + row], camera.m[8 + row],
                        camera.m[12 + row]);
        }
    } else {
        std::printf("[camera] invalid: %s\n", camera_note.c_str());
    }

    EspCollection col = collect_esp(mem, info, *state, reader, true,
                                    [](const std::string &line) {
                                        std::printf("%s\n", line.c_str());
                                    });
    std::printf("[collect] candidates=%zu enemies=%zu tim=%zu dead=%zu life?=%zu vis?=%zu "
                "invisible=%zu team?=%zu head?=%zu camera=%d layout=%s\n",
                col.candidates, col.entities.size(), col.teammates, col.dead_or_knocked,
                col.life_unknown, col.visibility_unknown, col.invisible, col.team_unknown,
                col.head_failed, col.camera.valid ? 1 : 0, reader.layout_name());
    return 0;
}

int run_once(const Config &cfg) {
    ConnectOutcome conn = connect_only(cfg);
    if (conn.kind == ConnectKind::NoProcess) {
        return print_error("[once] ", conn.err);
    }
    if (conn.kind != ConnectKind::Connected) {
        return print_error("[once] ", conn.err);
    }
    const ProcessMem &mem = conn.mem;
    StaticInfo info;
    std::string err;
    if (!resolve_static_fields(mem, info, err)) {
        return print_error("[once] ", err);
    }
    print_static_info(info);
    std::optional<GameState> state;
    if (!resolve_state(mem, info, state, err)) {
        return print_error("[once] ", err);
    }
    if (!state) {
        std::printf("[once] no active match yet\n");
        return 0;
    }
    TransformReader reader;
    EspCollection col = collect_esp(mem, info, *state, reader, false);
    std::printf("[once] pid=%d enemies=%zu tim=%zu dead=%zu life?=%zu vis?=%zu invisible=%zu "
                "team?=%zu head?=%zu camera=%d layout=%s\n",
                mem.pid, col.entities.size(), col.teammates, col.dead_or_knocked,
                col.life_unknown, col.visibility_unknown, col.invisible, col.team_unknown,
                col.head_failed, col.camera.valid ? 1 : 0, reader.layout_name());
    if (col.camera.valid) {
        std::printf("[once] camera source=%s\n", col.camera.source.c_str());
    }
    for (const auto &e : col.entities) {
        std::printf("[once] 0x%llX name=\"%s\" weapon=\"%s\" hp=%d/%d knock=%d vis=%d "
                    "dist=%.1f\n",
                    static_cast<unsigned long long>(e.player), e.name.c_str(), e.weapon.c_str(),
                    e.hp, e.max_hp, e.knocked ? 1 : 0, e.visible ? 1 : 0, e.distance);
    }
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    prctl(PR_SET_NAME, "com.dts.freefir", 0, 0, 0);
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    if (argc > 0 && argv[0]) {
        static const char fake[] = "com.dts.freefireth";
        size_t cap = std::strlen(argv[0]);
        if (cap >= sizeof(fake) - 1) {
            std::memcpy(argv[0], fake, sizeof(fake));
        }
    }
    Config cfg;
    std::string err;
    if (!parse_args(argc, argv, cfg, err)) {
        std::fprintf(stderr, "inclinatur: %s\n", err.c_str());
        std::fprintf(stderr, "Try 'inclinatur --help'.\n");
        return 2;
    }
    if (cfg.help) {
        std::fputs(HELP, stdout);
        return 0;
    }
    if (cfg.diag) {
        return run_diag(cfg);
    }
    if (cfg.once) {
        return run_once(cfg);
    }
    esp::EspOptions options;
    return esp::run_overlay(cfg.pid.value_or(0), options);
}
