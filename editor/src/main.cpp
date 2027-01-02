// Giant Editor. Opens a window, starts the graphics device and renders the
// scene and panels every frame. Everything it can do is a command (editor_commands.h),
// and --mcp lets Claude Code or another MCP client run those commands.
//
//   giant_editor [--frames N] [--backend null|d3d12] [--software] [--hidden] [--background]
//                [--debug-layer] [--require-validation] [--no-vsync] [--mcp]
//                [--scripts path/to/Scripts.dll] [--allow-mods-scripts-by-command]
//                [--allow-scripts-by-command] [--chat-asks] [--muted]
//                [--game path/to/world [--player-settings file]] [--foliage-instances N]
//                [--pipeline-threads N]
//
// With game.json beside it (a folder made by package_game) the program is
// that game without being told: see take_packaged_game.
// --background shows the window as usual (drawn and timed as any) but it never takes the
// keyboard's focus, and on Windows it opens under the other windows and stays there when
// set_window_size sizes it: gates and test runs on someone's machine beside their own work.
// Input from the keyboard does not reach it.
// --require-validation fails the run if the GPU validation layer is not
// actually running (CI uses it so "no validation errors" means something).
// --mcp speaks MCP over stdin/stdout (logs go to stderr); the editor closes
// when the client disconnects. --scripts loads C# scripts at start-up.
// --allow-mods-scripts-by-command is for automated runs: enable_mod then
// allows a mod's scripts itself, where the editor otherwise asks the person
// in its window (a script is a program with their rights; docs/mods.md).
// --allow-scripts-by-command is the same for load_scripts, which otherwise
// loads a file only once the person allowed it in the window
// (docs/scripting.md). --chat-asks has Claude's changes from the chat wait
// for the person's answer even with --hidden, where no one can give it
// (tests of the waiting; with a window it is the Chat panel's own box).
// --foliage-instances N: room for N instances of GPU foliage a frame (RendererDesc::
// foliage_instances; 4096 to 4194304, 64 bytes each; default 524288): dense grass grown past
// it is thinned alike. Set at start-up, never mid-game (stress tests of denser fields).
// --pipeline-threads N: the graphics pipelines are made on N threads as it starts (1 to 64; default
// all of the processor's but one, 8 at the most): how a first start goes on a smaller processor.
// --muted starts the run with every sound muted (the gates and probes, beside someone's own
// work): the toolbar's speaker button, Ctrl+M or mute_sounds lets them be heard again. Not kept.
#include "chat_bridge.h"
#include "unseen_frames.h"
#include "building_commands.h"
#include "break_effects.h"
#include "explosives.h"
#include "fire_state.h"
#include "smoke_state.h"
#include "editor_commands.h"
#include "lakes_filling.h"
#include "live_cells.h"
#include "live_snapshot.h"
#include "mcp_pump.h"
#include "mesh_collision.h"
#include "mesh_library.h"
#include "asset_index.h"
#include "asset_thumbnails.h"
#include "texture_library.h"
#include "foliage_mask_sync.h"
#include "scene_ground.h"
#include "scene_render.h"
#include "cutscene_export.h"
#include "cutscene_state.h"
#include "effects_state.h"
#include "particle_world.h"
#include "event_effects.h"
#include "water_falls.h"
#include "unreal_import.h"
#include "water_surf.h"
#include "water_rocks.h"
#include "fish_schools.h"
#include "weather_effects.h"
#include "weather_lens.h"
#include "icicles.h"
#include "ui/imgui_layer.h"
#include "ui/start_screen.h"
#include "viewport_camera.h"
#include "far_ground.h"
#include "far_scatter.h"
#include "scatter_placer.h"
#include "animation_state.h"
#include "cloth_state.h"
#include "road_bodies.h"
#include "rope_state.h"
#include "hair_state.h"
#include "pose_bakes.h"
#include "people_list.h"
#include "people_routines.h"
#include "people_senses.h"
#include "people_figures.h"
#include "people_state.h"
#include "people_travel.h"
#include "swing_state.h"
#include "nav_state.h"
#include "ragdoll_state.h"
#include "link_clips.h"
#include "walker_state.h"
#include "audio_state.h"
#include "profiler.h"
#include "growth_pulse.h"
#include "growth_state.h"
#include "follower_state.h"
#include "hand_state.h"
#include "kick_state.h"
#include "limb_state.h"
#include "key_binds.h"
#include "translations.h"
#include "camera_rigs.h"
#include "photo_mode.h"
#include "large_photo.h"
#include "trigger_state.h"
#include "use_state.h"
#include "checkpoint_state.h"
#include "order_state.h"
#include "ride_state.h"
#include "footfall_state.h"
#include "footprint_trail.h"
#include "hit_targets.h"
#include "physics_state.h"
#include "play_state.h"
#include "clock_state.h"
#include "water_meshes.h"
#include "giant_waves.h"
#include "tides.h"
#include "water_shore.h"
#include "river_below.h"
#include "water_wake.h"
#include "giant/world/chop.h"
#include "giant/world/water.h"
#include "weather_state.h"
#include "path_draw_tool.h"
#include "scatter_brush_tool.h"
#include "terrain_brush_tool.h"
#include "terrain_meshes.h"
#include "ground_relief.h"
#include "world_streaming.h"
#include "game_menus.h"
#include "view_jump.h"
#include "game_package.h"
#include "game_saves.h"
#include "game_ui.h"
#include "ui/animation_cards.h"
#include "ui/character_cards.h"
#include "ui/panels.h"

#include "giant/ai/mcp_server.h"
#include "giant/core/log.h"
#include "giant/core/log_history.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/core/thread_time.h"
#include "giant/platform/crash_report.h"
#include "giant/platform/line_reader.h"
#include "giant/platform/process_memory.h"
#include "giant/platform/process.h"
#include "giant/platform/window.h"
#include "giant/render/renderer.h"
#include "giant/render/wet_soles.h"
#include "giant/rhi/rhi.h"
#include "giant/world/weather.h"
#include "giant/script/script_host.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <string_view>
#include <system_error>

#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h> // before shellapi.h, which needs its types
#include <shellapi.h>
// clang-format on
#endif

namespace {

using namespace giant;

struct Options {
    u64 max_frames = 0; // 0 = run until the window closes
    rhi::Backend backend = rhi::default_backend();
    bool software = false;
    bool hidden = false;
    bool background = false; // shown, but never focused or brought to the front (test runs beside someone's work)
    bool debug_layer = false;
    bool require_validation = false;
    bool vsync = true;
    bool mcp = false;
    std::string scripts; // C# script assembly to load at start-up
    bool allow_mods_scripts_by_command = false; // automated runs: enable_mod allows a mod's scripts without asking the person
    bool allow_scripts_by_command = false;      // automated runs: load_scripts loads a file without asking the person
    bool chat_asks = false;                     // Claude's changes from the chat wait for the person even with --hidden
    bool muted = false;                         // every sound muted for this run (EditorLayout::mute_for_run)
    std::string game_name;       // a packaged game's (game.json beside the program): its window's title, its settings' folder
    std::string player_settings; // a game: the file its settings are kept in (empty: in the person's settings folder)
    std::string game; // a world folder to run as a game (its menus lead, no editor panels); empty: the editor
    u32 foliage_instances = render::RendererDesc{}.foliage_instances; // --foliage-instances
    u32 pipeline_threads = 0; // --pipeline-threads (0: by the processor)
};

// The command line as UTF-8. On Windows, main's argv is in the ANSI code
// page, which garbles paths outside it; the wide command line does not.
std::vector<std::string> utf8_args(int argc, char** argv) {
    std::vector<std::string> args;
#if defined(_WIN32)
    (void)argc;
    (void)argv;
    int count = 0;
    LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (wide != nullptr) {
        for (int i = 0; i < count; ++i) {
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr);
            std::string text(bytes > 0 ? static_cast<usize>(bytes) : 0, '\0');
            if (bytes > 0) {
                WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text.data(), bytes, nullptr, nullptr);
                text.pop_back(); // the terminator
            }
            args.push_back(std::move(text));
        }
        LocalFree(wide);
        return args;
    }
#endif
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    return args;
}

bool parse_options(const std::vector<std::string>& argv, Options& out) {
    const usize argc = argv.size();
    for (usize i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            out.max_frames = std::strtoull(argv[++i].c_str(), nullptr, 10);
        } else if (arg == "--backend" && i + 1 < argc) {
            const std::string_view name = argv[++i];
            if (name == "null") {
                out.backend = rhi::Backend::null;
            } else if (name == "d3d12") {
                out.backend = rhi::Backend::d3d12;
            } else {
                log_error("editor", "unknown backend: " + std::string(name));
                return false;
            }
        } else if (arg == "--software") {
            out.software = true;
        } else if (arg == "--hidden") {
            out.hidden = true;
        } else if (arg == "--background") {
            out.background = true;
        } else if (arg == "--debug-layer") {
            out.debug_layer = true;
        } else if (arg == "--require-validation") {
            out.debug_layer = true;
            out.require_validation = true;
        } else if (arg == "--no-vsync") {
            out.vsync = false;
        } else if (arg == "--mcp") {
            out.mcp = true;
        } else if (arg == "--allow-mods-scripts-by-command") {
            out.allow_mods_scripts_by_command = true;
        } else if (arg == "--allow-scripts-by-command") {
            out.allow_scripts_by_command = true;
        } else if (arg == "--chat-asks") {
            out.chat_asks = true;
        } else if (arg == "--muted") {
            out.muted = true;
        } else if (arg == "--foliage-instances" && i + 1 < argc) {
            const u64 n = std::strtoull(argv[++i].c_str(), nullptr, 10);
            if (n < 4096 || n > (u64{1} << 22)) {
                log_error("editor", "--foliage-instances needs 4096 to 4194304");
                return false;
            }
            out.foliage_instances = static_cast<u32>(n);
        } else if (arg == "--pipeline-threads" && i + 1 < argc) {
            const u64 n = std::strtoull(argv[++i].c_str(), nullptr, 10);
            if (n < 1 || n > 64) {
                log_error("editor", "--pipeline-threads needs 1 to 64");
                return false;
            }
            out.pipeline_threads = static_cast<u32>(n);
        } else if (arg == "--scripts" && i + 1 < argc) {
            out.scripts = argv[++i];
        } else if (arg == "--player-settings" && i + 1 < argc) {
            out.player_settings = argv[++i];
            if (out.player_settings.empty()) {
                log_error("editor", "--player-settings needs a file");
                return false;
            }
        } else if (arg == "--game" && i + 1 < argc) {
            out.game = argv[++i];
            if (out.game.empty()) {
                log_error("editor", "--game needs a world folder");
                return false;
            }
        } else {
            log_error("editor", "unknown option: " + std::string(arg));
            return false;
        }
    }
    return true;
}

// Where Giant.Scripting.dll is: next to the editor in a download, one level
// up in a build tree.
std::filesystem::path find_managed_dir() {
    const std::filesystem::path exe = platform::executable_dir();
    std::error_code error;
    for (const auto& dir : {exe / "managed", exe.parent_path() / "managed"}) {
        if (std::filesystem::exists(dir / "Giant.Scripting.dll", error)) {
            return dir;
        }
    }
    return exe / "managed";
}

// The Unreal exporter: beside the editor in its package, else in the source tree above the build.
std::filesystem::path unreal_script() {
    const std::filesystem::path exe = platform::executable_dir();
    std::error_code error;
    for (std::filesystem::path up = exe; !up.empty(); up = up.parent_path()) {
        if (std::filesystem::path script = up / "tools" / "unreal" / "giant_export.py"; std::filesystem::exists(script, error)) return script;
        if (up == up.parent_path()) break;
    }
    return exe / "unreal" / "giant_export.py";
}

// The program's own file (package_game copies it under the game's name). Empty when it cannot be
// told (anywhere but Windows and Linux).
std::filesystem::path program_file() {
#if defined(_WIN32)
    std::wstring name(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (length == 0 || length >= name.size()) return {};
    name.resize(length);
    return std::filesystem::path(name);
#else
    std::error_code error;
    const std::filesystem::path file = std::filesystem::read_symlink("/proc/self/exe", error);
    return error ? std::filesystem::path() : file;
#endif
}

// A packaged game (game_package.h): a game's game.json beside the program makes the program that
// game, unless it was started as another (--game). Its working folder becomes its own: the world's
// paths are from there, wherever it was started from (paths on the command line are made whole
// first). Its scripts are loaded unasked, as --scripts': whoever runs a game runs what it is made
// of. Another program's game.json (no "giant_game": 1) is let be. False (logged): it is a game's
// and cannot be run.
bool take_packaged_game(Options& options) {
    if (!options.game.empty()) return true;
    const std::filesystem::path folder = platform::executable_dir();
    std::error_code error;
    const std::filesystem::path file = folder / std::string(editor::k_game_file);
    if (!std::filesystem::is_regular_file(file, error)) return true;
    const std::optional<std::string> text = read_text_file(file, 65536);
    // (Some other program's game.json, or none that can be read: the editor, as ever.)
    if (!text || !editor::is_game_info(*text)) return true;
    std::string why;
    const std::optional<editor::GameInfo> info = editor::game_info_from_text(*text, why);
    if (!info) {
        log_error("game", "game.json beside the program: " + why);
        return false;
    }
    // (Paths given on the command line are from where it was started, not from the game's folder.)
    for (std::string* given : {&options.player_settings, &options.scripts}) {
        if (given->empty()) continue;
        const std::filesystem::path whole = std::filesystem::absolute(path_from_utf8(*given), error);
        if (!error) *given = path_to_utf8(whole);
    }
    std::filesystem::current_path(folder, error);
    if (error) {
        log_error("game", "the game's folder could not be made the working folder: " + error.message());
        return false;
    }
    options.game = info->world;
    options.game_name = info->name;
    if (options.scripts.empty()) options.scripts = info->scripts;
    log_info("game", info->name + " " + info->version);
    return true;
}

// The editor's settings on this machine, the person's own (where the chat's key is too): %APPDATA%\Giant,
// or $XDG_CONFIG_HOME/Giant, or ~/.config/Giant. Empty when none of those is set.
std::filesystem::path settings_folder() {
#if defined(_WIN32)
    const std::filesystem::path base = environment_path("APPDATA");
#else
    std::filesystem::path base = environment_path("XDG_CONFIG_HOME");
    if (base.empty() || !base.is_absolute()) {
        const std::filesystem::path home = environment_path("HOME");
        base = home.empty() ? std::filesystem::path() : home / ".config";
    }
#endif
    return base.empty() || !base.is_absolute() ? std::filesystem::path() : base / "Giant";
}

// C# scripts: starts .NET when first needed, applies load/unload requests
// from commands, and runs a frame of the scripts.
class ScriptRunner {
public:
    ScriptRunner(ai::CommandRegistry& commands, editor::EditorState& state)
        : m_commands(commands), m_state(state) {
        // take_snapshot's scripts rows: only once .NET runs (a snapshot never starts it).
        m_state.report_scripts = [this](editor::LiveReport& report) {
            if (m_host == nullptr) {
                return;
            }
            const script::ManagedMemory memory = m_host->memory();
            if (!memory.known) {
                return;
            }
            report.add("assemblies loaded", memory.sets);
            report.add("unloaded assemblies still held", memory.lingering_sets);
            report.add("scripts running", memory.scripts);
            editor::LiveReport totals = report.group(editor::k_live_totals);
            // (.NET's numbers are the whole process's: the scripts, Giant.Scripting and the chat.)
            totals.add("managed heap (all .NET)", 0, memory.heap_bytes);
            totals.add("managed memory held from the OS (all .NET, as of its last collection)", 0, memory.committed_bytes);
            totals.add(editor::k_managed_allocated, 0, memory.allocated_bytes);
        };
    }
    ~ScriptRunner() { m_state.report_scripts = nullptr; }
    ScriptRunner(const ScriptRunner&) = delete;
    ScriptRunner& operator=(const ScriptRunner&) = delete;

    void update(float delta_seconds) {
        if (m_state.scripts_unload_requested) {
            m_state.scripts_unload_requested = false;
            if (m_host != nullptr) {
                m_host->unload_scripts();
            }
            m_state.scripts_loaded.clear();
        }
        if (!m_state.scripts_to_load.empty()) {
            const std::string path = std::move(m_state.scripts_to_load);
            m_state.scripts_to_load.clear();
            if (start()) {
                const std::filesystem::path file(std::u8string(path.begin(), path.end()));
                // (The loaded file again: a rebuild, reloaded keeping state unless asked fresh. If it cannot
                // load, the running scripts run on and stay listed.)
                const auto same_file = [&] {
                    if (path == m_state.scripts_loaded) return true;
                    const std::string a = editor::script_file_key(file);
                    const std::string b = editor::script_file_key(
                        std::filesystem::path(std::u8string(m_state.scripts_loaded.begin(), m_state.scripts_loaded.end())));
                    return !a.empty() && a == b; // (two spellings of one file)
                };
                const bool keep = !m_state.scripts_fresh && !m_state.scripts_loaded.empty() && same_file();
                m_state.scripts_fresh = false;
                bool kept = false; // (the load failed and the scripts loaded before run on as they were)
                if (keep) {
                    // (Named as it was loaded, so the host knows it for the same file however it was spelled now.)
                    const std::filesystem::path loaded(std::u8string(m_state.scripts_loaded.begin(), m_state.scripts_loaded.end()));
                    if (!m_host->reload_scripts(loaded)) {
                        kept = m_host->kept_scripts();
                        if (!kept) m_state.scripts_loaded.clear(); // (the reload failed past the point the old ones could run on)
                    }
                } else if (m_host->load_scripts(file)) {
                    m_state.scripts_loaded = path;
                } else {
                    // (A file that could not load: the scripts loaded before run on and stay listed.)
                    kept = m_host->kept_scripts();
                    if (!kept) m_state.scripts_loaded.clear();
                }
                if (m_state.mods_scripts_loaded.empty() && !kept) {
                    // (Scripts hear of what happens from when they are loaded; beside mods' scripts, what those have yet to hear too.)
                    m_events_told = m_state.routines != nullptr ? m_state.routines->changes() : 0;
                    m_events_missed = false;
                }
            }
        }
        update_mods_scripts();
        if (m_host != nullptr && (!m_state.scripts_loaded.empty() || !m_state.mods_scripts_loaded.empty())) {
            tell_person_events();
            m_host->update(delta_seconds);
        }
        m_state.scripts_running = m_host != nullptr ? m_host->running_scripts() : 0;
    }

    // .NET, started when first needed (by scripts, or the chat). Null when it cannot be.
    script::ScriptHost* host() { return start() ? m_host.get() : nullptr; }

private:
    // The open world's mods' scripts (EditorState::mods_scripts, found by open_world): loaded beside the
    // world's own when the world is opened, unloaded when it is closed or opened again.
    void update_mods_scripts() {
        const bool active = m_state.world != nullptr && m_state.world->active(m_state.scene_generation);
        const editor::ModsScriptsKey want =
            editor::mods_scripts_key(m_state.mods_scripts, active, m_state.world != nullptr ? m_state.world->session() : 0);
        if (want == m_mods_loaded && !m_mods_partly) {
            return;
        }
        m_mods_loaded = want;
        m_mods_partly = false;
        if (m_host != nullptr) {
            m_host->unload_added_scripts(); // (whatever was added: also one that did not start)
        }
        m_state.mods_scripts_loaded.clear();
        if (want == editor::ModsScriptsKey{}) {
            return;
        }
        if (!start()) {
            log_error("editor", "the mods' scripts were not loaded: .NET could not be started");
            return;
        }
        // (A copy: a script may run commands as it starts, open_world among them, which finds the scripts anew.)
        const std::vector<editor::ModsScripts::Run> run = m_state.mods_scripts.run;
        for (const editor::ModsScripts::Run& one : run) {
            if (m_host->add_scripts(path_from_utf8(one.path))) {
                m_state.mods_scripts_loaded.push_back(one.mod);
            } else {
                log_error("editor", "the scripts of the mod \"" + one.mod + "\" could not be loaded (see above)");
            }
            const bool still = m_state.world != nullptr && m_state.world->active(m_state.scene_generation);
            if (!(editor::mods_scripts_key(m_state.mods_scripts, still, m_state.world != nullptr ? m_state.world->session() : 0) == want)) {
                m_mods_partly = true; // (one of them changed what runs: the next frame loads what does then, anew)
                break;
            }
        }
        if (m_state.scripts_loaded.empty()) {
            // (Scripts hear of what happens from when they are loaded; beside the world's own, from when those were.)
            m_events_told = m_state.routines != nullptr ? m_state.routines->changes() : 0;
            m_events_missed = false;
        }
    }

    // What happened to people's behaviours since the scripts were last told, a share a frame
    // (many at once are told over the frames after: never more script time in one).
    void tell_person_events() {
        if (m_state.routines == nullptr || m_events_told >= m_state.routines->changes()) {
            return;
        }
        // (More waiting than are kept; not those of another scene, which are not told on purpose.)
        const u64 made = m_state.routines->changes();
        if (made - m_events_told > editor::PeopleRoutines::k_changes_kept && !m_events_missed) {
            m_events_missed = true; // (said once a load)
            log_warning("editor", "more happened to people than scripts are told of a frame: the oldest events were not told");
        }
        m_changes.clear();
        m_events.clear();
        m_state.routines->changes_since(m_state.scene, m_events_told, k_events_a_frame, m_changes);
        for (const editor::PeopleRoutines::Change& c : m_changes) {
            m_events.push_back({c.person, c.behaviour, c.from, c.to, c.seconds});
        }
        m_host->person_events(m_events);
    }

    bool start() {
        if (m_host != nullptr) {
            return true;
        }
        if (!m_state.dotnet_available) {
            return false;
        }
        script::ScriptHostDesc desc;
        desc.managed_dir = find_managed_dir();
        // Scripts are game logic: their changes skip the editor's undo history.
        desc.commands = [this](std::string_view name, std::string_view args) {
            const ai::CommandResult result = editor::run_for_script(m_commands, name, args);
            return result.ok ? script::CommandReply{true, ai::to_json_text(result.value)}
                             : script::CommandReply{false, result.error};
        };
        m_host = script::ScriptHost::create(desc);
        m_state.dotnet_available = m_host != nullptr;
        return m_host != nullptr;
    }

    ai::CommandRegistry& m_commands;
    editor::EditorState& m_state;
    std::unique_ptr<script::ScriptHost> m_host;
    static constexpr usize k_events_a_frame = 256;
    u64 m_events_told = 0;
    bool m_events_missed = false;
    editor::ModsScriptsKey m_mods_loaded; // which opening's mods' scripts are loaded ({}: none)
    bool m_mods_partly = false;           // loading them was broken off: loaded anew next frame, whatever the key
    std::vector<editor::PeopleRoutines::Change> m_changes; // (kept: nothing is allocated a frame)
    std::vector<script::PersonEvent> m_events;
};

int run(const Options& options) {
    // Before anything logs, so the AI can read start-up messages too.
    const LogHistory log_history;
    platform::report_crashes(); // (a fault says where before the program goes)
    // This thread makes the frames: a step ahead of the workers it wakes (rule 9; Windows).
    if (prefer_this_thread()) {
        log_info("editor", "the main thread runs a step ahead of the worker threads");
    }

    platform::WindowDesc window_desc;
    window_desc.title = options.game.empty() ? "Giant Editor" : options.game_name.empty() ? "Giant" : options.game_name;
    window_desc.hidden = options.hidden;
    window_desc.background = options.background;
    // A game: the person's settings as it last kept them, read before the window is made (its mode and
    // size, vsync) and handed to the menus once they are there.
    editor::GameMenus::Settings kept;
    std::string kept_in;
    if (!options.game.empty()) {
        try {
            const std::filesystem::path folder = settings_folder();
            kept_in = !options.player_settings.empty() ? options.player_settings
                      : folder.empty()                  ? std::string()
                      : options.game_name.empty()       ? path_to_utf8(folder / "game_settings.json")
                                                        // (A packaged game's own: not another game's.)
                                                        : path_to_utf8(folder / "games" / path_from_utf8(options.game_name) /
                                                                       "game_settings.json");
        } catch (const std::exception&) {
            // (A folder whose name is not text: the settings last while the program runs.)
        }
        if (!kept_in.empty()) {
            const std::optional<std::string> text = read_text_file(path_from_utf8(kept_in), 65536);
            std::error_code there;
            if (!text && std::filesystem::exists(path_from_utf8(kept_in), there))
                log_warning("game", "the settings in " + kept_in + " could not be read (or are over 64 KB): the defaults stand");
            if (text) {
                std::vector<std::string> problems;
                kept = editor::settings_from_text(*text, problems);
                for (const std::string& problem : problems) log_warning("game", "the settings in " + kept_in + ": " + problem);
                if (!problems.empty()) {
                    // What a person wrote by hand is not lost to the next write: it is set aside.
                    std::error_code ec;
                    std::filesystem::copy_file(path_from_utf8(kept_in), path_from_utf8(kept_in + ".bad"),
                                               std::filesystem::copy_options::overwrite_existing, ec);
                    log_warning("game", ec ? "they could not be set aside as " + kept_in + ".bad" : "they are set aside as " + kept_in + ".bad");
                }
            }
        }
        window_desc.fullscreen = kept.fullscreen;
        if (kept.window_width != 0) {
            window_desc.width = kept.window_width;
            window_desc.height = kept.window_height;
        }
    }
    auto window = platform::Window::create(window_desc);
    if (window == nullptr) {
        return 1;
    }

    rhi::DeviceDesc device_desc;
    device_desc.backend = options.backend;
    device_desc.software_adapter = options.software;
    device_desc.debug_layer = options.debug_layer;
    auto device = rhi::create_device(device_desc);
    if (device == nullptr) {
        return 1;
    }
    if (options.require_validation && !device->validation_enabled()) {
        log_error("editor", "--require-validation: the GPU validation layer is not running");
        return 1;
    }

    rhi::SwapChainDesc sc_desc;
    sc_desc.native_window = window->native().hwnd;
    sc_desc.width = window->pixel_width();
    sc_desc.height = window->pixel_height();
    sc_desc.vsync = options.vsync && kept.vsync; // (--no-vsync is the run's; the setting the person's)
    sc_desc.hdr = render::RenderSettings{}.hdr_output; // (the setting's default: followed each frame)
    auto swap_chain = device->create_swap_chain(sc_desc);
    if (swap_chain == nullptr) {
        return 1;
    }
    auto display_checked = std::chrono::steady_clock::now();

    render::RendererDesc renderer_desc;
    renderer_desc.foliage_instances = options.foliage_instances;
    renderer_desc.pipeline_threads = options.pipeline_threads;
    std::unique_ptr<render::Renderer> renderer;
    std::vector<platform::InputEvent> start_input; // what came in meanwhile and still counts
    {
        // (Its first start on a PC, the driver compiles the shaders: a bar meanwhile, and the window
        // answers. For the editor and an exported game alike.)
        editor::StartScreen start(*window, window_desc.title, !options.game.empty(), !options.hidden);
        renderer_desc.progress = [&start](const rhi::PipelineProgress& p) {
            if (!start.show(p) && p.done < p.total) {
                // Closed meanwhile. What the driver has under way cannot be stopped and takes it up to
                // a minute; nothing is open yet that needs putting away, so the program ends here.
                log_info("editor", "the window was closed as it started");
                flush_console_log();
                platform::end_process_now(0);
            }
            return !start.closed();
        };
        renderer = render::Renderer::create(*device, renderer_desc);
        if (start.closed()) {
            log_info("editor", "the window was closed as it started");
            return 0;
        }
        start_input = start.take_kept_input();
    }
    if (renderer == nullptr) {
        return 1;
    }
    if (!window->poll_events()) {
        log_info("editor", "the window was closed while the editor started");
        return 0;
    }
    log_info("editor", "renderer ready"); // (start-up's steps, so a run that dies in one says which)

    editor::MeshLibrary meshes(renderer.get(), "giant_cache/clusters"); // after the renderer: released first
    editor::EditorState state;
    state.display = swap_chain->display();
    state.vsync_now = sc_desc.vsync;
    try {
        state.program = path_to_utf8(program_file());
        state.managed_folder = path_to_utf8(find_managed_dir());
    } catch (const std::exception&) {
        // (A folder whose name is not text: package_game says the program is not there.)
    }
    state.meshes = &meshes;
    // The asset browser's list of files (looked at on a worker of its own when the Assets panel is open).
    editor::AssetScanner assets(editor::default_asset_types());
    state.assets = &assets;
    // Files dropped on the window from Explorer are copied in on a worker; favourites and tags are read once.
    editor::AssetImporter importer;
    state.importer = &importer;
    editor::UnrealImport unreal(unreal_script());
    state.unreal = &unreal;
    {
        std::error_code cwd_error;
        const std::filesystem::path cwd = std::filesystem::current_path(cwd_error);
        if (!cwd_error) {
            std::string notes_error;
            state.asset_notes = std::make_shared<const editor::AssetNotes>(editor::load_asset_notes(editor::asset_notes_file(cwd), &notes_error));
            if (!notes_error.empty()) log_warning("editor", "asset notes: " + notes_error);
        }
    }
    state.renderer = renderer.get();
    // Cooked material textures are kept beside the working folder's assets
    // between sessions (cooking a 4K map takes seconds; reading it back, not).
    editor::TextureLibrary textures(renderer.get(), "giant_cache/textures"); // after the renderer: released first
    textures.gpu_budget_bytes = editor::TextureLibrary::budget_for(device->adapter().dedicated_video_memory);
    // The asset browser's tile pictures, kept beside the textures' cache (after the device: released first).
    editor::Thumbnails thumbnails(device.get(), "giant_cache/thumbnails");
    state.thumbnails = &thumbnails;
    state.textures = &textures;
    editor::WorldStreaming world_streaming;
    // A giant's cell loads, and stays, as far as she is seen from.
    world_streaming.seen_from = [&meshes](const world::Entity& e) { return editor::character_seen_from(meshes, e); };
    state.world = &world_streaming;
    editor::TerrainMeshes terrain_meshes(renderer.get()); // after the renderer: released first
    editor::RoadMeshes road_meshes(renderer.get());
    editor::RoadScars road_scars; // what stomps leave on roads and trails
    std::vector<Vec3> road_tints; // each surfaced path's colour image's average colour (scratch)
    std::vector<u8> road_tints_known; // beside it: read (or none to read)
    struct RoadTintSeen {
        editor::TextureLibrary::Ref ref = editor::TextureLibrary::k_no_ref;
        editor::TextureLibrary::Ref normal = editor::TextureLibrary::k_no_ref; // (its lean says which part is bare)
        Vec3 tint{1.0f, 1.0f, 1.0f};
        bool known = false;
    };
    std::unordered_map<std::string, RoadTintSeen> road_tints_seen; // by colour image (and how it is worn), as asked for
    road_scars.chunk_mesh = renderer->builtin(render::BuiltinMesh::cube);
    state.road_meshes = &road_meshes;
    state.road_scars = &road_scars;
    editor::RoadWear road_wear; // cracks, patches, potholes, ruts and mud holes along roads and trails
    state.road_wear = &road_wear;
    editor::RoadProps road_props; // the kits rules stand along roads and trails (poles and wires, signs, guard rails)
    state.road_props = &road_props;
    editor::RoadBodies road_bodies; // those near enough to be struck, solid and breakable
    std::vector<editor::RoadBodies::Near> prop_near;
    bool road_props_all = false; // behind a loading screen: every chunk at once
    state.terrain_meshes = &terrain_meshes;
    state.machine_memory = platform::physical_memory();
    editor::TerrainPaintSync terrain_paint; // the tiles' paint, handed to the renderer
    editor::FoliageGroundSync foliage_ground; // the ground (and stomps) GPU foliage grows on
    editor::FoliageMaskSync foliage_mask;     // where its masked layers may grow (areas, erased, water)
    terrain_meshes.skirt_depth = 8.0f; // hides the gaps where the far ground's chunks meet the tiles
    // The ground near the camera pushed up by its layers' relief images (after the ground's
    // meshes, which it draws in place of: released first).
    editor::GroundRelief ground_relief(renderer.get(), terrain_meshes);
    ground_relief.skirt_depth = terrain_meshes.skirt_depth; // and where relief meets a tile without
    state.ground_relief = &ground_relief;
    editor::FarGround far_ground(renderer.get()); // after the renderer: released first
    state.far_ground = &far_ground;
    road_meshes.wanted = [&far_ground](world::CellCoord c) { return far_ground.draws_tile(c); }; // (drawn with its ground)
    editor::ScatterPlacer scatter;
    scatter.meshes = &meshes;
    u64 scatter_crush_runs = 0, scatter_crush_scene = 0; // as the crushed scatter was last for
    state.scatter = &scatter;
    editor::FarScatter far_scatter(renderer.get()); // after the renderer: released first
    state.far_scatter = &far_scatter;
    editor::WeatherState weather;
    world::LightningLimit lightning_limit; // the land's flashes, kept safe to look at
    state.weather = &weather;
    editor::ClockState time_of_day; // the time of day shown (play moves it on)
    state.clock = &time_of_day;
    editor::HitTargets hit_targets; // before the physics, which reads its shapes
    state.hits = &hit_targets;
    editor::PhysicsState physics;
    state.physics = &physics;
    // (Ground dented in play streams out with its cell and comes back dented.)
    world_streaming.ground_can_go = [&physics](const world::Terrain& t, world::CellCoord c, u64 v) {
        return physics.ground_can_go(t, c, v);
    };
    world_streaming.ground_go = [&physics](world::Terrain& t, world::CellCoord c) { physics.ground_go(t, c); };
    world_streaming.ground_back = [&physics](world::Terrain& t, world::CellCoord c) { physics.ground_back(t, c); };
    world_streaming.ground_forget = [&physics](world::CellCoord c) { physics.ground_forget(c); };
    physics.set_hit_targets(&hit_targets);
    editor::MeshCollision mesh_collision(meshes, *renderer, physics.world()); // what meshes collide with
    physics.set_mesh_shapes(&mesh_collision);
    editor::PlayState play(physics);
    state.play = &play;
    editor::AnimationState animation(renderer.get()); // after the renderer: its copies leave first
    state.animation = &animation;
    editor::ClothState cloth(renderer.get()); // likewise
    state.cloth = &cloth;
    editor::RopeState ropes(renderer.get()); // likewise
    state.ropes = &ropes;
    // The ground under a rope's points: the terrain's height (it lies on land, not on floors or bodies).
    const sim::Ropes::Ground rope_ground = [&state](double x, double z) { return state.scene.terrain.height_at(x, z); };
    editor::HairState hair(renderer.get(), &meshes); // likewise: its grooms leave first
    state.hair = &hair;
    editor::PoseBakes pose_bakes(renderer.get(), &meshes); // its meshes leave the renderer before it goes
    state.poses = &pose_bakes;
    editor::SwingState swing(renderer.get(), &meshes);
    state.swing = &swing;
    editor::EffectsState effects; // entities' effects and spawned ones, born as particles
    editor::SceneGround scene_ground; // the land's heights, as the light under it asks for them
    const editor::PhysicsParticleWorld particle_world(physics.world()); // what their particles meet
    state.effects = &effects;
    editor::CutsceneState cutscenes; // the cutscene playing: the view, its entities, its events
    state.cutscenes = &cutscenes;
    // A cutscene rendered to disk (export_cutscene): its frames drawn into an image of the export's
    // size, copied into GPU readback buffers in the frame that drew them and read frames later (no
    // wait for the GPU); the image and buffers made when it starts, let go when its frames are read.
    editor::GpuExportFrames export_image(*device);
    editor::CutsceneExport cutscene_export; // (after the image: one under way is stopped first)
    state.cutscene_export = &cutscene_export;
    state.export_frames = &export_image;
    editor::WeatherLens weather_lens; // rain and frost on the camera's lens
    state.weather_lens = &weather_lens;
    editor::Icicles icicles; // under roofs near the camera, while snow lies and it freezes
    state.icicles = &icicles;
    icicles.make_shapes(renderer.get());
    u64 icicle_scene = 0; // the scene_generation they hang in
    editor::WeatherEffects weather_effects; // rain splashing, a storm's leaves and grit, near the camera
    state.weather_effects = &weather_effects;
    editor::BreakEffects break_effects; // dust, chips and sound of what breaks
    state.break_effects = &break_effects;
    editor::Explosives explosives; // charges planted
    state.explosives = &explosives;
    editor::SmokeState smoke; // what fills rooms after a blast, and dust off what comes down
    state.smoke = &smoke;
    editor::FireState fire;
    state.fire = &fire;
    editor::WaterFalls water_falls; // mist and spray at the foot of every waterfall
    editor::WaterShore water_shore; // the water's level near each place: the banks and beaches wet by it
    double swash_kept = 0.0;        // the sea's swash as the shore map was last asked for it
    u64 shore_scene = 0;            // the scene it is of (EditorState::scene_generation)
    state.water_falls = &water_falls;
    editor::WaterSurf water_surf; // spray where a sea's breakers' lips land
    state.water_surf = &water_surf;
    editor::FishSchools fish; // small fish in the water near the camera
    fish.make_meshes(*renderer);
    editor::WaterRocks water_rocks; // what stands in running water, parting it
    state.water_rocks = &water_rocks;
    editor::NavState nav(renderer.get(), &meshes, &scatter); // after what it reads
    nav.set_loose(&physics.bodies().piece_poses()); // (buildings knocked down while simulating: walked through)
    ropes.set_loose(&physics.bodies().piece_poses()); // (and no rope is kept out of what has come down)
    state.nav = &nav;
    editor::WalkerState walkers(physics, nav); // after both: its characters and searches go first
    editor::LinkClips link_clips;
    state.link_clips = &link_clips;
    state.walkers = &walkers;
    editor::GrowthState growth;
    state.growth = &growth;
    editor::GrowthPulses pulses; // growth pulses on those grown: their glow, swell, sparkles and sound
    state.pulses = &pulses;
    editor::FootfallState footfalls;
    state.footfalls = &footfalls;
    editor::FootprintTrail footprints; // prints too small for the terrain, drawn near the camera
    state.footprints = &footprints;
    footprints.make_texture = [&renderer](const rhi::TextureDesc& desc, std::span<const u8> bytes) { return renderer->add_texture(desc, bytes); };
    footprints.drop_texture = [&renderer](render::TextureId texture) { renderer->remove_texture(texture); };
    footprints.on_player_step = [&physics](const DVec3& at, const Vec3& way, double length, bool left) { // (wet, its print is wet)
        physics.drips().step(at, way, length, left);
    };
    for (u32 k = 0; k < render::k_wet_soles; ++k) { // (at load: nothing made mid-game)
        rhi::TextureDesc print;
        const std::vector<u8> bytes = render::wet_sole_picture(static_cast<render::WetSole>(k), print);
        if (!bytes.empty()) physics.drips().pictures[k] = renderer->add_texture(print, bytes);
    }
    editor::WaterWake water_wake; // water stirred up where the ground is struck
    editor::WaterWake::Worn worn_ground; // (ground that slid, on its way to the terrain: its room kept)
    std::vector<render::WaterLook> looks_now; // the frame's looks with the moving water's own
    looks_now.reserve(render::k_max_water_looks); // (its room at load: nothing new mid-game)
    editor::LakesFilling lakes_filling; // a lake left still rising goes on filling asleep
    editor::RiverBelow river_below; // the river below a hole taking its water runs dry, and fills again
    state.water_wake = &water_wake;
    state.lakes_filling = &lakes_filling;
    state.river_below = &river_below;
    render::WaterSimSurface water_sim_surface; // (its surface read back: kept, room for the biggest from the start)
    water_sim_surface.reserve();
    editor::FollowerState followers;
    state.followers = &followers;
    editor::HandState hands;
    state.hands = &hands;
    editor::KickState kicks;
    state.kicks = &kicks;
    editor::LimbState limbs;
    state.limbs = &limbs;
    editor::RideState rides;
    state.rides = &rides;
    editor::OrderState orders;
    state.orders = &orders;
    editor::connect_orders(state);
    editor::KeyBinds key_binds;
    state.key_binds = &key_binds;
    editor::Translations translations;
    state.translations = &translations;
    editor::CameraRigs camera_rigs; // rigs and shake over the player's view (set_camera_rig)
    state.camera_rigs = &camera_rigs;
    const std::unique_ptr<platform::Gamepad> gamepad = platform::Gamepad::create(); // sticks, buttons as keys, rumble
    state.gamepad = gamepad.get();
    double pad_seconds = 1.0 / 60.0; // the last frame's time (a pad is looked for by it)
    std::vector<platform::InputEvent> pad_events; // a frame's (kept: no allocation a frame)
    struct PadSticks {
        float left_x = 0.0f, left_y = 0.0f, right_x = 0.0f, right_y = 0.0f, left_trigger = 0.0f, right_trigger = 0.0f;
    } pad_now; // the pad's sticks as this frame takes them (at rest while the window is not in front)
    bool window_focused = true;
    bool game_held_before = false; // the game stood still last frame (a menu, photo mode, not playing)
    double shake_felt_in = 0.0; // seconds until a shaken view is next sent to the pad
    editor::PhotoMode photo; // the view flown round a stopped game (set_photo_mode)
    state.photo = &photo;
    editor::LargePhoto large_photo(*device); // a picture larger than the window, while it is taken
    state.large_photo = &large_photo;
    bool large_photo_said = false; // one was under way last frame (its end is said)
    editor::PhotoWriter photo_writer; // its pictures encoded and written off this thread
    state.photo_writer = &photo_writer;
    // (A game: beside the person's settings, a folder theirs to write; the editor: its working folder's.)
    if (!kept_in.empty()) state.photo_folder = path_from_utf8(kept_in).parent_path() / "photos";
    editor::TriggerState triggers; // trigger zones while playing (set_trigger)
    state.triggers = &triggers;
    editor::UseState uses; // use points while playing (set_use)
    editor::CheckpointState checkpoints; // the checkpoint reached while playing (set_checkpoint, respawn)
    state.checkpoints = &checkpoints;
    state.uses = &uses;
    bool pad_last = false; // the player's last input was a gamepad's (the use prompt names its button)
    u64 prompt_words = 0;  // the game's languages and the player's pick when the prompt was last made
    // (Made once: whether something solid stands between the eyes and a use point, its own entity apart.)
    const std::function<bool(const DVec3&, const DVec3&, u64)> use_blocked = [&physics](const DVec3& from, const DVec3& to, u64 entity) {
        const DVec3 d = to - from;
        const double length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const double reach = length - 0.25; // (what the point sits on does not hide it)
        if (!(reach > 0.0)) return false;
        const Vec3 way{static_cast<float>(d.x / length), static_cast<float>(d.y / length), static_cast<float>(d.z / length)};
        sim::PhysicsWorld::RayFilter filter;
        const editor::PhysicsState* p = &physics;
        const u64* own = &entity;
        // (Two pointers: std::function keeps that in place, so a cast allocates nothing. Characters let through:
        // the eyes are in the player's.)
        filter.accept = [p, own](sim::BodyId id, u64) {
            return !p->world().is_character_body(id) && (*own == 0 || p->entity_of(id) != *own);
        };
        // (Of a broken building of several placements, by the piece met: the cupboard's own hide it as little
        // as when it stood by itself, the wall it is behind does.)
        double gone = 0.0;
        for (int through = 0; through < 8 && gone < reach; ++through) {
            const DVec3 at{from.x + d.x / length * gone, from.y + d.y / length * gone, from.z + d.z / length * gone};
            const auto hit = physics.world().raycast(at, way, reach - gone, filter);
            if (!hit) return false;
            if (entity == 0 || physics.bodies().owner_of(hit->body, hit->part).entity != entity) return true;
            gone += static_cast<double>(hit->distance) + 0.05;
        }
        return false;
    };
    animation.grown = &growth.poses();
    // One grown walks at its size, and moves as slowly as its size asks.
    walkers.size_of = [&growth](world::EntityId id) { return growth.size(id); };
    animation.tempo_of = [&growth](world::EntityId id) {
        return growth.growing().empty() ? 1.0f : editor::WalkerState::tempo(growth.size(id));
    };
    editor::PeopleTravel travel; // where the people are while the world runs, and their trips
    state.travel = &travel;
    editor::PeopleRoutines routines; // who is sent where as the day goes on
    state.routines = &routines;
    editor::PeopleSenses senses; // what the people hear, and how alarmed each is
    state.senses = &senses;
    editor::PeopleState people; // the people near the camera, as entities
    people.travel = &travel;
    people.walkers = &walkers;
    people.routines = &routines; // (what each does shows as its look's clip for it)
    people.animation = &animation;
    people.meshes = &meshes;
    state.people = &people;
    editor::PeopleFigures figures; // those farther off, drawn as baked poses
    figures.travel = &travel;
    figures.routines = &routines;
    figures.bodies = &people;
    figures.poses = &pose_bakes;
    figures.meshes = &meshes;
    state.figures = &figures;
    editor::connect_walkers(state);
    editor::RagdollState ragdolls(physics, animation, &walkers); // after them: its ragdolls leave the physics first
    state.ragdolls = &ragdolls;
    // The cells something live is in now (live_cells.h; kept to reuse its storage).
    std::unordered_set<world::CellCoord, world::CellCoordHash> live_cells_now;
    std::vector<editor::LivePlace> live_places;
    people.ragdolls = &ragdolls;
    editor::connect_ragdolls(state);
    editor::connect_growth(state);
    editor::connect_followers(state); // after the walkers', the ragdolls' and the growth's
    // Where a camera key's look_at entity is drawn: the renderer's order (drawn_pose.h; the cutscene's
    // own tracks stand in its place), skinned characters aimed at their middle. Taken away before
    // these go (scripts' OnStop, which runs after, may play a cutscene).
    cutscenes.drawn_poses = {&growth.poses(), nullptr, &physics.poses(), &ragdolls.poses(), &walkers.poses(), &swing.poses()};
    cutscenes.meshes = &meshes;
    struct LooksGone {
        editor::CutsceneState& cutscenes;
        ~LooksGone() {
            cutscenes.drawn_poses = {};
            cutscenes.meshes = nullptr;
        }
    } looks_gone{cutscenes};
    editor::Profiler profiler; // frames kept whole, hitches caught (Debug > Profiler, get_profiler)
    state.profiler = &profiler;
    editor::AudioState audio("giant_cache/lipsync"); // the speakers when shown (hidden runs: tests, gates, stay silent)
    editor::WaterHearing water_hearing; // the water heard round the camera, a few ways a frame
    editor::WeatherShelter weather_shelter; // how much cover the listener is under (the rain, wind and thunder heard by it)
    float weather_cover = 0.0f; // (the last frame's: how much of a roof the camera is under)
    if (!options.hidden) audio.open_device();
    state.audio = &audio;
    if (options.muted) state.layout.mute_for_run();
    audio.mixer().muted.store(state.layout.muted(), std::memory_order_relaxed); // (before the first frame; again each frame)
    editor::GameSaves saves; // beside the open world; its job waited for before what it reads goes
    state.saves = &saves;
    editor::connect_blows(state); // shots and blasts reach the swings and the cloth
    editor::connect_sounds(state); // after connect_blows: hits knock and are heard
    editor::connect_senses(state); // after both: the people hear them too
    editor::connect_event_effects(state); // after both: hits and splashes throw up particles too
    state.window = window.get();
    state.device = device.get();
    state.log = &log_history;
    state.probe_voxels = [&renderer](const DVec3& p) { return renderer->probe_voxels(p); };
    ai::CommandRegistry commands;
    editor::register_editor_commands(commands, state);
    log_info("editor", "commands ready");

    std::unique_ptr<platform::LineReader> mcp_reader;
    std::unique_ptr<platform::LineWriter> mcp_writer;
    // However the program leaves from here on, the replies made are written first (the answer to
    // quit among them): a writer destroyed with some waiting drops them.
    struct LastReplies {
        const std::unique_ptr<platform::LineWriter>& writer;
        ~LastReplies() {
            if (writer != nullptr) editor::write_last_replies(*writer);
        }
    } last_replies{mcp_writer};
    std::unique_ptr<ai::McpServer> mcp_server;
    if (options.mcp) {
#if defined(_WIN32)
        // Messages end in \n only. The replies are raw writes (platform::LineWriter), which
        // text mode does not touch; this keeps anything else that strays onto stdout from
        // gaining a \r.
        _setmode(_fileno(stdout), _O_BINARY);
#else
        // A client that closes its end must not kill the editor mid-write;
        // the failed write is noticed below and the editor closes cleanly.
        std::signal(SIGPIPE, SIG_IGN);
#endif
        mcp_reader = platform::LineReader::from_stdin();
        mcp_writer = platform::LineWriter::to_stdout();
        mcp_server = std::make_unique<ai::McpServer>(
            commands, ai::McpServerInfo{"giant-editor", "0.1.0", editor::mcp_instructions()});
        log_info("editor", "MCP server listening on stdin/stdout");
    }
    // Hidden runs (tests, CI) keep the panel layout in memory only.
    auto ui = editor::ImGuiLayer::create(*window, *device,
                                         options.hidden || !options.game.empty() ? nullptr : "giant_editor_layout.ini"); // (a game has no panels to lay out)
    if (ui == nullptr) {
        return 1;
    }
    JobSystem glyph_jobs{2, JobSystem::Pace::deferred}; // (the game UI's letters beyond Latin)
    editor::GameUi game_ui(device.get(), &glyph_jobs); // the game's own UI: its font made and uploaded now, once
    state.game_ui = &game_ui;
    editor::GameMenus menus(state); // the pause, saves and settings menus, on the game UI
    // (Made once: asked before each bound key's command, see key_binds.handle_input below.)
    const std::function<bool()> keys_may_run = [&play, &menus, &photo, &large_photo, &state] { return play.playing() && !menus.paused() && !photo.on() && !large_photo.taking() && !state.pause.holds(); };
    state.menus = &menus;
    if (!options.game.empty()) {
        menus.set_settings(kept);
        menus.keep_in(kept_in);
    }
    {
        // What this PC has: the graphics level is picked for it (on Auto, once for each PC: a game's file keeps the pick).
        render::Hardware hardware;
        const rhi::AdapterInfo& adapter = device->adapter();
        hardware.gpu = adapter.name;
        hardware.gpu_vendor = adapter.vendor_id;
        hardware.video_memory = adapter.dedicated_video_memory;
        hardware.software = adapter.software;
        hardware.mesh_shaders = adapter.mesh_shaders;
        hardware.system_memory = state.machine_memory;
        hardware.cpu_threads = std::thread::hardware_concurrency();
        const platform::Window::ScreenMode screen = window->screen_mode();
        hardware.screen_width = screen.width;
        hardware.screen_height = screen.height;
        hardware.refresh_hz = screen.refresh_hz;
        menus.detect_graphics(hardware);
    }
    u32 screen_hz = menus.hardware().refresh_hz;
    bool on_battery = platform::on_battery();
    u32 frames_since_pc_seen = 0;
    play.escape_stops = false; // Esc in play opens the pause menu (its Quit stops play)
    std::vector<rhi::UiDrawList> ui_lists; // the game's UI, then the panels
    // Before the scripts: their OnStop may run commands (a raycast reads it).
    editor::SceneFrame scene_frame; // reused every frame
    scene_frame.cutscene = &cutscenes.poses();
    scene_frame.mask_bits = &foliage_mask.bits(); // (the bits its tiles are made with)
    scene_frame.textures = &textures;
    scene_frame.roads = &road_meshes;
    scene_frame.road_scars = &road_scars;
    scene_frame.road_wear = &road_wear;
    scene_frame.road_props = &road_props;
    editor::RoadWireMeshes road_wire_meshes(renderer.get());
    scene_frame.wire_meshes = &road_wire_meshes;
    physics.has_cut_meshes = [&meshes](std::string_view path) -> std::optional<bool> {
        const giant::editor::MeshLibrary::Mesh* const mesh = meshes.find(path);
        return mesh != nullptr ? std::optional<bool>(mesh->chop != nullptr) : std::nullopt;
    };
    physics.break_height = [&meshes](std::string_view path) -> std::optional<float> {
        const giant::editor::MeshLibrary::Mesh* const mesh = meshes.find(path);
        if (mesh == nullptr) return std::nullopt;
        return mesh->chop != nullptr ? mesh->chop->break_at : 0.0f;
    };
    physics.before_flush = [&state] { editor::follow_made_meshes(state); };
    physics.take_frame_changes = [&scene_frame] { return scene_frame.take_for_followers(); };
    editor::register_animation_cards(commands, state);
    editor::EditorPanels panels(commands, state, log_history);
    // After the registry, so scripts' OnStop can still run commands.
    ScriptRunner scripts(commands, state);
    // The chat with Claude: its C# side starts with the first message.
    // (Claude asks before it changes anything, until the person says otherwise in the Chat panel; where
    // there is no window no one could answer, and whoever drives the editor has every command anyway.)
    // (A game draws no window of the editor's to ask in: as with none at all.)
    const bool nobody_to_ask = options.hidden || !options.game.empty();
    state.chat_gate.asks = !nobody_to_ask || options.chat_asks;
    editor::ChatBridge chat(commands, state.chat_gate, [&scripts] { return scripts.host(); }, find_managed_dir());
    state.chat = &chat;
    // (Gone from the state before it is destroyed: scripts' OnStop, which runs after, may ask for it.)
    struct ChatGone {
        editor::EditorState& state;
        ~ChatGone() { state.chat = nullptr; }
    } chat_gone{state};
    state.scripts_to_load = options.scripts;
    state.scripts_consent = options.allow_scripts_by_command ? editor::ScriptsConsent::by_command
                            : nobody_to_ask                  ? editor::ScriptsConsent::none
                                                             : editor::ScriptsConsent::ask;
    if (!options.scripts.empty()) {
        // (The person's own choice, on the command line: theirs to load again without being asked.)
        if (std::string key = editor::script_file_key(path_from_utf8(options.scripts)); !key.empty()) {
            state.scripts_allowed.push_back(std::move(key));
        }
    }
    state.mods_scripts_consent = options.allow_mods_scripts_by_command ? editor::ScriptsConsent::by_command
                                 : nobody_to_ask                           ? editor::ScriptsConsent::none
                                                                           : editor::ScriptsConsent::ask;
    if (const std::filesystem::path settings = settings_folder(); !settings.empty()) {
        try {
            state.mods_scripts_allowed_file = path_to_utf8(settings / "mods_scripts_allowed.json");
        } catch (const std::exception&) {
            // (A folder whose name is not text: no mod's scripts can be allowed.)
        }
    }
    editor::TerrainBrushTool terrain_brush;
    editor::ScatterBrushTool scatter_brush;
    editor::PathDrawTool path_draw;
    // Records the scene and the panels into `target` (an sRGB image).
    // Where the main thread's time goes each frame (get_engine_info's
    // phases_since): mark(p) gives p the time since the last mark.
    using clock = std::chrono::steady_clock;
    // A screenshot (taken by a command) is the command's time.
    editor::FramePhaseMs phase_ms{};
    rhi::DeviceCounts device_mark = device->counts(); // the device's totals when the last frame was timed
    float frame_wait_ms = 0.0f;      // the frame being timed: its waits for the GPU (end_frame's, begin_frame's)
    float frame_release_ms = 0.0f;   // and its freeing
    auto phase_mark = clock::now();
    bool in_screenshot = false;
    const auto mark = [&](editor::FramePhase phase) {
        const auto now = clock::now();
        const editor::FramePhase to = in_screenshot ? editor::FramePhase::mcp : phase;
        phase_ms[static_cast<usize>(to)] += std::chrono::duration<float, std::milli>(now - phase_mark).count();
        phase_mark = now;
    };
    std::vector<sim::DustPuff> dust_near;
    std::vector<render::DustPuff> dust_frame;
    std::vector<render::Occluder> occluder_frame;
    std::vector<render::Decal> wet_decals; // the marks blows left, and what went in the water, wet a while
    std::vector<render::LocalLight> frame_lights; // the scene's lamps and the effects' lights
    std::vector<render::SeaSurface> frame_seas;       // the seas where the tide has them
    std::vector<render::Reflector> frame_reflectors; // the scene's mirrors and the lakes' surfaces
    std::vector<render::WaterObstacle> frame_obstacles; // what stands in the water, near the camera
    frame_lights.reserve(render::k_max_lights + editor::EffectsState::k_max_effect_lights + editor::GrowthPulses::k_max_pulsing);
    float render_seconds = 1.0f / 60.0f; // since the last frame (auto exposure eases over it)
    float particle_seconds = 0.0f;       // the game's since the last frame (particles move by it)
    editor::ViewJump view_jump;          // the world coming in round a view that jumped
    editor::WaterMeshes water_meshes;    // the scene's lakes, rivers and sea, drawn
    double water_seconds = 0.0;          // the waves' clock (the game's time)
    editor::GiantWaves giant_waves;      // those of the sea, where they are now
    std::vector<render::GiantWave> frame_giants;
    std::vector<world::WaterObstacle> tidal_obstacles;
    editor::Tides tides;                 // how the sea stands by the scene's clock
    world::SwellTrack swell_track;       // the sea's swell following the wind
    world::Chop sea_chop;                // the wind's shorter waves over it (made only while a sea with waves shows)
    world::WakeField wakes;              // the waves of what moves in the water (made on chop_jobs too, only while there are any)
    JobSystem chop_jobs{2};              // (made beside the frame's own work: begun when the waves' clock moves, waited for when the frame is recorded; and the cells of live water an edit wakes)
    water_wake.set_jobs(&chop_jobs);
    bool chop_begun = false;
    u64 wake_starts = 0;                 // WaterMovers::starts() they were made in
    static_assert(render::k_water_wake_fields == world::k_wake_fields && render::k_water_wake_size == world::k_wake_size);
    // Ripples for water that is no wind sea: made once (the renderer copies them the first frame it draws water).
    const std::array<world::ChopField, world::k_ripple_fields> water_ripples = world::chop_ripples();
    static_assert(render::k_water_ripple_fields == world::k_ripple_fields);
    static_assert(render::k_water_chop_cascades == world::k_chop_cascades && render::k_water_chop_size == world::k_chop_size);
    static_assert(render::k_swell_waves == world::k_swell_waves);
    // `scene_target`: where the scene is drawn (none: not drawn this frame, an export's frame that
    // waits); `ui_target`: where the panels are (the window). Another than the scene's (an export's
    // frame) is cleared first: the panels over nothing, the scene in the export's image alone.
    std::vector<rhi::UiVertex> large_ui_vertices; // (scaled_ui's)
    std::vector<rhi::UiDrawCommand> large_ui_commands;
    // A picture larger than the window is of one moment: given up when what it shows is another's.
    const auto still_of_it = [&] {
        if (!large_photo.taking()) return;
        if (const char* gone = editor::photo_subject_gone(state, large_photo.job())) large_photo.cancel(gone);
    };
    const auto record_frame = [&](rhi::CommandList& cmd, rhi::TextureHandle scene_target, rhi::TextureHandle ui_target) {
        mark(editor::FramePhase::other);
        // (A picture larger than the window being taken: from where it was asked for, all that comes in
        // round the view too, whatever moves the camera since.)
        const bool for_large = large_photo.taking() && scene_target == large_photo.target();
        const editor::CameraHeld camera_held(state.camera, for_large ? &large_photo.job().camera : nullptr);
        // The people's trips moved on by the time simulated (stopped: everyone back where the scene has them).
        const editor::PeopleTravel::Clock travel_clock = editor::PeopleTravel::clock_of(physics);
        travel.update(state.scene, travel_clock.run, travel_clock.seconds);
        mark(editor::FramePhase::travel);
        // The one followed keeps the camera by it, where it is this frame (follow_person; play ends it).
        // (Not in a larger picture: it keeps the view it was asked from.)
        if (!for_large) editor::follow_person_camera(state);
        // What the people hear of the noises made (a share of the people a frame while any spreads),
        // and who sees the player (at the camera: its eyes while playing).
        // (A screenshot's frame does not look or listen again.)
        if (play.playing()) {
            senses.player = play.eyes(); // (not a third-person camera behind it)
        } else {
            senses.player.reset();
        }
        if (!in_screenshot) senses.update(state.scene, travel);
        mark(editor::FramePhase::senses);
        // Those whose routines say so set off (a share of the people a frame), by the time of day shown.
        routines.update(state.scene, travel, time_of_day.shown().hours, &senses);
        mark(editor::FramePhase::routines);
        // The people near the camera get their entities (a few a frame) before the scene is drawn.
        // (Seen through the export's image while it takes frames: its shape, not the window's.)
        const bool export_view = cutscene_export.taking_frames();
        const u32 view_width = export_view ? cutscene_export.job().width : window->pixel_width();
        const u32 view_height = export_view ? cutscene_export.job().height : window->pixel_height();
        people.view = editor::PeopleState::view_of(
            state.camera.yaw_degrees, state.camera.pitch_degrees, state.camera.vertical_fov_degrees,
            view_height > 0 ? static_cast<float>(view_width) / static_cast<float>(view_height) : 1.0f);
        people.update(state.scene, state.camera.position,
                      world_streaming.active(state.scene_generation) ? &world_streaming : nullptr);
        // Those farther off are figures (a share of the people a frame), drawn with the poses baked
        // (those done since are handed to the renderer first, a few meshes a frame).
        pose_bakes.update();
        figures.hold = people.hold;
        figures.update(state.scene, state.camera.position);
        mark(editor::FramePhase::people);
        // The world coming in as fast as the machine can, not a few of each a frame: behind a
        // game's loading screen (nothing is played), round a view that jumped (view_jump.h), and
        // while an export's frame waits for the world or settles (no one watches those frames).
        const bool loading =
            (state.menus != nullptr && state.menus->loading().on) || view_jump.on() || cutscene_export.settled_last_frame() || large_photo.taking();
        {
            const u32 most = loading ? editor::TerrainMeshes::k_loading_per_frame : editor::TerrainMeshes::k_per_frame;
            terrain_meshes.set_budgets(loading, most);
            const float start_ms = loading ? editor::TerrainMeshes::k_loading_start_ms
                                           : editor::TerrainMeshes::start_ms_for(1000.0f * render_seconds);
            terrain_meshes.start_ms_per_frame = start_ms;
            // (The far ground's keep their own counts; behind the loading screen, which waits
            // for them too, their uploads are not held to play's time.)
            for (u32 level = 1; level <= 2; ++level) {
                editor::TerrainMeshes& far_meshes = far_ground.meshes(level);
                far_meshes.upload_ms_per_frame = loading ? editor::TerrainMeshes::k_loading_upload_ms : editor::TerrainMeshes::k_upload_ms;
                far_meshes.start_ms_per_frame = start_ms;
            }
            terrain_meshes.more_workers = loading ? editor::MoreWorkers::for_loading() : 0u;
            terrain_paint.send_bytes = loading ? editor::TerrainPaintSync::k_loading_send_bytes : editor::TerrainPaintSync::k_send_bytes;
            ground_relief.builds = loading ? 4u : 1u; // (its four workers: a build is most of a second of one)
            road_meshes.set_budgets(loading);
            road_wear.set_budgets(loading);
            road_props_all = loading;
        }
        terrain_meshes.set_camera(state.camera.position); // (far tiles coarser: TerrainMeshes::coarse_far)
        terrain_meshes.update(state.scene.terrain);
        road_meshes.update(state.scene.terrain, state.scene.recipe, terrain_meshes.last_changes(), state.camera.position);
        ground_relief.update(state.scene.terrain, state.camera.position);
        {
            // The terrain's parts, within its phase (a screenshot's frame is the command's).
            const auto paint_began = clock::now();
            terrain_paint.update(state.scene.terrain, state.scene.recipe, *renderer);
            state.ground_trash->free_some(); // (dropped undo steps' ground: a share a frame)
            if (!in_screenshot) {
                const editor::TerrainMeshes::PartsMs& parts = terrain_meshes.last_parts_ms();
                const auto part = [&](editor::TerrainPart p) -> float& {
                    return phase_ms[editor::k_frame_terrain_parts + static_cast<usize>(p)];
                };
                part(editor::TerrainPart::changes) += parts.changes;
                part(editor::TerrainPart::uploads) += parts.uploads;
                part(editor::TerrainPart::swaps) += parts.swaps;
                part(editor::TerrainPart::starts) += parts.starts;
                part(editor::TerrainPart::paint) += std::chrono::duration<float, std::milli>(clock::now() - paint_began).count();
            }
        }
        mark(editor::FramePhase::terrain);
        far_ground.update(state.camera.position, world_streaming, state.scene_generation, terrain_meshes,
                          state.scene.terrain);
        mark(editor::FramePhase::far_ground);
        scatter.camera = state.camera.position;
        {
            // (So are the plants.)
            scatter.cells_in_flight = loading ? editor::ScatterPlacer::k_loading_cells_in_flight : editor::ScatterPlacer::k_cells_in_flight;
            scatter.more_workers = loading ? editor::MoreWorkers::for_loading() : 0u;
            scatter.instances_per_frame =
                loading ? editor::ScatterPlacer::k_loading_instances_per_frame : editor::ScatterPlacer::k_instances_per_frame;
        }
        scatter.update(state.scene, terrain_meshes.last_changes());
        {
            // Past the placer's radius a cell's placements are one canopy (behind a loading screen: all at once).
            far_scatter.groups_per_frame = loading ? editor::FarScatter::k_loading_groups_per_frame : editor::FarScatter::k_groups_per_frame;
            far_scatter.groups_in_flight = loading ? editor::FarScatter::k_loading_groups_in_flight : editor::FarScatter::k_groups_in_flight;
            far_scatter.tiles_per_frame = loading ? editor::FarScatter::k_loading_tiles_per_frame : editor::FarScatter::k_tiles_per_frame;
            far_scatter.can_show = state.render_settings.voxel_world && state.render_settings.voxel_far_field;
            far_scatter.update(state.scene, scatter, &far_ground, state.camera.position, &meshes, &textures);
        }
        physics.refresh_forest(state.scene, scatter); // fallen trees of cells placed again, drawn lying this frame
        mark(editor::FramePhase::scatter);
        // Characters' animation files as the scene lists them (a loaded scene, an undo: its
        // stamp compared, nothing more, when nothing changed), then edits since the animation last
        // looked (commands, panels): followed first, so no cell is built with a copy its entity
        // should no longer draw.
        if (!play.playing()) meshes.poll(); // (what is read in the background, handed over a little a frame: never in play)
        meshes.follow_animations(state.scene);
        editor::follow_made_meshes(state); // (before whoever asks how large a changed thing is: who finds the way, the wind)
        animation.follow_now(state.scene, meshes, state.scene.untaken_changes());
        cloth.follow(state.scene, state.scene.untaken_changes());
        ropes.follow(state.scene, state.scene.untaken_changes());
        hair.follow(state.scene, state.scene.untaken_changes());
        swing.follow(state.scene, state.scene.untaken_changes());
        effects.follow(state.scene, state.scene.untaken_changes());
        cutscenes.follow(state.scene); // (another scene: stopped before its entities are drawn)
        nav.follow(state.scene, state.scene.untaken_changes());
        // Drawn with other meshes now: their cells rebuilt.
        std::vector<world::EntityId> redraw = animation.take_redraw();
        const std::vector<world::EntityId> cloth_redraw = cloth.take_redraw();
        redraw.insert(redraw.end(), cloth_redraw.begin(), cloth_redraw.end());
        const std::vector<world::EntityId> rope_redraw = ropes.take_redraw();
        redraw.insert(redraw.end(), rope_redraw.begin(), rope_redraw.end());
        const std::vector<world::EntityId> walker_redraw = walkers.take_redraw();
        redraw.insert(redraw.end(), walker_redraw.begin(), walker_redraw.end());
        const std::vector<world::EntityId> ragdoll_redraw = ragdolls.take_redraw();
        redraw.insert(redraw.end(), ragdoll_redraw.begin(), ragdoll_redraw.end());
        const std::vector<world::EntityId> glow_redraw = pulses.take_redraw(); // (able to glow from now, or no longer)
        redraw.insert(redraw.end(), glow_redraw.begin(), glow_redraw.end());
        scene_frame.glow_wanted = &pulses.glowing();
        // Only drawn elsewhere: moved in place where they can be.
        std::vector<world::EntityId> moved = physics.take_redraw();
        const std::vector<world::EntityId> swung = swing.take_moved();
        moved.insert(moved.end(), swung.begin(), swung.end());
        const std::vector<world::EntityId> walked_ids = walkers.take_moved();
        moved.insert(moved.end(), walked_ids.begin(), walked_ids.end());
        const std::vector<world::EntityId> fallen_ids = ragdolls.take_moved();
        moved.insert(moved.end(), fallen_ids.begin(), fallen_ids.end());
        moved.insert(moved.end(), cutscenes.moved().begin(), cutscenes.moved().end());
        redraw.insert(redraw.end(), cutscenes.redraw().begin(), cutscenes.redraw().end());
        if (cutscenes.redraw_all()) { // (more cutscenes played between two frames than it notes)
            for (auto& placed : scene_frame.grid) placed.second.dirty = true;
        }
        cutscenes.clear_moved();
        // Those grown: where the others put them (a cutscene's track first), at their size.
        growth.place(state.scene, {&cutscenes.poses(), &physics.poses(), &walkers.poses(), &swing.poses()}, &ragdolls.poses());
        // The cutscene's camera aimed again now that everything that poses an entity has (growth just
        // now; walkers, ragdolls and swing since it was posed): a key looking at one faces it in this
        // very frame, the exported one too.
        if (cutscenes.drives_camera()) {
            cutscenes.aim(state.scene);
            if (!for_large) cutscenes.apply_camera(state.camera);
        }
        // Photo mode: this frame is drawn from its view; the game's camera is the player's again after.
        const editor::PhotoMode& shown_photo = for_large ? large_photo.job().mode : photo;
        const editor::PhotoView photo_view(shown_photo, state.camera);
        const std::vector<world::EntityId> grown_ids = growth.take_moved();
        moved.insert(moved.end(), grown_ids.begin(), grown_ids.end());
        const std::vector<world::CellCoord> tree_redraw = physics.take_tree_redraw();
        textures.update(); // cooked since last frame: uploaded, a budget's worth
        fish.take_from(scene_frame); // (the last frame's)
        scene_frame.ropes = &ropes.meshes();
        editor::scene_frame(state.scene, *renderer, meshes, scene_frame, &terrain_meshes, &far_ground, &scatter,
                            &physics.poses(), redraw, &physics.piece_poses(), &physics.fallen_trees(), tree_redraw,
                            &animation.copies(), &cloth.meshes(), moved, &swing.poses(), &walkers.poses(),
                            &physics.moving(), &ragdolls.poses(), &animation.part_copies(), &icicles.draws(&figures.draws()),
                            &growth.poses(), &growth.changing(), &physics.chopped_trees());
        mark(editor::FramePhase::scene);
        render::FrameInput input;
        input.view = editor::to_view(state.camera);
        input.view.orientation = shown_photo.tilted(input.view.orientation); // (photo mode's tilt: the picture's alone)
        // The sun (or at night the moon) where the clock puts it.
        const editor::ClockLight lit = editor::clock_light(state.scene.lighting, time_of_day.shown());
        // Lamps lit only at night, by the clock's sun (or the scene's, where no clock runs) and the cloud over it.
        const world::Clock& hour = time_of_day.shown();
        const float sun_degrees =
            hour.on ? static_cast<float>(std::asin(std::clamp(static_cast<double>(world::sky_bodies(hour).sun.y), -1.0, 1.0)) * 57.29577951308232)
                     : state.scene.lighting.sun_elevation_degrees;
        const float cover = weather.shown() ? weather.shown()->cloud_cover : 0.0f;
        const std::span<const render::LocalLight> scene_lights = editor::lit_at_night(scene_frame, std::max(editor::darkness_out(sun_degrees, cover), lit.eclipse.dark),
                                                                                          effects.clock());
        input.lighting = editor::weather_lighting(lit.lighting, weather.shown(), lit.daylight,
            editor::snow_in_view(weather.ground().snow_cover, weather_cover, state.render_settings.wet_surfaces),
            weather.shown() ? static_cast<float>(input.view.position.y) - weather.shown()->ground_level : 0.0f,
            lit.stars_out);
        input.lighting.background = input.lighting.background * lit.eclipse.sky;
        input.lighting.gloom *= 1.0f - lit.eclipse.dark; // (a day's: none in the dark)
        input.sky = editor::weather_sky(lit.sky_lighting, weather.shown(), weather.cloud_offset(), weather.ground(),
                                        weather.time());
        editor::weather_sky_zones(input.sky, weather, input.view.position);
        const float lightning = editor::weather_storms(
            input.sky, weather.shown(), weather.storm_offset(), input.view.position, weather.time(),
            [&state](double x, double z) {
                if (state.scene.terrain.empty()) return std::numeric_limits<double>::quiet_NaN();
                return state.scene.terrain.height_at(x, z).value_or(std::numeric_limits<double>::quiet_NaN());
            },
            // (Every flash, in the clouds, the bolt's and the land's: at most two strikes shown a
            // second, whatever the storms do.)
            &lightning_limit, static_cast<double>(render_seconds));
        const float flash = lightning;
        state.bolt_top = input.sky.bolt_top;
        state.bolt_foot = input.sky.bolt_foot;
        state.bolt_light = input.sky.bolt_light;
        if (state.render_settings.lightning && state.render_settings.clouds) {
            input.lighting.flash = flash * editor::k_lightning_land;
        }
        editor::clock_sky(input.sky, time_of_day.shown(), lit);
        const world::Season season = world::season_of(time_of_day.shown());
        input.season_turned = season.turned;
        input.season_withered = season.withered;
        input.season_fallen = season.fallen;
        input.lens_wet = weather_lens.wet();
        input.lens_frost = weather_lens.frost();
        input.lens_seconds = weather_lens.clock();
        input.lens_run_seconds = weather_lens.run_clock();
        if (!state.scene.terrain.empty()) {
            // (Past the ground's edge, from high up: land of the ground's own colour, not a step to grey.)
            input.sky.ground_color = state.scene.terrain.material.base_color;
        }
        input.settings = state.render_settings;
        // The look of the places the view stands in (look zones), over the view's own settings.
        state.look_now = world::look_at(state.scene.look_zones, input.view.position, &state.look_zones_in);
        if (state.look_zones_in > 0) {
            editor::lay_zone_look(input.settings, state.look_now);
            input.lighting.exposure *= editor::zone_exposure(state.look_now);
        }
        // A cutscene's shot with a focus of its own: its depth of field for as long as it drives the
        // view (an exported frame too), the view's settings untouched.
        // (Flown away from, held: the shot's focus is no longer the view's.)
        state.shot_focus = cutscenes.drives_camera() ? cutscenes.camera_pose().focus : 0.0f;
        if (state.shot_focus > 0.0f) editor::lay_shot_focus(input.settings, cutscenes.camera_pose());
        // Photo mode's own depth of field, as a shot's.
        if (shown_photo.on() && shown_photo.shot().focus > 0.0f) {
            world::CameraPose focused;
            focused.focus = shown_photo.shot().focus;
            focused.focus_blur = shown_photo.shot().focus_blur;
            editor::lay_shot_focus(input.settings, focused);
        }
        if (cutscene_export.taking_frames()) input.settings.supersampling = cutscene_export.job().supersampling; // (export_cutscene's)
        // The player's colour-blind filter: over the game as it is played, not over the editor's own
        // view, a photo taken or a cutscene's exported frames (pictures others will look at).
        if ((state.game_mode || play.playing()) && !state.picture_only && !for_large && !cutscene_export.taking_frames())
            editor::GameMenus::lay_colour_filter(input.settings, menus.settings());
        // The player's graphics level (Auto: picked for this PC as the program started): a game's frames
        // and its photos; in the editor's play only a level picked by hand; never an exported cutscene's.
        menus.lay_graphics_now(input.settings, play.playing(), cutscene_export.taking_frames());
        input.display_peak_nits = state.display.peak_nits;
        // (The far field begins where the far scatter's tiles do, if nearer: they have no mesh to show before it.)
        input.settings.far_field_distance =
            static_cast<float>(std::min(static_cast<double>(input.settings.far_field_distance), far_scatter.far_field_limit()));
        // (And the voxel world, the far land and its light: built with far more of each frame, so
        // play does not begin with it still filling in.)
        if (loading)
            input.settings.voxel_ms_per_frame = std::max(input.settings.voxel_ms_per_frame, editor::GameMenus::k_loading_voxel_ms);
        // (Nothing for a scene without water; once it has some, room for all of them, seen or not.)
        if (!state.scene.water.empty()) fish.add_to(scene_frame, state.render_settings.water);
        input.instances = scene_frame.instances;
        input.cells = scene_frame.cells;
        input.materials = scene_frame.materials;
        input.skin_looks = scene_frame.skin_looks;
        // (Faces crease by the pose their entities hold now.)
        editor::pose_faces(scene_frame, state.scene, [&animation](world::EntityId id, const editor::FaceWrinkles& face) {
            editor::FacePose pose;
            const editor::AnimationState::Animated* a = animation.find(id);
            if (a != nullptr && a->drawn && a->skinned != nullptr && a->skinned->wrinkles.get() == &face) {
                pose.weights = &a->morphs;
                pose.scale = editor::face_wrinkle_scale(a->pixels);
            }
            return pose;
        });
        input.skin_wrinkles = scene_frame.skin_wrinkles;
        input.eye_looks = scene_frame.eye_looks;
        input.hair_card_looks = scene_frame.hair_card_looks;
        // (Where a layer's patches meet, its height image is read between the relief's own low and high.)
        ground_relief.height_ranges(state.scene.terrain.material.layers, scene_frame.terrain_layers);
        input.terrain_layers = scene_frame.terrain_layers;
        input.plain_ground = scene_frame.plain_ground;
        {
            // GPU foliage (dense scatter layers): its ground about the camera, and what stomps did there.
            double reach = 0.0;
            if (input.settings.foliage) {
                for (const render::FoliageKind& f : scene_frame.foliage) reach = std::max(reach, static_cast<double>(f.reach));
                reach = std::min(reach * std::clamp(static_cast<double>(input.settings.foliage_distance), 0.25, 2.0),
                                 static_cast<double>(render::k_max_foliage_reach));
            }
            // (And the sea's bed: with a sea that swells, the ground's heights out to the bed's reach, for the
            // swell's shoaling. The masks keep to the foliage's own reach.)
            double ground_reach = reach;
            if (input.settings.water && (input.settings.water_shoaling || input.settings.water_breakers)) {
                for (const world::Water& w : state.scene.water) {
                    if (w.kind == world::WaterKind::sea && w.visible && world::swell_scale(w) > 0.0f) {
                        ground_reach = std::max(ground_reach, static_cast<double>(render::k_water_bed_reach));
                    }
                }
            }
            if (input.settings.water) { // (and a lake's, where lily pads root)
                for (const world::Water& w : state.scene.water) {
                    if (w.kind == world::WaterKind::lake && w.visible && w.lilies > 0.0f) {
                        ground_reach = std::max(ground_reach, static_cast<double>(render::k_water_bed_reach));
                        break;
                    }
                }
            }
            // (And dirt splashed up from it, on whatever stands on it.)
            if (input.settings.grime) ground_reach = std::max(ground_reach, static_cast<double>(render::k_grime_ground_reach));
            const std::vector<world::CellCoord> crushed = physics.take_crushed();
            foliage_ground.update(state.scene.terrain, physics.crush(), crushed, state.camera.position, ground_reach, *renderer,
                                  reach > 0.0);
            foliage_mask.update(state.scene, state.camera.position, reach, *renderer);
            input.foliage = scene_frame.foliage;
            input.foliage_coming = scene_frame.foliage_coming;
            input.crush_now = physics.crush().now();
        }
        input.decals = scene_frame.decals;
        footprints.make_pictures(); // (inside the frame: staged with its uploads, never waited for)
        wet_decals.clear();
        footprints.decals(wet_decals); // (over the scene's: a print over a stain, marks and wet over it)
        if (physics.marks().size() > 0) {
            const float pixel = 2.0f * std::tan(0.5f * degrees_to_radians(state.camera.vertical_fov_degrees)) / static_cast<float>(std::max(view_height, 1u));
            physics.marks().decals(state.scene, physics.bodies(), state.camera.position, pixel, wet_decals);
        }
        fire.decals(state, 2.0f * std::tan(0.5f * degrees_to_radians(state.camera.vertical_fov_degrees)) / static_cast<float>(std::max(view_height, 1u)), wet_decals);
        physics.drips().decals(wet_decals);
        physics.wet().decals(physics.world(), wet_decals);
        input.decals_over = wet_decals; // (after the scene's: wet over a stain)
        input.lights = scene_lights;
        input.reflectors = scene_frame.reflectors;
        if (!effects.lights().empty() || !pulses.pulsing().empty()) { // (a fire's glow: last update's, as its particles)
            frame_lights.assign(scene_lights.begin(), scene_lights.end());
            frame_lights.insert(frame_lights.end(), effects.lights().begin(), effects.lights().end());
            input.lights = frame_lights;
        }
        // Skin glowing with growth pulses, and the light they give (that of the pulses' last update).
        editor::pulse_glows(state, scene_frame.glow_entities, scene_frame.skin_glows, frame_lights);
        if (!pulses.pulsing().empty()) input.lights = frame_lights;
        input.skin_glows = scene_frame.skin_glows;
        for (u32 r = 0; r < world::k_ripple_fields; ++r) {
            input.water_ripples.lean[r] = water_ripples[r].lean;
            input.water_ripples.tiles[r] = water_ripples[r].tile;
        }
        // What moves in the water.
        wakes.finish(chop_jobs);
        if (input.settings.water && input.settings.water_wakes && wakes.awake()) {
            for (u32 f = 0; f < world::k_wake_fields; ++f) {
                input.water_wakes.field[f] = wakes.field(f);
                input.water_wakes.sides[f] = world::WakeField::side(f);
            }
            input.water_wakes.centre_x = wakes.centre_x();
            input.water_wakes.centre_z = wakes.centre_z();
            input.water_wakes.version = wakes.version();
        }
        // The wind's chop over the seas, at the waves' clock: made while a sea with waves shows.
        if (chop_begun && !(input.settings.water && input.settings.water_chop)) {
            sea_chop.finish(chop_jobs);
            chop_begun = false;
        }
        if (input.settings.water && input.settings.water_chop) {
            bool sea_shows = false;
            for (const world::Water& w : state.scene.water) {
                sea_shows = sea_shows || (w.kind == world::WaterKind::sea && w.visible && world::swell_scale(w) > 0.0f);
            }
            if (!sea_shows && chop_begun) {
                sea_chop.finish(chop_jobs);
                chop_begun = false;
            }
            if (sea_shows) {
                if (chop_begun) {
                    sea_chop.finish(chop_jobs);
                    chop_begun = false;
                } else {
                    sea_chop.update(weather.wind().velocity * world::open_sea(weather.ground().sea_ice), water_seconds); // (a frame recorded with no step before it)
                }
                // (A calm: no chop, the sea drawn as without it.)
                if (sea_chop.roughness() > 0.0f || sea_chop.foam() > 0.01f) { // (foam outlasts the wind that laid it)
                    for (u32 c = 0; c < world::k_chop_cascades; ++c) {
                        input.water_chop.move[c] = sea_chop.field(c).move;
                        input.water_chop.lean[c] = sea_chop.field(c).lean;
                        input.water_chop.tiles[c] = sea_chop.field(c).tile;
                    }
                    input.water_chop.version = sea_chop.version();
                }
            }
        }
        // The sea's swell (floated on by physics at this same clock).
        const world::Swell& swell = swell_track.swell();
        for (u32 i = 0; i < world::k_swell_waves; ++i) {
            const world::SwellWave& w = swell.waves[i];
            input.swell[i] = {w.dir_x, w.dir_z, w.k, w.amplitude, w.phase};
        }
        state.water_swell = world::swell_most(swell);
        giant_waves.update(state.scene.water, water_seconds, tides.metres(), state.camera.position);
        giant_waves.for_render(frame_giants);
        input.giant_waves = frame_giants;
        input.giant_here = giant_waves.here();
        // The water's surfaces: drawn in the lit view with the water on,
        // in the voxel world (lakes and rivers) whatever is drawn.
        water_meshes.update(state.scene.water, [&state](double x, double z) { return state.scene.terrain.height_at(x, z); });
        water_meshes.set_cut(water_wake.cut()); // (the water that moves is drawn there instead)
        input.water_sim = water_wake.input();
        input.water_vertices = water_meshes.vertices();
        input.water_indices = water_meshes.indices();
        input.water_looks = water_meshes.looks();
        // What stands in running water near the camera (its eddies on the water's clock).
        water_rocks.update(state.scene, water_meshes.version(), &meshes, &scatter, state.camera.position);
        frame_obstacles.clear();
        for (const world::WaterObstacle& o : water_rocks.for_render()) {
            frame_obstacles.push_back({{o.x, tides.level(static_cast<double>(o.level)), o.z}, o.radius, o.flow_x, o.flow_z, o.covered,
                                       static_cast<float>(world::obstacle_phase(o, water_seconds))});
        }
        input.water_obstacles = frame_obstacles;
        if (input.water_sim.on &&
            editor::WaterWake::look_for_frame(water_meshes.looks(), input.water_sim.look, water_wake.mud(), looks_now)) {
            // The water that moves with the ground it stirred up in it: its own look this frame,
            // after the scene's (the voxel world keeps the scene's: water_version is the scene's).
            input.water_sim.look = static_cast<u32>(looks_now.size() - 1);
            input.water_looks = looks_now;
        }
        // (Where the tide has them; the rest that goes with them moves in the shader.)
        frame_seas.assign(water_meshes.seas().begin(), water_meshes.seas().end());
        for (render::SeaSurface& sea : frame_seas) {
            if (sea.look < water_meshes.looks().size() && water_meshes.looks()[sea.look].tidal) sea.level += tides.metres();
        }
        input.seas = frame_seas;
        input.sea_tide = tides.metres();
        // (A lake lower than the tide has the sea.)
        input.water_by_depth = tides.metres() > 0.0 && std::any_of(state.scene.water.begin(), state.scene.water.end(), [&](const world::Water& w) {
            return w.visible && w.kind == world::WaterKind::lake && tides.level(static_cast<double>(w.level)) > static_cast<double>(w.level);
        });
        // (The lakes' surfaces mirror the world as the scene's mirrors do.)
        if (!water_meshes.reflectors().empty()) {
            frame_reflectors.assign(scene_frame.reflectors.begin(), scene_frame.reflectors.end());
            frame_reflectors.insert(frame_reflectors.end(), water_meshes.reflectors().begin(), water_meshes.reflectors().end());
            input.reflectors = frame_reflectors;
        }
        input.water_indices_under_seas = water_meshes.indices_under_seas();
        input.water_version = water_meshes.version();
        // The shore map (the ground beside the water wet): built a few rows a frame as the water or the
        // camera's square changes.
        static_assert(editor::WaterShore::k_none < render::k_water_shore_none);
        static_assert(editor::WaterShore::k_cells == render::k_water_shore_cells);
        if (shore_scene != state.scene_generation) {
            shore_scene = state.scene_generation;
            water_shore.clear(); // (another scene: the old one's water is not beside this one's ground)
        }
        // (How high the sea wets its shore: its swell's crest, or, where the swell dies away over the shallows
        // and breakers run in, their swash; and with the swell shoaling and no breakers, its still level.)
        double sea_reach = state.water_swell;
        double sea_still = 0.0;
        bool sea_goes = false; // with the tide
        bool swash = false;
        bool found = false; // (a sea that rises over its still level at all)
        if (input.settings.water && !state.scene.terrain.empty()) {
            float most = 0.0f;
            for (const world::Water& w : state.scene.water) {
                if (w.kind != world::WaterKind::sea || !w.visible || !(world::swell_scale(w) > 0.0f)) continue;
                const double still = static_cast<double>(w.level);
                if (!found || still > sea_still) {
                    sea_still = still;
                    sea_goes = w.tide > 0.0f;
                }
                found = true;
                most = std::max(most, render::water_swash(world::swell_scale(w), world::surf_share(w) * (1.0f - weather.ground().sea_ice),
                                                          weather.wind().velocity * world::open_sea(weather.ground().sea_ice)));
            }
            if (found) {
                if (input.settings.water_breakers) {
                    // (Held until it has changed by most of a step of the map's: a wind wavering about a
                    // step's edge would build the map again and again.)
                    if (std::abs(static_cast<double>(most) - swash_kept) > 0.07) swash_kept = static_cast<double>(most);
                    sea_reach = swash_kept + tides.left_wet(); // (and what a falling tide has left wet)
                    swash = true;
                } else if (input.settings.water_shoaling) {
                    sea_reach = 0.0;
                }
            }
        }
        water_shore.update(tides.steps(state.scene.water), water_meshes.version(), state.camera.position, sea_reach, swash, tides.step());
        if (found && water_shore.sea_rise() > 0.0) {
            input.water_shore.sea_level = sea_still + (sea_goes ? 0.1 * static_cast<double>(water_shore.tide()) : 0.0); // (as the map in use has it)
            input.water_shore.swash = static_cast<float>(water_shore.sea_swash() ? water_shore.sea_rise() : -water_shore.sea_rise());
        }
        input.water_shore.levels = water_shore.levels();
        input.water_shore.origin_x = water_shore.origin_x();
        input.water_shore.origin_z = water_shore.origin_z();
        input.water_shore.base = water_shore.base();
        input.water_shore.cell = static_cast<float>(editor::WaterShore::k_cell);
        input.water_shore.version = water_shore.any() ? water_shore.version() : 0;
        if (input.settings.water && input.settings.debug_view == render::DebugView::lit) {
            // The water the camera is in (not in a room under it).
            // (Over the shallows the drawn sea's swell has died away, water.slang's shoaling: there the
            // camera's water does not ride it either, or a camera on the beach is under a crest that is not drawn.)
            const std::span<const world::Water> tided = tides.now(state.scene.water);
            float crest = world::swell_most(swell);
            bool shoaled = false;
            if (input.settings.water_shoaling && crest > 0.0f) {
                const std::optional<double> ground = state.scene.terrain.height_at(state.camera.position.x, state.camera.position.z);
                for (const world::Water& w : tided) {
                    if (ground && w.kind == world::WaterKind::sea && w.visible &&
                        static_cast<double>(w.level) - *ground < 1.25 * std::max(static_cast<double>(world::swell_scale(w)), 0.25)) {
                        shoaled = true; // (less than half the depth the swell dies away over: under half of it left)
                    }
                }
            }
            if (shoaled) crest = 0.0f;
            input.underwater = editor::camera_water(tided, state.camera.position, crest, giant_waves.here());
            // (Under a giant wave it rides that, over shallows and land too.)
            if (shoaled) {
                input.underwater.look.waves = 0.0f; // (it alone, not the swell that has died away)
                if (!(std::fabs(giant_waves.here()) > 0.05)) input.underwater.swell = false;
            }
            const double top = input.underwater.level +
                               (input.underwater.swell ? crest * static_cast<double>(input.underwater.look.waves) + std::max(giant_waves.here(), 0.0) : 0.0);
            if (input.underwater.on && !physics.world().water_reaches(state.camera.position, top)) {
                input.underwater.on = false;
            }
        }
        state.water_broken_lakes = water_meshes.broken_lakes();
        input.water_seconds = water_seconds;
        // The dust in the air nearest the camera.
        physics.dust().nearest(state.camera.position, render::k_max_dust_puffs, dust_near);
        dust_frame.clear();
        for (const sim::DustPuff& d : dust_near) dust_frame.push_back({d.position, d.radius, d.density, d.color});
        input.dust = dust_frame;
        // Characters' bodies, for the light round them (where they are drawn).
        occluder_frame.clear();
        if (input.settings.character_occlusion || (input.settings.gi && input.settings.gi_characters)) {
            editor::character_occluders(state.scene, meshes, animation, &textures, &physics.poses(), &walkers.poses(),
                                        &swing.poses(), state.camera.position, occluder_frame, &ragdolls.poses(),
                                        &growth.poses());
        }
        input.occluders = occluder_frame;
        input.wind = weather.wind();
        input.particle_styles = effects.styles();
        scene_ground.follow(state.scene.terrain);
        input.ground = &scene_ground; // (the light and the haze under the land)
        input.particle_world = &particle_world; // (what colliding styles' particles meet: traced at birth)
        hair.place(&animation, &physics.poses(), &walkers.poses(), &swing.poses(), &ragdolls.poses(), &growth.poses()); // where each is drawn this frame
        input.hair = hair.draws();
        const bool drawn = scene_target.valid();
        if (!in_screenshot && drawn) { // (a screenshot's frame gives no births again, and stands still)
            input.particle_bursts = effects.take();
            input.particle_seconds = particle_seconds; // the game's clock: paused, they stand still
            particle_seconds = 0.0f;
        } else {
            input.particle_seconds = 0.0f; // (a frame not drawn: carried to the next that is)
        }
        input.delta_seconds = in_screenshot ? 0.0f : render_seconds; // (a screenshot's frame does not ease it again)
        // (An export's frame eases the exposure over one frame of its own: the same whatever the real frames.)
        if (cutscene_export.capturing() && !in_screenshot) input.delta_seconds = cutscene_export.frame_seconds();
        if (for_large) input.picture_scale = static_cast<float>(large_photo.job().scale);
        if (drawn) renderer->render(cmd, scene_target, input);
        if (for_large && drawn) {
            // (The window shows it meanwhile, averaged down.)
            renderer->show_picture(cmd, scene_target, ui_target, state.render_settings.hdr_paper_white_nits);
        } else if (scene_target != ui_target) {
            rhi::RenderPassDesc clear;
            clear.colors[0] = {ui_target, rhi::LoadOp::clear, rhi::Color{0.02f, 0.02f, 0.025f, 1.0f}};
            cmd.begin_render_pass(clear);
            cmd.end_render_pass();
        }
        mark(editor::FramePhase::render);
        if (!in_screenshot) {
            for (usize i = 0; i < render::k_cpu_section_names.size(); ++i) {
                phase_ms[static_cast<usize>(editor::FramePhase::count) + i] += renderer->last_cpu_ms()[i];
            }
        }
        // (A screenshot in the middle of a larger picture says nothing of what that still waits for.)
        if (!in_screenshot || !large_photo.taking()) state.scene_stats = renderer->last_stats();
        cmd.begin_timing("UI");
        thumbnails.upload();   // pictures finished on its worker, a few a frame
        ui->upload_textures(); // the font's new glyphs, before they are drawn
        game_ui.upload();      // and the game's
        ui_lists.clear();
        // (Photo mode may hide the game's UI; a picture being taken leaves the editor's panels out.)
        if (game_ui.shown() && !(photo.on() && photo.shot().hide_ui) && !(state.picture_only && !state.picture_ui)) {
            // (Under the player's colour-blind filter wherever the picture is: the HUD's reds and greens too.)
            rhi::UiDrawList hud = game_ui.list();
            hud.colour_filter = render::ui_colour_filter(input.settings);
            ui_lists.push_back(hud); // under the panels
        }
        if (!state.picture_only) {
            for (const rhi::UiDrawList& l : ui->frame().lists) ui_lists.push_back(l);
        }
        if (for_large && drawn && large_photo.keeps() && large_photo.job().ui && game_ui.shown()) {
            // (The game's UI in the picture, asked for: as large in it as on the screen.)
            const rhi::UiDrawList hud = editor::scaled_ui(game_ui.list(), static_cast<float>(large_photo.job().scale), large_ui_vertices, large_ui_commands);
            cmd.draw_ui(scene_target, rhi::UiFrame{{&hud, 1}, state.render_settings.hdr_paper_white_nits});
        }
        cmd.draw_ui(ui_target, rhi::UiFrame{ui_lists, state.render_settings.hdr_paper_white_nits});
        ui->after_draw(cmd);
        game_ui.after_draw(cmd);
        thumbnails.after_draw(cmd);
        cmd.end_timing();
        mark(editor::FramePhase::ui_draw);
    };
    state.render_screenshot = [&]() -> std::vector<u8> {
        // The same frame, offscreen: what the screen shows, sRGB-encoded.
        rhi::TextureDesc desc;
        desc.width = window->pixel_width();
        desc.height = window->pixel_height();
        desc.format = rhi::Format::rgba8_srgb;
        desc.usage = rhi::TextureUsage::render_target;
        desc.name = "screenshot";
        const rhi::TextureHandle target = device->create_texture(desc);
        if (!target.valid()) {
            return {};
        }
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        if (cmd == nullptr) {
            device->destroy(target);
            return {};
        }
        in_screenshot = true;
        record_frame(*cmd, target, target);
        in_screenshot = false;
        device->end_frame();
        std::vector<u8> pixels = device->read_texture(target);
        device->destroy(target);
        return pixels;
    };
    editor::ViewportCamera viewport_camera;
    bool exporting = false;            // a cutscene export taking its frames (the speakers silent)
    float volume_before_export = 1.0f; // the speakers' volume, given back when it ends
    bool was_playing = false;
    bool ui_captured = false; // the panels' mouse and keys are play's (not while a menu pauses play in the editor)
    editor::FrameInfo frame_info;
    auto last_frame = std::chrono::steady_clock::now();

    // Run as a game: the world it is of is opened now, and the game's menus lead from the first frame.
    if (!options.game.empty()) {
        if (game_ui.font() == nullptr) {
            log_error("game", "the game's menus cannot be drawn (no font): a game has no other way in or out");
            return 1;
        }
        state.game_mode = true;
        const ai::CommandResult opened = commands.execute("open_world", {{"folder", options.game}}, {});
        if (!opened.ok) {
            log_error("game", "the game's world could not be opened (" + options.game + "): " + opened.error);
            return 1;
        }
    }

    // The null backend has no display to wait for, so pace it like vsync
    // instead of spinning a CPU core.
    const bool pace_null = device->backend() == rhi::Backend::null && sc_desc.vsync;

    auto report_start = clock::now();
    u64 report_frames = 0;
    // With --frames, give up after this many frames in a row could not be
    // drawn, so a broken swap chain fails the run instead of hanging it (no
    // unseen frames stand in for them: the run's count is of frames shown).
    // Minimised time does not count.
    constexpr u64 k_max_skipped_frames = 1000;
    u64 skipped_in_a_row = 0;
    // The image an unseen frame is drawn into (see the frame's beginning below), made when one is first needed.
    rhi::TextureHandle unseen_image;
    u32 unseen_width = 0, unseen_height = 0;
    bool was_unseen = false;
    bool unseen_failed = false;
    auto mcp_spoke = clock::now(); // when the MCP client's last message was run (it drives a minimised window's frames)
    bool first_frame_said = false;

    double cpu_mark = thread_cpu_ms(); // (on Windows its first call calibrates: 5 ms)
    phase_mark = clock::now();         // setup is no frame's
    last_frame = phase_mark;
    // The window's X with work not saved: the panels ask first (never where nobody could answer).
    const auto going_on = [&] {
        if (window->poll_events()) return true;
        if (nobody_to_ask || state.game_mode || !panels.ask_to_close()) return false;
        window->forget_close_request();
        if (window->minimized()) window->request_restore();
        return true;
    };
    while (going_on() && !state.quit_requested) {
        mark(editor::FramePhase::events);
        const bool window_handled = window->take_handled();
        if (mcp_reader != nullptr) {
            usize handled = 0;
            const bool going = editor::pump_mcp(*mcp_reader, *mcp_writer, *mcp_server, state.quit_requested,
                                                editor::k_mcp_most_waiting_bytes, &handled);
            if (handled > 0) mcp_spoke = clock::now();
            if (!going || mcp_reader->finished()) {
                log_info("editor", "MCP client disconnected; closing");
                break;
            }
            if (state.quit_requested) {
                break;
            }
        }
        mark(editor::FramePhase::mcp);
        auto input = window->take_input_events();
        if (!start_input.empty()) {
            input.insert(input.begin(), start_input.begin(), start_input.end());
            start_input.clear();
        }
        // The gamepad's buttons among them, as keys (in a menu its left stick is the d-pad too, but
        // not while the Controls page waits for a key to bind).
        // The editor's own panels and tools are not the pad's: its buttons count in play and in a game.
        {
            pad_events.clear();
            gamepad->poll(pad_events, pad_seconds, menus.menu() != editor::GameMenus::Menu::none && !menus.listening());
            if (play.playing() || state.game_mode) input.insert(input.end(), pad_events.begin(), pad_events.end());
            for (const platform::InputEvent& e : input) {
                if (e.type == platform::InputEvent::Type::focus) window_focused = e.down;
                if (e.type == platform::InputEvent::Type::key && e.down) pad_last = platform::is_pad_key(e.key);
                if (e.type == platform::InputEvent::Type::mouse_move || e.type == platform::InputEvent::Type::mouse_button) pad_last = false;
            }
            // (The window not in front: a stick held as it lost the focus keeps its last value; it walks nobody.)
            pad_now = {};
            if (const platform::GamepadState& g = gamepad->state(); window_focused) {
                pad_now = {g.left_x, g.left_y, g.right_x, g.right_y, g.left_trigger, g.right_trigger};
                // (Pushed, not drifting: a worn stick does not take the prompt from the keyboard.)
                if (std::max({std::abs(g.left_x), std::abs(g.left_y), std::abs(g.right_x), std::abs(g.right_y)}) > 0.5f) pad_last = true;
            }
        }
        // Files dropped on the window from Explorer: copied into the folder the Assets panel shows (import_assets).
        {
            ai::Json dropped = ai::Json::array();
            usize left_out = 0;
            for (const platform::InputEvent& e : input) {
                if (e.type != platform::InputEvent::Type::file_dropped) continue;
                if (dropped.size() < 1000) {
                    dropped.push_back(e.text);
                } else {
                    ++left_out;
                }
            }
            if (left_out > 0) {
                log_warning("editor", "dropped files: " + std::to_string(left_out) + " left out (1,000 at once; drop their folder instead)");
            }
            if (!dropped.empty()) {
                const ai::CommandResult r = commands.execute("import_assets", {{"files", std::move(dropped)}}, {});
                if (!r.ok) log_warning("editor", "import_assets: " + r.error);
                (void)commands.execute("show_assets", ai::Json::object(), {});
            }
        }
        // A picture larger than the window: its pixels to the writer once the GPU is done with them; given
        // up when another scene is opened under it.
        still_of_it();
        if (large_photo.poll(photo_writer)) {
            photo.taken();
            game_ui.toast("{#photo.saved}", 2.0);
            large_photo_said = false;
        } else if (large_photo.running()) {
            large_photo_said = true;
        } else if (std::exchange(large_photo_said, false)) {
            game_ui.toast("{#photo.failed}", 4.0);
        }
        // A picture asked for by key in photo mode last frame: taken here, between frames.
        if (photo.take_waiting() && !large_photo.running()) {
            const ai::CommandResult took = commands.execute("take_photo", {{"preview", false}}, {});
            if (!took.ok) {
                log_warning("editor", "take_photo: " + took.error);
                photo.forget_take();
            }
        }
        // Minimised with nobody driving it: nothing to show, so idle instead of spinning a CPU core.
        // With something that waits on frames (an MCP client that speaks: a gate, a probe, an
        // assistant; the in-editor assistant at work; an export; a --frames run) the frames go on
        // unseen instead: a world that never streams in fails them. (unseen_frames.h.)
        const bool minimised = window->minimized();
        const bool unseen_wanted =
            minimised && editor::unseen_frames_wanted(
                             {window->pixel_width() != 0 && window->pixel_height() != 0, mcp_reader != nullptr,
                              std::chrono::duration<double>(clock::now() - mcp_spoke).count(), chat.busy(),
                              cutscene_export.running() || large_photo.running(), options.max_frames != 0});
        if (minimised && !unseen_wanted) {
            window->wait_events(100);
            chat.update(); // (Claude's work goes on behind a minimised window)
            last_frame = std::chrono::steady_clock::now();
            phase_ms = {}; // minimised time is no frame's
            device_mark = device->counts();
            frame_wait_ms = 0.0f;
            frame_release_ms = 0.0f;
            phase_mark = last_frame;
            cpu_mark = thread_cpu_ms();
            continue;
        }
        const auto frame_start = std::chrono::steady_clock::now();
        float delta = std::chrono::duration<float>(frame_start - last_frame).count();
        pad_seconds = static_cast<double>(delta);
        last_frame = frame_start;
        frame_info.frame_ms = 1000.0f * delta;
        // A cutscene being exported: this frame's time is the export's (exactly a frame's step, or 0
        // while a frame waits), whatever the real frame took: the game's, the scripts', the panels'.
        const std::optional<double> export_step = cutscene_export.begin_frame(cutscenes);
        if (export_step) delta = static_cast<float>(*export_step);
        render_seconds = delta;
        // The phases since the last frame began: the same span as delta.
        mark(editor::FramePhase::other);
        const double cpu_now = thread_cpu_ms();
        {
            // The device's work over the same span (its running totals'
            // difference: loads between frames count too).
            const rhi::DeviceCounts counts = device->counts();
            const editor::FrameDevice frame_device{static_cast<u32>(counts.created - device_mark.created),
                                                   static_cast<u32>(counts.allocations - device_mark.allocations),
                                                   static_cast<u32>(counts.released - device_mark.released),
                                                   frame_wait_ms, frame_release_ms};
            state.frame_times.add(frame_info.frame_ms, phase_ms, static_cast<float>(cpu_now - cpu_mark), frame_device,
                                  window_handled);
            profiler.record(frame_info.frame_ms, phase_ms, static_cast<float>(cpu_now - cpu_mark), frame_device,
                            window_handled, device->gpu_frame_ms(), device->gpu_timings());
            // (A game on Auto: whether this PC holds its graphics level. The screen the window is on, and
            // whether the PC runs on its battery, slower to save it, are looked at now and then.)
            if (state.game_mode) {
                if (++frames_since_pc_seen >= 300) {
                    frames_since_pc_seen = 0;
                    screen_hz = window->screen_mode().refresh_hz;
                    on_battery = platform::on_battery();
                }
                menus.check_frame({frame_info.frame_ms, device->gpu_frame_ms(), window->pixel_width() * window->pixel_height(), screen_hz,
                                   window->focused() && !window_handled && !cutscene_export.taking_frames() && !photo.on() && !state.pause.holds() &&
                                       !view_jump.on() && !on_battery});
            }
            device_mark = counts;
            frame_wait_ms = 0.0f;
            frame_release_ms = 0.0f;
        }
        cpu_mark = cpu_now;
        frame_info.ui_ms = phase_ms[static_cast<usize>(editor::FramePhase::ui)]; // (the last frame's: the status bar's)
        phase_ms = {};

        // The toolbar's Pause and Step (pause_game; F7, F8, and F9 its photo mode here, as in play the keys are the player's):
        // forgotten once neither plays nor simulates, and while an export takes its frames (its time is its own).
        if ((!play.playing() && !physics.simulating()) || cutscene_export.taking_frames()) state.pause = {};
        if (!state.game_mode && (play.playing() || physics.simulating()) && !cutscene_export.taking_frames() && !ui->wants_keyboard()) {
            for (const platform::InputEvent& e : input) {
                if (e.type != platform::InputEvent::Type::key || !e.down || e.repeat) continue;
                // (A key the world binds in play is the world's: the toolbar's buttons still pause.)
                // (And a move's is the player's.)
                if (play.playing() && (key_binds.keys.moves(e.key) || key_binds.keys.bind_of(e.key, state.scene.key_binds) != nullptr)) continue;
                if (e.key == platform::Key::f7) {
                    (void)commands.execute("pause_game", {{"on", !state.pause.on}}, {});
                } else if (e.key == platform::Key::f8) {
                    (void)commands.execute("pause_game", {{"step", 1}}, {});
                } else if (e.key == platform::Key::f9 && play.playing()) {
                    // (Photo mode, as the toolbar's camera: in play the mouse is the player's.)
                    if (const ai::CommandResult r = commands.execute("set_photo_mode", {{"toggle", true}}, {}); !r.ok) {
                        log_warning("editor", "photo mode: " + r.error);
                    }
                }
            }
        }
        const float script_delta = !state.pause.on ? delta : state.pause.holds() ? 0.0f : editor::GamePause::k_step_seconds;
        scripts.update(menus.paused() || photo.on() || large_photo.taking() ? 0.0f : script_delta); // (a menu over play, photo mode: scripts stand still too)
        chat.update(); // (a command Claude asked for, if one waits)
        state.chat_stamp = chat.stamp();
        state.chat_busy = chat.busy();
        mark(editor::FramePhase::scripts);

        // Playing: the mouse and keys are the player's (the panels get
        // only releases, so nothing they hold sticks). Paused in the editor
        // (a menu over play, not a game's own window), the panels are the
        // user's again, so settings can be changed while the game stands
        // still; resuming takes them back (and drops the panels' focus).
        if (play.playing() != was_playing) {
            was_playing = play.playing();
            viewport_camera.reset(); // keys held when play started or stopped never arrive
        }
        // (Paused from the toolbar or F7: the mouse is the editor's too.)
        if (const bool captured = play.playing() && !(menus.paused() && !state.game_mode) && !(state.pause.on && !photo.on());
            captured != ui_captured) {
            ui_captured = captured;
            ui->set_captured(captured);
        }
        // Build the UI first: what it changes shows in this frame.
        (void)assets.poll(); // a finished look at the files, swapped in
        editor::take_imports(state); // files copied in from Explorer
        editor::take_unreal_import(state);
        if (!play.playing()) editor::place_loaded(commands, state); // what was dropped before its file was read
        editor::building_frame(commands, state);                    // and what was built before its set's files were
        thumbnails.new_frame();
        ui->set_theme(state.layout.theme());
        ui->set_ui_scale(state.layout.settled_ui_scale(static_cast<float>(window->point_height()), std::chrono::duration<double>(clock::now().time_since_epoch()).count(),
                                                       window->point_scale()));
        ui->begin_frame(delta, input);
        // A menu over play takes the mouse and keys (Esc opens the pause menu).
        const float pixels_per_point = window->point_width() > 0
                                           ? static_cast<float>(window->pixel_width()) /
                                                 static_cast<float>(window->point_width())
                                           : 1.0f;
        // A skippable cutscene driving the view in play: Esc skips it (as stop_cutscene), and that Esc
        // is not the menus' or play's too. (A copy without it made only then.)
        const auto is_escape = [](const platform::InputEvent& e) {
            return e.type == platform::InputEvent::Type::key && e.key == platform::Key::escape;
        };
        std::vector<platform::InputEvent> unskipped;
        const std::vector<platform::InputEvent>* play_input = &input;
        if (play.playing() && !menus.paused() && cutscenes.skippable() && cutscenes.drives_camera() &&
            std::any_of(input.begin(), input.end(), [&](const platform::InputEvent& e) { return is_escape(e) && e.down && !e.repeat; })) {
            cutscenes.cancel();
            cutscenes.apply_camera(state.camera);
            for (const platform::InputEvent& e : input) {
                if (!is_escape(e)) unskipped.push_back(e);
            }
            play_input = &unskipped;
        }
        // (Panels free under a pause menu: a click or key a panel takes is not the menu's too, but Esc
        // always resumes.)
        std::vector<platform::InputEvent> menu_input;
        const bool panels_free = play.playing() && !ui_captured;
        if (panels_free) {
            const bool panel_mouse = ui->wants_mouse();
            const bool panel_keys = ui->wants_keyboard();
            for (const platform::InputEvent& e : *play_input) {
                if (panel_mouse && e.type == platform::InputEvent::Type::mouse_button) continue;
                if (panel_keys && e.type == platform::InputEvent::Type::key && e.key != platform::Key::escape) continue;
                menu_input.push_back(e);
            }
        }
        // Photo mode: the keys and mouse fly its view (the menus and play get none of them; Esc leaves
        // it, not opening the pause menu). Ended by what takes the view or the game from it.
        bool photo_took = false;
        if (photo.on()) {
            if (!play.playing() || menus.menu() != editor::GameMenus::Menu::none || cutscenes.drives_camera() || export_step) {
                photo.end();
            } else {
                photo_took = true;
                const editor::PhotoShot was = photo.shot();
                const editor::PhotoMode::Asked asked = photo.handle_input(*play_input, menus.settings().keys, state.scene.key_binds);
                if (large_photo.taking()) {
                    // (Held where it is while a large picture is taken; leaving gives that up.)
                    photo.update(0.0f, menus.settings().look_sensitivity);
                    photo.set_shot(was);
                    photo.forget_take();
                    if (asked.leave) large_photo.cancel("left before it was done");
                } else {
                    photo.update(delta, menus.settings().look_sensitivity);
                    photo.fly_by_sticks(pad_now.left_x, pad_now.left_y, pad_now.right_x,
                                        menus.settings().invert_stick_y ? -pad_now.right_y : pad_now.right_y,
                                        pad_now.right_trigger - pad_now.left_trigger, delta, menus.settings().stick_sensitivity);
                    if (asked.sized) editor::say_photo_size(state);
                }
                if (asked.leave) photo.end();
            }
        }
        static const std::vector<platform::InputEvent> no_input;
        const bool menu_took =
            menus.update(photo_took ? no_input : (panels_free ? menu_input : *play_input), pixels_per_point) || photo_took;
        // While a menu is open over play, or photo mode is on, the game stands still.
        float game_delta = photo.on() || large_photo.taking() ? 0.0f : static_cast<float>(menus.game_seconds(delta));
        if (!menus.paused() && !photo.on() && !large_photo.taking()) game_delta = state.pause.take(game_delta); // paused from the toolbar: still, or a step's 1/60 s
        if (photo_took) play.release_keys(); // (nothing the player held moves them when it ends)
        if (!play.playing()) key_binds.drop_waiting();
        if (play.playing() && export_step) {
            play.release_keys(); // (an export under way: the player held still, no key binds run)
            key_binds.drop_waiting();
        } else if (play.playing()) {
            // The player's keys and mouse, not the editor camera's. A cutscene that locks the player
            // while it drives the view holds them still (nothing held moves them); Esc still reaches play.
            // Paused from the toolbar (F7) likewise: the pointer free over the panels turns no one.
            if (!menu_took && (cutscenes.locks_player() || state.pause.on)) {
                play.release_keys();
                std::vector<platform::InputEvent> escapes; // (made only when Esc is pressed)
                for (const platform::InputEvent& e : *play_input) {
                    if (is_escape(e)) escapes.push_back(e);
                }
                if (!escapes.empty()) play.handle_input(escapes, ui->wants_keyboard());
            } else if (!menu_took) {
                play.handle_input(*play_input, ui->wants_keyboard());
                play.handle_sticks(pad_now.left_x, pad_now.left_y, pad_now.right_x, pad_now.right_y, delta);
            }
            // Keys the world binds to commands (bind_key): not under a menu,
            // and none after one whose command stopped play or opened one.
            // The use key on the use point shown (set_use): it uses it, and runs no bind this frame.
            key_binds.use_shown = !menu_took && !uses.shown().empty() && !cutscenes.locks_player() && !cutscenes.drives_camera();
            // (And the `use` command's press, put by for here.)
            if (uses.take_asked() && key_binds.use_shown && keys_may_run()) (void)uses.press(state.scene, commands, keys_may_run);
            if (key_binds.use_shown && !ui->wants_keyboard()) {
                // (A move, not a bind: a modifier held, as a move's own key may be, does not stop it.)
                for (const platform::InputEvent& e : *play_input) {
                    if (e.type != platform::InputEvent::Type::key || !e.down || e.repeat ||
                        !key_binds.keys.held(editor::PlayerAction::use, e.key)) {
                        continue;
                    }
                    if (keys_may_run()) (void)uses.press(state.scene, commands, keys_may_run);
                    break; // (one use a frame)
                }
            }
            if (menu_took) {
                key_binds.drop_waiting();
            } else {
                (void)key_binds.handle_input(*play_input, state.scene, commands, ui->wants_keyboard(), keys_may_run);
            }
        } else if (!state.game_mode) { // (a game has no editor camera, brush or panels: its menus only)
            // (A cutscene driving the view has the camera: the mouse and keys do not fly it meanwhile.
            // One held (a preview) gives it up to the person who flies it: its entities stay posed.)
            if ((cutscenes.drives_camera() && !cutscenes.camera_yields()) || export_step) {
                viewport_camera.reset(); // (nor while an export takes its frames)
            } else {
                viewport_camera.handle_input(input, ui->wants_mouse());
                if (viewport_camera.flying()) cutscenes.give_up_camera();
            }
            if (!export_step) {
                terrain_brush.update(input, ui->wants_mouse(), static_cast<float>(window->point_width()),
                                     static_cast<float>(window->point_height()), delta, state, commands);
                scatter_brush.update(input, ui->wants_mouse(), static_cast<float>(window->point_width()),
                                     static_cast<float>(window->point_height()), delta, state, commands);
                path_draw.update(input, ui->wants_mouse(), ui->wants_keyboard(), static_cast<float>(window->point_width()),
                                 static_cast<float>(window->point_height()), state, commands);
            }
            state.ground_wait.update(state, commands);
            if (!cutscenes.drives_camera()) viewport_camera.update(state.camera, delta);
        }
        if (!state.game_mode) panels.draw(frame_info);
        ui->end_frame();
        mark(editor::FramePhase::ui);
        saves.update(state, game_delta); // a save or load's result, a load's cells a share a frame (before play)
        // (A game loaded behind the loading screen that was saved in play plays from here: held still
        // from this, its first frame, as it is by a menu over play.)
        if (menus.paused() || photo.on() || large_photo.taking()) game_delta = 0.0f;
        // The game stopped (a menu, photo mode, play ended): what shook the pad stops with it.
        if (const bool held = menus.paused() || photo.on() || large_photo.taking() || !play.playing(); held != game_held_before) {
            game_held_before = held;
            if (held) (void)gamepad->rumble(0.0f, 0.0f, 0.0f);
        }
        // An export taking its frames, also one a command or the panels started in this frame (after
        // begin_frame: its step none, so 0): the game's time is the export's, under a pause menu too.
        const bool export_frames = cutscene_export.taking_frames();
        if (export_frames) game_delta = static_cast<float>(export_step.value_or(0.0));
        if (export_frames != exporting) {
            // (The speakers silent while it takes frames: its sounds go into its own track, at its own time.)
            exporting = export_frames;
            if (exporting) {
                volume_before_export = audio.mixer().volume.load();
                audio.mixer().volume.store(0.0f);
            } else {
                audio.mixer().volume.store(volume_before_export);
            }
        }
        audio.mixer().muted.store(state.layout.muted(), std::memory_order_relaxed); // (the toolbar's speaker button)
        // A view that jumped (view_jump.h): the world round it comes in with a loading screen's
        // shares until it is in. Not in a game being played, where heavier frames are hitches (its
        // fast travel raises the loading screen itself). What is counted as coming is what the
        // loading screen counts (GameMenus::arrive), less what may never come (tiles waiting for
        // room in the geometry pool, the voxel world's count when it is turned off).
        {
            const bool screen = menus.loading().on;
            // (A cutscene's camera, or an export's, cuts where play's eyes are not: the view is the
            // camera then, and its jump waited for, in a game being played too: an export's frame
            // waits for the world round a cut.)
            const bool cut_view = export_frames || cutscenes.drives_camera();
            const bool held_view = cut_view ? screen && !export_frames : screen || (state.game_mode && play.playing());
            view_jump.see(play.playing() && !cut_view ? play.eyes() : state.camera.position, static_cast<double>(delta), held_view);
            // What is coming in near the camera (the ground's tiles, the plants placed round it, the
            // voxel world's bricks, cells read), and farther (the far ground's levels, the far
            // canopy): worked out once a frame, only when wanted (a walk over the tiles).
            const bool jumped = view_jump.on();
            const bool settling = cutscene_export.settling() || large_photo.taking();
            u64 near_coming = 0, far_coming = 0;
            if (jumped || settling) {
                const editor::TerrainMeshStats ground = terrain_meshes.stats();
                near_coming = u64{ground.building - ground.waiting} + scatter.stats().building;
                near_coming += scene_frame.cells_waiting; // (changed cells past a frame's rebuild budget)
                if (state.render_settings.voxel_world) near_coming += state.scene_stats.voxel_pending;
                if (world_streaming.active(state.scene_generation)) near_coming += world_streaming.coming();
                const editor::FarGroundStats chunks = far_ground.stats();
                far_coming = far_scatter.stats().building + chunks.reading + chunks.wanted;
                for (usize l = 0; l < chunks.building.size(); ++l) far_coming += chunks.building[l] - chunks.waiting[l];
            }
            if (jumped) view_jump.wait(near_coming + far_coming);
            state.arriving = view_jump.on();
            cutscene_export.hold_for_world(state.arriving); // (an export's frame waits for the world round a cut)
            if (settling) {
                // (And, settling, for the streaming near the camera alone: what is coming in there, and the
                // renderer's last drawn frame's voxel light and textures changing. The far ground and canopy
                // fill in at the horizon over many frames; waiting for them would hold every frame.)
                // (Images still cooking or on their way too: a cut-out is not there at all until its own comes.)
                u64 busy = near_coming + state.scene_stats.textures_changing + textures.pending();
                if (state.scene_stats.gi) busy += state.scene_stats.gi_waiting;
                cutscene_export.settle(busy);
                // (A larger picture waits for the finer clusters it asks for too, and shadows' pages.)
                large_photo.settle(busy + state.scene_stats.waiting + state.scene_stats.streamed_in + state.scene_stats.shadow_waiting +
                                       (large_photo.job().ui ? game_ui.letters_to_come() : 0),
                                   static_cast<double>(delta));
            }
            // (A player that travelled is held where it was put until the world there is in.)
            play.world_coming = screen || view_jump.on();
        }
        // The player's wanted motion (or play stopped: Esc, a new scene).
        const bool playing = play.before_step(state.scene, state.camera, state.scene_generation, game_delta);
        window->set_relative_mouse(playing && !menus.paused() && !(state.pause.on && !photo.on())); // mouse look (a menu, paused: the pointer is free)
        weather.update(saves.weather() != nullptr ? *saves.weather() : state.scene.weather, game_delta, state.camera.position,
                       state.scene_generation, state.scene.weather_zones, saves.weather_zones_on(state.scene)); // after the panels' changes (a loaded game's shown over the scene's)
        // Play moves the time on, and simulating when asked to (`simulate` with `clock`).
        time_of_day.update(state.scene.clock, game_delta, state.clock_runs(playing, physics.simulating()),
                           state.scene_generation);
        // What the last frame took from the scene; dynamic entities move
        // while simulating (drawn there this frame).
        mark(editor::FramePhase::weather);
        physics.wind = weather.shown() ? world::wind_velocity(*weather.shown()) : Vec3{};
        physics.feed_forest(state.scene, scatter, state.camera.position);
        walkers.others.clear(); // the player kept clear of
        if (play.playing()) {
            if (const auto p = play.player()) {
                walkers.others.push_back({p->position, p->velocity, play.settings().body.radius});
            }
        }
        // Those told what to do: each order's next step (it walks, reaches, takes, sets down).
        const editor::HandState::Around hands_around{state.scene, physics, animation, meshes, &growth, &walkers, &play};
        const editor::RideState::Around rides_around{hands_around, hands, &walkers};
        orders.update({rides_around, rides}, game_delta);
        {
            // Those that follow, sent after their leaders (the player, while one plays).
            editor::FollowerState::Leader player;
            const auto p = play.playing() ? play.player() : std::nullopt;
            if (p) player = {p->position, play.settings().body.radius};
            followers.update(state.scene, physics, walkers, p ? &player : nullptr, game_delta);
        }
        walkers.before_step(state.scene, game_delta); // steered towards their paths' corners
        ragdolls.before_step(state.scene, meshes, game_delta); // those gone let go, those struck down made, those rested risen
        // The sea's swell from the wind, at the water's clock, then the clock
        // moved on with the game (paused: the sea stands still with what floats).
        // (Physics stepped on by a command, step_physics or step_play: the clock with it.)
        water_seconds = std::max(water_seconds, physics.world().swell_seconds() +
                                                    physics.world().step_fraction() * sim::PhysicsWorld::k_step_seconds);
        swell_track.update(weather.wind().velocity, water_seconds, weather.ground().sea_ice);
        tides.update(state.scene.water, time_of_day.shown(), static_cast<double>(delta), state.scene_generation);
        physics.world().set_swell(swell_track.swell(), water_seconds);
        physics.world().set_tide(tides.metres());
        if (tides.metres() == 0.0) {
            physics.world().set_water_obstacles(water_rocks.near_physics());
        } else { // (what stands in a river the tide comes up)
            tidal_obstacles.assign(water_rocks.near_physics().begin(), water_rocks.near_physics().end());
            for (world::WaterObstacle& o : tidal_obstacles) o.level = static_cast<float>(tides.level(static_cast<double>(o.level)));
            physics.world().set_water_obstacles(tidal_obstacles);
        }
        water_wake.set_tide(tides.metres());
        // What floats rides the small waves as last made: the wakes, and on a sea the wind's chop (dying away over
        // the shallows as it is drawn).
        wakes.finish(chop_jobs); // (a frame that was not recorded)
        {
            const bool wake_waves = state.render_settings.water && state.render_settings.water_wakes && wakes.awake();
            const bool chop_waves = !chop_begun && state.render_settings.water && state.render_settings.water_chop && sea_chop.roughness() > 0.0f;
            double sea_level = 0.0;
            float sea_waves = 0.0f; // the sea's own share of the waves (its `waves` setting)
            for (const world::Water& w : state.scene.water) {
                if (w.kind != world::WaterKind::sea || !w.visible) continue;
                sea_level = static_cast<double>(w.level) + (w.tide > 0.0f ? tides.metres() : 0.0);
                sea_waves = world::swell_scale(w);
            }
            const auto small_waves = [&](double x, double z, bool sea) {
                float h = wake_waves ? wakes.height(x, z) : 0.0f;
                if (sea && chop_waves && sea_waves > 0.0f) {
                    const std::optional<double> ground = state.scene.terrain.height_at(x, z);
                    const float deep = ground ? world::shoal_share(static_cast<float>(sea_level - *ground), sea_waves) : 1.0f;
                    if (deep > 0.0f) h += sea_chop.height(x, z) * std::min(sea_waves, 1.0f) * deep;
                }
                return h;
            };
            physics.water_movers().rock(physics.world(), state.camera.position,
                                        wake_waves || chop_waves ? editor::WaterMovers::Height(small_waves) : editor::WaterMovers::Height{});
        }
        water_seconds += game_delta;
        state.water_seconds = water_seconds;
        // The wind's chop for the frame about to be recorded, begun now beside the rest of the frame's work.
        if (!chop_begun && state.render_settings.water && state.render_settings.water_chop) {
            for (const world::Water& w : state.scene.water) {
                if (w.kind == world::WaterKind::sea && w.visible && world::swell_scale(w) > 0.0f) {
                    sea_chop.begin(weather.wind().velocity * world::open_sea(weather.ground().sea_ice), water_seconds, chop_jobs);
                    chop_begun = true;
                    break;
                }
            }
        }
        // What floats rides the water that moves, as the GPU last finished it.
        const bool water_surface_read = water_wake.awake() && renderer->water_sim_surface(water_sim_surface);
        water_wake.float_on(physics.world(), water_surface_read ? &water_sim_surface : nullptr);
        // The cutscene playing: its time on, its entities posed, and its events passed put by (run
        // as their commands below). Before the step, so its tracks' bodies are where they are drawn
        // by the frame's end: they push what is in the way and carry what stands on them in the
        // same frame, not one behind (kinematic; let go when it ends). The view goes where it puts
        // it after play's eyes (apply_camera below).
        // (One being exported moves by the export's exact step, not the frame's seconds.)
        // (Started this frame by a command or the panels: no step yet, so it stays at `from`.)
        if (export_frames) {
            // (A pre-roll frame: the game steps, the cutscene stays at `from`.)
            cutscenes.advance(state.scene, cutscene_export.preroll_frame() ? 0.0 : export_step.value_or(0.0));
        } else {
            cutscenes.update(state.scene, game_delta);
        }
        cutscenes.follow(state.scene); // (a key or menu swapped the scene this frame: old events dropped)
        physics.drive_posed(state.scene, cutscenes.poses(), game_delta);
        // (How much destruction there is goes with the graphics level, unless set by itself.)
        if (const editor::DestructionLevel level = editor::destruction_level_for(menus.graphics_in_force(playing)); level != physics.destruction().automatic) {
            editor::DestructionQuality q = physics.destruction();
            q.automatic = level;
            physics.set_destruction(q);
        }
        // (What hangs from ropes tied to it, held back in this frame's steps: their other ends as last drawn.)
        physics.world().set_tethers(ropes.tethers(state.scene, physics.bodies()));
        physics.update(state.scene, scene_frame.take_for_followers(), game_delta);
        // The waves of what moves in the water, begun for the frame about to be recorded.
        {
            editor::WaterMovers& movers = physics.water_movers();
            const u32 steps = movers.take_steps();
            wakes.finish(chop_jobs); // (a frame that was not recorded)
            if (wake_starts != movers.starts()) {
                wakes.clear();
                fish.clear();
                wake_starts = movers.starts();
            }
            if (state.render_settings.water && state.render_settings.water_wakes) {
                // (Round the eyes, not ahead of them: looking away and back would lose the finer waves.)
                const double wake_x = state.camera.position.x, wake_z = state.camera.position.z;
                float flow_x = 0.0f, flow_z = 0.0f;
                movers.current(physics.world(), wake_x, wake_z, flow_x, flow_z);
                wakes.begin(wake_x, wake_z, flow_x, flow_z, movers.sources(), steps, chop_jobs);
            } else {
                wakes.clear();
            }
            if (state.render_settings.water) {
                // (The physics' water, for its index, the live water and the swell; what a body is set to have is the
                // scene's: the physics' copy is made anew only when something it uses changes.)
                const auto here = [&](double x, double z) {
                    std::optional<world::WaterHere> w = physics.world().water_at(x, z);
                    if (w && w->water != nullptr) {
                        const auto n = static_cast<usize>(w->water - physics.world().water().data());
                        if (n < state.scene.water.size()) w->water = &state.scene.water[n];
                    }
                    return w;
                };
                fish.update(here, [&state](double x, double z) -> std::optional<double> { return state.scene.terrain.height_at(x, z); },
                            state.camera.position, movers.sources(), movers.giants(), game_delta);
            }
        }
        explosives.update(state, game_delta); // fuses, and what goes off
        walkers.after_step(); // drawn where they walked
        ragdolls.after_step(); // posed by their bones (handed to the animation below)
        if (playing) play.after_step(state.camera, game_delta); // the camera at its eyes
        // A camera rig in use (and shake) over the player's eyes; a cutscene's camera below goes over both.
        if (play.playing()) {
            editor::RigTargets rig_targets;
            if (play.player()) rig_targets.player_feet = play.feet(); // (as drawn: a rig on the player does not jitter against it)
            rig_targets.player_yaw = play.yaw();
            rig_targets.drawn = {&growth.poses(), &cutscenes.poses(), &physics.poses(), &ragdolls.poses(), &walkers.poses(), &swing.poses()};
            rig_targets.physics = &physics.world();
            camera_rigs.apply(state.scene, rig_targets, state.camera, game_delta);
            play.seen_from_outside = camera_rigs.drives();
            // A shaken view is felt in the hands too (felt as it is seen: trauma squared), sent a few
            // times a second while it lasts.
            shake_felt_in -= static_cast<double>(delta);
            if (const float felt = camera_rigs.trauma() * camera_rigs.trauma();
                felt > 0.01f && game_delta > 0.0f && shake_felt_in <= 0.0 && window_focused && !export_frames) {
                shake_felt_in = 0.05;
                (void)editor::rumble_gamepad(state, felt, 0.6f * felt, 0.12f);
            }
        } else {
            camera_rigs.stop();
            play.seen_from_outside = false;
        }
        // (Posed before the step, above; aimed again now at what the step moved: physics, ragdolls,
        // walkers. Over play's eyes and the editor's camera.)
        cutscenes.aim(state.scene);
        cutscenes.apply_camera(state.camera);
        // Photo mode: the player's figure shown (the picture's view has left its eyes).
        if (photo.on() || (large_photo.taking() && large_photo.job().mode.on())) play.seen_from_outside = true;
        if (!(menus.paused() || photo.on() || large_photo.taking()) || export_frames) (void)cutscenes.run_fired(commands); // (a menu over play: events wait)
        // Trigger zones: what each watches found in it or not, and the commands of those that went in or
        // came out run (a menu over play: they wait; play stopped: forgotten, no exits).
        if (!play.playing()) {
            triggers.stop();
        } else if (!menus.paused() && !photo.on()) {
            editor::TriggerWatch watch;
            if (const auto p = play.player()) {
                watch.player = p->position + DVec3{0.0, 0.5 * static_cast<double>(play.settings().body.height), 0.0};
            }
            watch.bodies = &physics.poses();
            watch.drawn = {&growth.poses(), &cutscenes.poses(), &physics.poses(), &ragdolls.poses(), &walkers.poses(), &swing.poses()};
            (void)triggers.update(state.scene, watch, commands, game_delta, keys_may_run);
        }
        checkpoints.update(state); // (a play begun or stopped forgets the last one's)
        (void)editor::respawn_fallen(state); // (fallen out of the world: back at the checkpoint)
        // Use points: the one the player could use now found, and its prompt shown (a menu, photo mode
        // or a cutscene that has the player: none).
        if (!play.playing()) {
            uses.stop();
            game_ui.clear_prompt();
        } else if (menus.paused() || photo.on() || cutscenes.locks_player() || cutscenes.drives_camera()) {
            uses.hide(game_delta);
            game_ui.clear_prompt();
        } else {
            if (!state.scene.uses.empty()) {
                editor::UseWatch use_watch;
                use_watch.eyes = play.eyes();
                const float yaw = degrees_to_radians(play.yaw()), pitch = degrees_to_radians(play.pitch());
                use_watch.forward = {-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
                use_watch.drawn = {&growth.poses(), &cutscenes.poses(), &physics.poses(), &ragdolls.poses(), &walkers.poses(), &swing.poses()};
                use_watch.blocked = use_blocked;
                uses.update(state.scene, use_watch, game_delta);
            } else {
                uses.hide(game_delta);
            }
            if (uses.shown().empty()) {
                game_ui.clear_prompt();
            } else {
                // (The key the player would press: a gamepad's button when the pad was touched last.)
                // (Use with no key on that device: the label alone, not the other device's button.)
                platform::Key shown_key = platform::Key::unknown;
                for (const platform::Key k : key_binds.keys.actions[static_cast<usize>(editor::PlayerAction::use)]) {
                    if (k == platform::Key::unknown || platform::is_pad_key(k) != pad_last) continue;
                    shown_key = k;
                    break;
                }
                // (The game's words changed while it is up: said again in the new ones.)
                const u64 words = state.scene.languages_revision ^ std::hash<std::string>{}(menus.settings().language);
                if (words != prompt_words) game_ui.clear_prompt();
                prompt_words = words;
                game_ui.set_prompt(editor::key_name(shown_key), uses.shown_label());
            }
        }
        play.place_figure(state.scene, walkers); // the player's body, where it stands (third person)
        // (And walking as the player does, if its clips are matched.)
        if (const auto body = play.figure_pose(); body && (body->velocity.x != 0.0f || body->velocity.z != 0.0f)) {
            animation.set_goal(body->entity, editor::AnimationState::goal_of(body->velocity, body->yaw));
        }
        mark(editor::FramePhase::physics);
        // Animation LOD by screen size: the export's image's while it takes frames.
        animation.set_view(editor::to_view(large_photo.taking() ? large_photo.job().camera : state.camera), export_frames          ? cutscene_export.job().height
                                                                : large_photo.taking() ? large_photo.job().height
                                                                                       : window->pixel_height());
        // (Those posed for skin relief alone only while it runs: it needs GPU culling.)
        // (The player's graphics level as the frame lays it: Low draws no skin relief, so poses none for it.)
        {
            render::RenderSettings laid = state.render_settings;
            menus.lay_graphics_now(laid, play.playing(), cutscene_export.taking_frames());
            animation.skin_relief = laid.skin_relief && laid.gpu_culling;
        }
        // Matched characters walk as their walkers are steered (the rest stand).
        for (const auto& [id, walker] : walkers.walkers()) {
            if (walker.phase == editor::WalkerState::Phase::walking) {
                // (As its clips have it: at the scene's size, at their own tempo.)
                animation.set_goal(id, editor::AnimationState::goal_of(editor::WalkerState::clip_velocity(walker), walker.yaw));
            }
        }
        // Those over a nav link leap, drop or climb (their files' clips of those names, or the link's own).
        link_clips.update(state.scene, meshes, walkers, animation);
        // Those reaching: each hand's goal for the pose to come, then its palm where that pose has it.
        hands.update(hands_around, game_delta);
        kicks.update({hands_around, &walkers}, game_delta); // (over a reach: its foot's blows, then its pose)
        (void)editor::sound_kicks(state);
        animation.update(state.scene, meshes, scene_frame.take_for_animation(), game_delta);
        hands.follow(hands_around, game_delta);
        rides.update(rides_around, game_delta); // who rides: the seat where this pose has her shoulder
        // A giant's limbs, bodies where this pose has them (climbed, stood on, pushing).
        {
            const auto played = play.player();
            limbs.update({state.scene, physics, animation, meshes, &growth, &walkers, &hands,
                          played ? played->position : state.camera.position, game_delta});
        }
        // Those riding what hands, rides and limbs just sent (this pose's): drawn on it now, not a
        // frame behind (the player's camera too, unless a cutscene has it).
        if (physics.simulating()) {
            walkers.follow_rides();
            if (playing && !cutscenes.drives_camera()) play.follow_ride(state.camera);
        }
        growth.update(state.scene, physics.simulating(), physics.runs(), game_delta); // drawn at its new size next frame
        pulses.update(state.scene, physics.simulating(), physics.runs(), game_delta);
        footfalls.weather = weather.ground(); // (wet ground gives like mud, lying snow like snow)
        footfalls.update(state.scene, physics, growth, &walkers, &animation, game_delta); // what its steps do to the world
        {
            std::optional<editor::FootprintTrail::Player> walking;
            if (playing) { // (a figure out of sight is far under the ground: its feet are not theirs then)
                const std::optional<editor::PlayState::FigurePose> figure = play.figure_pose();
                walking = editor::FootprintTrail::Player{figure && figure->shown ? figure->entity : 0, play.feet()};
            }
            footprints.set_level(cutscene_export.taking_frames() ? render::GraphicsQuality::high
                                                                : menus.graphics_in_force(play.playing()).value_or(render::GraphicsQuality::high));
            footprints.drawn = {&growth.poses(), &cutscenes.poses(), &physics.poses(), &ragdolls.poses(), &walkers.poses(), &swing.poses()};
            footprints.update(state.scene, &animation, &growth, &footfalls, walking, state.camera.position, footfalls.weather,
                              physics.simulating(), physics.runs(), game_delta); // a person's prints, near the camera
            physics.drips().steps_of(playing && footprints.follows_player() ? play.player_id() : sim::k_no_character);
        }
        {
            const std::vector<editor::PhysicsState::DentMark> dents = physics.take_dents();
            // A textured road's colour multiplies its image: its wear, scars and thrown chunks
            // take their shades from the image's average colour too (white until it is read).
            // Each image is asked for once (not every frame: asking marks it used) and its
            // average kept once read, so a reload or an unload leaves the shades as they were.
            road_tints.clear();
            road_tints_known.clear();
            for (const world::RecipeStep& s : state.scene.recipe.steps) {
                if (!(s.enabled && s.kind == world::RecipeStepKind::path && s.surface != world::PathSurface::plain && s.path.size() >= 2)) continue;
                Vec3 tint{1.0f, 1.0f, 1.0f};
                bool known = true;
                if (!s.road_maps.base_color.empty()) {
                    // (A picture of a road by how it is worn too: its bare surface's colour is what counts.)
                    const editor::RoadImageLook wears = editor::road_image_look(s);
                    const std::string image = s.road_maps.base_color + '\n' + s.road_maps.normal + '\n' + world::road_image_kind_name(wears.kind) + ' ' +
                                              world::road_image_way_name(wears.way) + (wears.flipped ? " flipped" : "");
                    auto seen = road_tints_seen.find(image);
                    if (seen == road_tints_seen.end()) {
                        if (road_tints_seen.size() >= 4096) road_tints_seen.clear(); // (a session's worth of looks tried)
                        const editor::TextureLibrary::MaterialRefs maps = textures.request(s.road_maps);
                        seen = road_tints_seen.emplace(image, RoadTintSeen{maps[0], maps[1]}).first;
                    }
                    RoadTintSeen& t = seen->second;
                    const editor::TextureLibrary::Entry* e = textures.entry(t.ref);
                    const editor::TextureLibrary::Entry* n = textures.entry(t.normal);
                    const bool leans = n != nullptr && n->status == editor::TextureLibrary::Status::ready;
                    const bool settled = n == nullptr || n->status == editor::TextureLibrary::Status::failed || (leans && !n->previewed);
                    if (e != nullptr && e->status == editor::TextureLibrary::Status::ready && !e->previewed) {
                        t.tint = s.surface == world::PathSurface::road ? editor::road_picture(e->summary, leans ? &n->summary : nullptr, wears).color : e->summary.average[0];
                        t.known = settled;
                    } else if (e != nullptr && e->status == editor::TextureLibrary::Status::failed) {
                        t.known = true; // (no image: its colour alone)
                    }
                    tint = t.tint;
                    known = t.known;
                }
                road_tints.push_back(tint);
                road_tints_known.push_back(known ? 1 : 0);
            }
            road_scars.set_tints(road_tints);
            road_wear.set_tints(road_tints, road_tints_known);
            road_scars.update(dents, state.scene.recipe, state.scene.terrain, physics.simulating(), physics.runs(),
                              state.scene.identity());
            if (const auto knocks = physics.take_knocks(); physics.simulating()) road_scars.knock(knocks, state.scene.terrain);
            road_wear.update(state.scene.recipe, state.scene.terrain, terrain_meshes.last_changes(), dents,
                             physics.simulating(), physics.runs(), state.scene.identity(), state.camera.position);
            road_props.update(state.scene.recipe, state.scene.terrain, terrain_meshes.last_changes(), physics.simulating(),
                              state.camera.position, road_props_all ? 0.0 : editor::RoadProps::k_budget_ms);
            // Those near the camera, and near every giant (whoever has limbs that strike), are solid.
            prop_near.clear();
            prop_near.push_back({state.camera.position, editor::RoadBodies::k_near_camera});
            limbs.each_giant([&](const DVec3& at, double height) { prop_near.push_back({at, editor::RoadBodies::reach(height)}); });
            road_bodies.update(state.scene, road_props, prop_near, physics.simulating(), physics.piece_poses());
            road_bodies.update_wires(state.scene, road_props, state.camera.position, physics.piece_poses(), ropes);
            // Scatter under deep dents crushed (rocks and roots along a stomped road); stopping
            // (or a new run or scene) brings it back.
            if (!physics.simulating() || physics.runs() != scatter_crush_runs || state.scene.identity() != scatter_crush_scene) {
                scatter.clear_crush();
                scatter_crush_runs = physics.runs();
                scatter_crush_scene = state.scene.identity();
            }
            if (physics.simulating() && !dents.empty()) {
                std::vector<editor::ScatterPlacer::Crusher> crushers;
                crushers.reserve(dents.size());
                for (const editor::PhysicsState::DentMark& d : dents) crushers.push_back({d.dent, d.x, d.z});
                scatter.crush(crushers);
            }
            water_wake.update(state.scene, dents, footfalls.feet_now(), game_delta, physics.simulating(), physics.runs());
        }
        // Live water in the editor: an edit to a lake or a river moves its water to the new shape, on
        // the editor's clock (the game's stands still while not simulating), then bakes when still.
        water_wake.follow_edits(state.scene, static_cast<double>(delta), physics.simulating(),
                                water_surface_read ? &water_sim_surface : nullptr);
        const auto take_worn = [&] {
            // Ground that slid in the window (each second, and what is left when it is gone):
            // the terrain's from here on.
            if (water_wake.take_worn(worn_ground) && worn_ground.scene == state.scene.identity()) {
                physics.wear_ground(state.scene, worn_ground.x, worn_ground.z, worn_ground.spacing, worn_ground.cells,
                                    worn_ground.delta, worn_ground.i0, worn_ground.j0, worn_ground.i1, worn_ground.j1);
            }
        };
        take_worn();
        if (water_wake.editing()) {
            if (water_wake.ready_to_bake()) {
                // (After an undo the edit's water is let go, not baked: a bake is a new step, and would
                // throw away what can be redone.)
                if (commands.can_redo()) {
                    water_wake.let_go(state.scene);
                } else {
                    (void)commands.execute("settle_water", ai::Json::object(), {});
                }
            }
        } else if (water_wake.settled()) {
            // Still again: it sleeps, and the water it leaves where the scene had none is a lake from now.
            physics.leave_water(state.scene, water_wake.leave(state.scene));
            lakes_filling.add(state.scene, water_wake.take_rising());
            take_worn();
        }
        lakes_filling.update(state.scene, physics, game_delta, physics.simulating(), water_wake.awake());
        river_below.update(state.scene, physics, water_wake, game_delta, physics.simulating());
        hit_targets.update(state.scene, meshes, animation, &growth); // bullets meet this pose next frame
        mark(editor::FramePhase::animation);
        cloth.update(weather.wind(), state.camera.position, game_delta); // drawn as it moved next frame
        hair.update(weather.wind(), state.camera.position, game_delta);  // likewise
        swing.update(weather.wind(), state.camera.position, game_delta);
        {
            // Ropes are kept out of the characters as posed this frame, and of the player walking.
            sim::RopeCapsule walker;
            if (play.playing()) {
                const sim::CharacterDesc& body = play.settings().body;
                const DVec3 feet = play.feet();
                const double round_it = static_cast<double>(body.radius);
                walker.a = {feet.x, feet.y + round_it, feet.z};
                walker.b = {feet.x, feet.y + std::max(static_cast<double>(body.height) - round_it, round_it), feet.z};
                walker.radius = body.radius;
            }
            ropes.set_bodies(hit_targets.shapes(), state.camera.position, play.playing() ? &walker : nullptr);
        }
        {
            const editor::RopeState::Poses* const drawn[] = {&growth.poses(), &cutscenes.poses(), &physics.poses(), &ragdolls.poses(), &walkers.poses(), &swing.poses()};
            ropes.follow_ties(state.scene, drawn);
            const editor::RopeState::Poses* const moved[] = {&physics.poses(), &swing.poses()};
            ropes.set_movers(state.scene, moved, state.camera.position);
        }
        ropes.update(weather.wind(), state.camera.position, game_delta, state.scene.terrain.empty() ? nullptr : &rope_ground);
        mark(editor::FramePhase::cloth);
        editor::event_effects_frame(state, game_delta); // this frame's dust thrown up, running feet
        effects.follow(state.scene, state.scene.untaken_changes());
        particle_seconds += game_delta; // (a frame not drawn: carried to the next)
        effects.update(state.scene, state.camera.position, game_delta,
                       [&state](double x, double z) { return state.scene.terrain.height_at(x, z); });
        {
            const sim::PhysicsWorld& pw = physics.world();
            weather_effects.set_fallen(world::season_of(time_of_day.shown()).fallen);
            weather_effects.update(
                effects, weather.shown(), weather.ground(), weather.wind(), state.camera.position, game_delta,
                [&state](double x, double z) { return state.scene.terrain.height_at(x, z); },
                [&pw](double x, double z) { return editor::WeatherEffects::water_in(pw, x, z); },
                [&pw](double x, double z, double from_y, double distance) {
                    return editor::WeatherEffects::surface_in(pw, x, z, from_y, distance);
                },
                [&pw](const DVec3& p) { return editor::WeatherEffects::sheltered_in(pw, p); });
            if (icicle_scene != state.scene_generation) {
                icicle_scene = state.scene_generation;
                icicles.clear();
            }
            const world::Scene& shown_scene = state.scene;
            icicles.update(
                state.scene.icicles, weather.shown(), weather.ground(), state.camera.position, game_delta,
                [&](double x, double z, double from_y, double distance) { return editor::Icicles::down_in(pw, shown_scene, x, z, from_y, distance); },
                [&](const DVec3& from, double distance) { return editor::Icicles::up_in(pw, shown_scene, from, distance); }, pw.stats().bodies);
            // (Only asked for where it is wanted: a look for the water round the camera.)
            editor::WeatherLens::Camera eye;
            if (state.scene.weather_on_lens > 0.0f) {
                eye.position = state.camera.position;
                eye.forward = rotate(editor::to_view(state.camera).orientation, Vec3{0.0f, 0.0f, -1.0f});
                eye.roof = weather_cover;
                const std::optional<double> level = editor::WeatherEffects::water_in(pw, eye.position.x, eye.position.z);
                eye.under_water = level && eye.position.y < *level && pw.water_reaches(eye.position, *level); // (not in a dry cellar)
            }
            weather_lens.update(state.scene.weather_on_lens, weather.shown(), weather.wind().velocity, eye, game_delta);
        }
        editor::follow_destruction(state); // (the scene's amounts of it: a world opened, an undo)
        editor::follow_run_settings(state);
        fire.update(state, game_delta, weather.wind().velocity, weather.shown() ? editor::WeatherEffects::rain(*weather.shown()) : 0.0f);
        smoke.update(state, game_delta, weather.wind().velocity); // (before what broke is taken)
        break_effects.update(state, game_delta); // dust, chips and sound out of the seams that opened
        editor::event_splashes(effects, state.camera.position); // what went into water (first: a fall goes on, a splash is once)
        // Waterfalls' mist and spray (their own share of the births).
        water_falls.update(effects, water_meshes.met(), water_meshes.version(), state.camera.position, game_delta,
                           {river_below.running() ? std::string_view(river_below.river()) : std::string_view(),
                            [&river_below](usize point) { return river_below.flow_at(point); }});
        // Spray where the breakers' lips land (the highest visible sea with surf; the waterfalls' setting and
        // amount switch it too: it is their kind of water).
        {
            render::WaterBreakers breakers;
            double sea = 0.0;
            if (state.render_settings.water && state.render_settings.water_breakers && water_falls.settings().on && !state.scene.terrain.empty()) {
                bool found = false;
                for (const world::Water& w : state.scene.water) {
                    if (w.kind != world::WaterKind::sea || !w.visible || !(world::swell_scale(w) > 0.0f)) continue;
                    if (!(world::surf_share(w) > 0.0f) || (found && static_cast<double>(w.level) + (w.tide > 0.0f ? tides.metres() : 0.0) <= sea)) continue;
                    found = true;
                    sea = static_cast<double>(w.level) + (w.tide > 0.0f ? tides.metres() : 0.0);
                    breakers = render::water_breakers(world::swell_scale(w), world::surf_share(w) * (1.0f - weather.ground().sea_ice),
                                                      weather.wind().velocity * world::open_sea(weather.ground().sea_ice), water_seconds);
                }
            }
            water_surf.update(effects, [&state](double x, double z) { return state.scene.terrain.height_at(x, z); }, sea, breakers,
                              state.camera.position, game_delta * static_cast<double>(std::min(water_falls.settings().amount, 1.0f)));
            if (state.render_settings.water) giant_waves.spray(effects, state.camera.position, static_cast<double>(game_delta));
        }
        // The pulses' sparkles, stones and dust (after the weather's: they never take its share), sound, shake, swell.
        editor::pulse_world(state);
        mark(editor::FramePhase::effects);
        nav.update(state.scene); // tiles taken and started, searches moved on (bounded)
        mark(editor::FramePhase::nav);
        float outside_shut = 0.0f; // how far the listener is shut in from what sounds outside
        {
            // How sheltered the listener is (editor::WeatherShelter: cover overhead, how near it
            // is, how open the sides are), by the physics' rays against what stands still; the
            // weather heard by it, and the thunder of each new strike.
            const sim::PhysicsWorld& pw = physics.world();
            if (weather.shown() || fire.heard().gain > 0.0f) {
                sim::PhysicsWorld::RayFilter still;
                still.fixed_only = true;
                const editor::WeatherShelter::Found found = weather_shelter.update(
                    [&pw, &still](const DVec3& from, const Vec3& direction, double reach) -> std::optional<double> {
                        const auto hit = pw.raycast(from, direction, reach, still);
                        if (!hit) return std::nullopt;
                        return hit->distance;
                    },
                    state.camera.position, cutscene_export.taking_frames() ? game_delta : static_cast<double>(delta)); // (an export: by its own time)
                outside_shut = found.cover * (1.0f - found.open);
                weather_cover = weather.shown() ? found.cover : 0.0f;
                if (weather.shown()) {
                    audio.set_weather(&*weather.shown(), weather.ground(), weather.wind().velocity, found.cover,
                                      found.roof_near, found.open);
                    // (Asked for each frame, with no storms too: those on their way still arrive.)
                    std::array<world::StormCell, world::k_storm_cells> cells{};
                    const std::size_t n = weather.shown()->storms > 0.0f
                                              ? world::storm_cells(*weather.shown(), state.camera.position.x,
                                                                   state.camera.position.z, weather.storm_offset(),
                                                                   weather.time(), cells)
                                              : 0;
                    audio.thunder(std::span<const world::StormCell>(cells.data(), n), static_cast<double>(delta),
                                  found.cover, found.open);
                }
            } else {
                weather_shelter.reset();
                weather_cover = 0.0f;
            }
            if (!weather.shown()) {
                audio.set_weather(nullptr, weather.ground());
                audio.thunder({}, static_cast<double>(delta)); // (those already on their way still arrive)
            }
        }
        {
            // The water heard round the camera (as the physics has it: the sea with its swell).
            const sim::PhysicsWorld& pw = physics.world();
            const Vec3 wind_v = weather.wind().velocity;
            const float wind = std::sqrt(wind_v.x * wind_v.x + wind_v.z * wind_v.z);
            editor::WaterHeard heard = water_hearing.update(
                [&pw](double x, double z) { return pw.water_at(x, z); },
                [&state](double x, double z) { return state.scene.terrain.height_at(x, z); }, state.camera.position,
                wind, [&pw, &state](double level) { return pw.water_reaches(state.camera.position, level); }, 2,
                weather.ground().ice, weather.ground().sea_ice);
            if (water_wake.awake()) {
                // Water pouring into a hole, over a lip: heard with the rivers, from where it runs white.
                editor::hear_rush(heard, state.camera.position, water_wake.rush().at, water_wake.rush().loud);
            }
            if (const editor::GiantWaves::Roar roar = giant_waves.roar(state.camera.position); roar.loud > 0.0f) {
                editor::hear_rush(heard, state.camera.position, roar.at, roar.loud);
            }
            audio.set_water(heard);
            audio.set_fire(fire.heard().gain * (1.0f - 0.9f * outside_shut * fire.heard().outside), fire.heard().direction, fire.heard().spread);
        }
        // The scene's sound emitters (heard through walls) and the reverb zone the camera is in.
        if (!play.playing()) audio.clear_emitter_overrides(); // (a game's play_sound_emitter lasts its play)
        audio.set_soundscape(state.scene, &physics, state.camera.position, [&](u64 id) -> std::optional<DVec3> {
            if (const world::Transform* t = editor::drawn_pose(cutscenes.drawn_poses, id)) return t->position;
            if (const world::Entity* e = state.scene.find(id)) return e->transform.position;
            return std::nullopt;
        });
        audio.update(state.camera, delta); // heard from the camera (where the player's eyes are in play)
        mark(editor::FramePhase::audio);
        // The game's text in the player's language (made again only when the languages or the pick change).
        translations.update(state.scene, state.scene_generation, menus.settings().language, game_ui.values);
        game_ui.follow_fonts(state.scene, state.scene_generation);
        game_ui.follow_language(translations, state.scene);
        // The game's UI from this frame's camera (the player's eyes, in play): markers meet the scene drawn.
        game_ui.update(state, delta, static_cast<float>(window->pixel_width()),
                       static_cast<float>(window->pixel_height())); // (counted with the panels)
        mark(editor::FramePhase::ui);
        // (Only a plain window's size is the one to open with next time.)
        if (state.game_mode && !menus.settings().fullscreen && !window->fullscreen() && !window->maximized())
            menus.note_window(window->point_width(), window->point_height());
        // (Not behind a minimised window: its screen and size are looked at again once it is restored.)
        if (!unseen_wanted && window->take_resized()) {
            swap_chain->resize(window->pixel_width(), window->pixel_height());
        }
        // HDR output as the setting asks, and the screen looked at again once a second (the
        // window may have moved to another, or HDR been switched in Windows): the back
        // buffers are made again only when what they should be changes.
        if (!unseen_wanted) swap_chain->set_hdr(state.render_settings.hdr_output);
        if (const auto now = std::chrono::steady_clock::now(); !unseen_wanted && now - display_checked >= std::chrono::seconds(1)) {
            display_checked = now;
            swap_chain->refresh_display();
            state.display = swap_chain->display();
        }
        rhi::CommandList* cmd = unseen_wanted ? nullptr : device->begin_frame(swap_chain.get());
        // A frame nobody sees (minimised and driven, or the swap chain unusable after a failed
        // resize): drawn into an image of its own, so the world goes on streaming in, time passes
        // and commands that wait on frames are answered. Paced here, with no screen to wait for.
        bool unseen = false;
        if (cmd == nullptr) {
            if (device->device_lost()) {
                log_error("editor", "the GPU device was lost; closing");
                return 1;
            }
            window->wait_events(16);
            mark(editor::FramePhase::tail); // (the pacing's wait, as the null device's)
            if (!unseen_wanted) {
                // With --frames a swap chain that stays broken fails the run, as it did when its
                // frames were skipped: a run that showed nothing is no pass.
                // (The swap chain: tried again at the current size, each frame until it takes.)
                swap_chain->resize(window->pixel_width(), window->pixel_height());
                if (options.max_frames != 0) {
                    if (++skipped_in_a_row > k_max_skipped_frames) {
                        log_error("editor", "--frames: frames keep failing to draw; giving up");
                        return 1;
                    }
                    continue; // (none drawn unseen in its place: the run's count is of frames shown)
                }
            }
            const u32 width = window->pixel_width(), height = window->pixel_height();
            if (width != 0 && height != 0 && (!unseen_image.valid() || unseen_width != width || unseen_height != height)) {
                if (unseen_image.valid()) device->destroy(unseen_image);
                rhi::TextureDesc desc;
                desc.width = width;
                desc.height = height;
                desc.format = rhi::Format::rgba8_srgb;
                desc.usage = rhi::TextureUsage::render_target;
                desc.name = "unseen frame";
                unseen_image = device->create_texture(desc);
                unseen_width = width;
                unseen_height = height;
            }
            cmd = unseen_image.valid() && width != 0 && height != 0 ? device->begin_frame(nullptr) : nullptr;
            if (cmd == nullptr) {
                // (No image to draw into either: said once, tried again each turn.)
                if (!unseen_failed) log_warning("editor", "an unseen frame could not be drawn (no image for it); trying on");
                unseen_failed = true;
                if (unseen_wanted && options.max_frames != 0 && ++skipped_in_a_row > k_max_skipped_frames) {
                    log_error("editor", "--frames: frames keep failing to draw; giving up");
                    return 1;
                }
                mark(editor::FramePhase::tail);
                continue;
            }
            unseen_failed = false;
            unseen = true;
            ++state.unseen_frames;
        }
        mark(editor::FramePhase::begin_frame);
        if (unseen != was_unseen) {
            log_info("editor", unseen ? (unseen_wanted ? "the window is minimised: frames go on unseen while the editor is driven"
                                                       : "the window cannot be drawn to: frames go on unseen until it can")
                                      : "drawing to the window again");
            was_unseen = unseen;
            if (!unseen && unseen_image.valid()) {
                device->destroy(unseen_image);
                unseen_image = {};
            }
        }
        // An export's frame: the scene into its image (the panels on the window alone); while it takes
        // frames but this one is not drawn for it, the scene is not drawn at all.
        // A pre-roll or settle frame is drawn there too, not captured (what the renderer streams and
        // steps goes on).
        const bool export_frame = cutscene_export.capturing();
        still_of_it(); // (what this very frame's keys, panels and commands did too)
        const bool export_drawn = export_frame || cutscene_export.drawn_not_captured();
        const rhi::TextureHandle window_image = unseen ? unseen_image : swap_chain->current_texture();
        record_frame(*cmd,
                     export_drawn             ? export_image.target()
                     : export_step            ? rhi::TextureHandle{}
                     : large_photo.taking() ? large_photo.target()
                                              : window_image,
                     window_image);
        large_photo.drawn(*cmd);
        if (export_frame) {
            // (Its copy into a readback buffer recorded in this frame; read on a later one, handed to a worker.)
            export_image.list = cmd;
            cutscene_export.frame_drawn();
            export_image.list = nullptr;
        }
        device->end_frame();
        // (Said once, whatever was drawn before it: a screenshot's frame counts with the device too.)
        if (!first_frame_said) {
            first_frame_said = true;
            log_info("editor", "first frame drawn");
        }
        mark(editor::FramePhase::end_frame);
        // After the frame's cells were built from the scene: loads and
        // unloads world cells (what joins the scene draws next frame).
        {
            // (Behind a game's loading screen and round a view that jumped, cells read are put in the scene
            // whole frames' worth at once.)
            const u32 a_frame = world_streaming.settings.entities_per_frame;
            const u32 at_once = world_streaming.settings.reads_in_flight;
            const u32 readers = world_streaming.settings.more_readers;
            if ((state.menus != nullptr && state.menus->loading().on) || view_jump.on() || cutscene_export.settled_last_frame() || large_photo.taking()) {
                world_streaming.settings.entities_per_frame = std::max(a_frame, editor::k_loading_entities_per_frame);
                world_streaming.settings.reads_in_flight = std::max(at_once, editor::k_loading_reads_in_flight);
                world_streaming.settings.more_readers = std::max(readers, editor::MoreWorkers::for_loading());
            }
            // (What play moved stays, wherever the camera goes: the outside goes on while you are deep in a dungeon.)
            if (world_streaming.unloads_next()) {
                const editor::LiveSource live[] = {{&physics.poses(), false}, {&walkers.poses(), true}, {&ragdolls.poses(), true}};
                editor::live_cells(state.scene, live, &physics.piece_poses(), live_cells_now,
                                   [&physics](world::EntityId id) { return physics.as_kept(id); });
                live_places.clear();
                for (const editor::Explosives::Charge& c : explosives.charges()) live_places.push_back({c.on, c.at});
                for (const editor::FireState::Spot& s : fire.spots()) {
                    if (s.lit) live_places.push_back({s.entity, s.at});
                }
                editor::hold_places(state.scene, live_places, live_cells_now);
                world_streaming.set_held(live_cells_now);
            }
            // (What has grown is seen from as far as its size now takes it.)
            world_streaming.set_seen_more(
                growth.seen_more(state.scene, world_streaming.seen_from, editor::k_seen_far_least, world::k_max_seen_far));
            world_streaming.update(state.scene, state.scene_generation,
                                   large_photo.taking() ? large_photo.job().camera.position : state.camera.position, scene_frame);
            world_streaming.settings.entities_per_frame = a_frame;
            world_streaming.settings.reads_in_flight = at_once;
            world_streaming.settings.more_readers = readers;
        }
        mark(editor::FramePhase::streaming);
        if (state.selected != 0 && state.scene.find(state.selected) == nullptr) {
            state.selected = 0;
        }
        frame_info.ui_draw_calls = device->last_frame_stats().ui_draws;
        frame_wait_ms = device->last_frame_stats().wait_ms;
        frame_release_ms = device->last_frame_stats().release_ms;
        skipped_in_a_row = 0;
        if (pace_null && !unseen) { // (an unseen frame waited already)
            window->wait_events(16);
        }

        ++report_frames;
        const auto now = clock::now();
        const double seconds = std::chrono::duration<double>(now - report_start).count();
        if (seconds >= 5.0) {
            const double ms = 1000.0 * seconds / static_cast<double>(report_frames);
            log_info("editor", "frame time " + std::to_string(ms) + " ms");
            device->validation_errors(); // logs new ones now and empties the queue
            report_start = now;
            report_frames = 0;
        }
        if (options.max_frames != 0 && device->frames_completed() >= options.max_frames) {
            break;
        }
        mark(editor::FramePhase::tail);
    }

    menus.store(); // (a game: its settings as they are now, the window's size with them)
    // Gone from the screen as it is closed. (A driver that has just compiled every shader, as on a
    // first start, held the device's end up for 23 s, the window standing there answering nothing.)
    window->hide();
    device->wait_idle();
    large_photo.finish(photo_writer); // (one drawn already is kept)
    if (unseen_image.valid()) device->destroy(unseen_image);
    log_info("editor", "rendered " + std::to_string(device->frames_completed()) + " frames");
    const u32 validation_errors = device->validation_errors();
    swap_chain.reset(); // swap chains go before their device
    if (validation_errors > 0) {
        log_error("editor", std::to_string(validation_errors) + " GPU validation errors");
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(utf8_args(argc, argv), options)) {
        return 2;
    }
    try {
        if (!take_packaged_game(options)) {
            return 1;
        }
    } catch (const std::exception& error) {
        log_error("game", std::string("game.json beside the program: ") + error.what());
        return 1;
    }
    if (!options.player_settings.empty() && options.game.empty()) {
        log_error("editor", "--player-settings is a game's (--game, or a packaged game): the editor keeps no settings");
        return 2;
    }
    return run(options);
}
