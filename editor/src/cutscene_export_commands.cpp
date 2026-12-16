// The export commands (timeline piece 3): export_cutscene renders a cutscene
// to disk at a fixed frame rate (cutscene_export.h), get_export_state
// reports it, cancel_export stops it. View state: nothing is undoable.
#include "asset_files.h"
#include "audio_state.h"
#include "cutscene_export.h"
#include "cutscene_state.h"
#include "editor_commands.h"
#include "growth_state.h"

#include "giant/core/assert.h"
#include "giant/core/text.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

namespace fs = std::filesystem;
using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "export command could not be registered");
}

CommandResult no_export() { return CommandResult::failure("cutscenes cannot be exported here"); }

Json export_json(const CutsceneExport& e) {
    Json j = {{"exporting", e.running()}, {"phase", CutsceneExport::to_string(e.phase())}};
    if (e.phase() == CutsceneExport::Phase::idle) return j;
    const ExportJob& job = e.job();
    j["name"] = job.cutscene;
    j["folder"] = job.folder_shown;
    j["path"] = path_to_utf8(job.folder);
    j["fps"] = job.fps;
    j["width"] = job.width;
    j["height"] = job.height;
    j["from"] = job.from;
    j["to"] = job.to;
    j["frame"] = e.taken();
    j["frames"] = e.frames();
    j["written"] = e.written();
    j["sound_written"] = e.sound_written();
    j["sounds"] = job.voices.size();
    j["sounds_missing"] = job.sounds_missing;
    j["waits"] = e.waits();
    j["world_waits"] = e.world_waits();
    j["held"] = e.held();
    j["video"] = CutsceneExport::to_string(e.video());
    switch (e.video()) {
    case CutsceneExport::Video::missing: j["ffmpeg"] = false; break;
    case CutsceneExport::Video::running:
    case CutsceneExport::Video::made:
    case CutsceneExport::Video::failed: j["ffmpeg"] = true; break;
    case CutsceneExport::Video::not_yet:
    case CutsceneExport::Video::off: j["ffmpeg"] = nullptr; break;
    }
    if (e.video() == CutsceneExport::Video::made) j["video_path"] = path_to_utf8(e.video_path());
    if (!e.last_error().empty()) j["last_error"] = e.last_error();
    return j;
}

CommandResult export_cutscene(EditorState& state, const Json& args) {
    if (state.cutscene_export == nullptr || state.export_frames == nullptr || state.cutscenes == nullptr) return no_export();
    CutsceneExport& exporter = *state.cutscene_export;
    exporter.poll();
    if (exporter.running()) return CommandResult::failure("an export is under way (cancel_export stops it)");
    const std::string name = args["name"].get<std::string>();
    const auto found = std::find_if(state.scene.cutscenes.begin(), state.scene.cutscenes.end(),
                                    [&](const world::Cutscene& c) { return c.name == name; });
    if (found == state.scene.cutscenes.end()) {
        return CommandResult::failure("the scene has no cutscene named \"" + name + "\" (get_cutscenes lists them)");
    }
    const world::Cutscene& c = *found;

    ExportJob job;
    job.cutscene = name;
    job.fps = args.value("fps", 30u);
    if (std::find(k_export_frame_rates.begin(), k_export_frame_rates.end(), job.fps) == k_export_frame_rates.end()) {
        return CommandResult::failure("fps must be 24, 30 or 60");
    }
    job.from = args.value("from", 0.0);
    job.to = args.value("to", c.seconds);
    if (!std::isfinite(job.from) || !std::isfinite(job.to) || job.from < 0.0 || job.to > c.seconds || !(job.from < job.to)) {
        return CommandResult::failure("from and to must be within its seconds (0 to " + std::to_string(c.seconds) +
                                      "), from before to");
    }
    if (args.contains("width") != args.contains("height")) return CommandResult::failure("give width and height together (or neither)");
    if (args.contains("width")) {
        job.width = args["width"].get<u32>();
        job.height = args["height"].get<u32>();
    } else if (state.window != nullptr && state.window->pixel_width() > 0 && state.window->pixel_height() > 0) {
        // The view's size (each made even).
        job.width = std::min(state.window->pixel_width() & ~1u, k_export_widest);
        job.height = std::min(state.window->pixel_height() & ~1u, k_export_tallest);
    } else {
        job.width = 1280;
        job.height = 720;
    }
    if (const std::string bad = check_export_size(job.width, job.height); !bad.empty()) return CommandResult::failure(bad);
    job.video = args.value("video", true);

    // Where: a folder inside the working folder (as given, and as it is on the disk: no link out of it).
    job.folder_shown = args.value("folder", "exports/" + export_file_stem(name));
    if (const std::string bad = check_export_folder(job.folder_shown); !bad.empty()) return CommandResult::failure(bad);
    std::error_code ec;
    const fs::path root = fs::current_path(ec);
    if (ec) return CommandResult::failure("the working folder cannot be read");
    const fs::path folder = root / path_from_utf8(job.folder_shown);
    // (Looked at before it is made too: a link in what is there already must not lead the making elsewhere.)
    if (!path_under(folder, root).has_value()) {
        return CommandResult::failure("'" + job.folder_shown + "' is not in the working folder (a link leads out of it)");
    }
    fs::create_directories(folder, ec);
    if (ec || !fs::is_directory(folder, ec)) return CommandResult::failure("could not make the folder " + path_to_utf8(folder));
    if (!path_under(folder, root).has_value()) {
        return CommandResult::failure("'" + job.folder_shown + "' is not in the working folder (a link leads out of it)");
    }
    job.folder = fs::weakly_canonical(folder, ec);
    if (ec) job.folder = folder;
    if (path_to_utf8(job.folder).find('%') != std::string::npos) {
        return CommandResult::failure("the folder's whole path must not have % in it (ffmpeg reads it as the frames' pattern)");
    }

    // The sound track's voices, from the sounds loaded and where the cutscene has everyone.
    SoundtrackSource source;
    if (state.audio != nullptr) {
        AudioState& audio = *state.audio;
        source.sound = [&audio](const std::string& sound) -> std::shared_ptr<const audio::Sound> {
            const std::optional<audio::SoundId> id = audio.find(sound);
            return id ? audio.mixer().shared_sound(*id) : nullptr;
        };
        source.voice_pitch = audio.voice_pitch;
    }
    if (state.growth != nullptr) {
        GrowthState& growth = *state.growth;
        source.size = [&growth](world::EntityId id) { return growth.size(id); };
    }
    source.listener = state.camera.position;
    source.listener_yaw = state.camera.yaw_degrees;
    job.voices = soundtrack_voices(c, state.scene, job.from, job.to, source, &job.sounds_missing);

    // Played from `from`: not skippable, the player held; its time moved by the export from here on.
    if (const std::string error = state.cutscenes->play(state.scene, name, job.from, 1.0f, true, false); !error.empty()) {
        return CommandResult::failure(error);
    }
    state.cutscenes->apply_camera(state.camera);
    job.serial = state.cutscenes->serial();
    if (const std::string error = exporter.start(std::move(job), *state.export_frames); !error.empty()) {
        state.cutscenes->cancel();
        state.cutscenes->apply_camera(state.camera);
        return CommandResult::failure(error);
    }
    return CommandResult::success(export_json(exporter));
}

} // namespace

void register_export_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"export_cutscene",
         "Renders one of the scene's cutscenes (`name`) to disk at a fixed frame rate, the same whatever the "
         "editor's own: `fps` 24, 30 or 60 (default 30), from `from` to `to` seconds (default all of it), "
         "`width` x `height` pixels (both or neither; even, 16 x 16 to 7680 x 4320; default the view's size), "
         "into `folder` (a path inside the working folder, '/' between parts; default exports/<name>; made if "
         "need be): frame_000000.png on (the scene alone: no panels, gizmos or game UI), sound.wav (its sounds "
         "and lines mixed at their times, 48 kHz stereo: each heard from where its camera is then, late and "
         "quieter by distance and panned, no echoes) and, with `video` (default true) and ffmpeg on PATH, "
         "<name>.mp4 (H.264 yuv420p crf 18, AAC). It runs over many frames: each moves the cutscene and the "
         "game's time on by exactly one frame's step, draws it, and hands its pixels to a worker that writes "
         "the PNG (at most 3 frames held: the export waits for the workers, nothing is dropped). Meanwhile "
         "the player and the editor camera are held, the speakers silent; stop_cutscene or another scene "
         "fails it. Without ffmpeg the frames and sound.wav are left and `ffmpeg` is false. Follow it with "
         "get_export_state; cancel_export stops it. Returns get_export_state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_name_bytes}}},
                {"folder", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024},
                            {"description", "Inside the working folder, e.g. exports/intro. Default exports/<name>."}}},
                {"fps", {{"enum", {24, 30, 60}}, {"description", "Frames a second. Default 30."}}},
                {"width", {{"type", "integer"}, {"minimum", k_export_least_side}, {"maximum", k_export_widest}}},
                {"height", {{"type", "integer"}, {"minimum", k_export_least_side}, {"maximum", k_export_tallest}}},
                {"from", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_cutscene_seconds}}},
                {"to", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_cutscene_seconds}}},
                {"video", {{"type", "boolean"}, {"description", "Make an .mp4 with ffmpeg when it is on PATH. Default true."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) { return export_cutscene(state, args); }});

    add(registry,
        {"get_export_state",
         "The cutscene export under way or last made: `exporting`, `phase` (idle, frames: taking them; "
         "finishing: writing what is left, then ffmpeg; done, failed, cancelled), `name`, `folder` (as given) "
         "and `path`, `fps`, `width`, `height`, `from`, `to`, `frame` of `frames` taken, `written` (PNGs on "
         "disk), `sound_written`, `sounds` in the track and `sounds_missing` (not loaded, or their entity "
         "gone), `waits` (frames held still for the workers) and `world_waits` (for the world round a camera "
         "cut), `held` (frames read, not yet written; 3 at most), `video` (not_yet, no_ffmpeg, running, made, "
         "failed, off), `ffmpeg` (found: true or false; null before it is looked for), `video_path` once made "
         "and `last_error`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.cutscene_export == nullptr) return no_export();
             state.cutscene_export->poll();
             return CommandResult::success(export_json(*state.cutscene_export));
         }});

    add(registry,
        {"cancel_export",
         "Stops the cutscene export under way (its cutscene stopped and the view handed back, ffmpeg killed); "
         "what it wrote stays. Returns `cancelled` (false: none was under way) and get_export_state.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext&) {
             if (state.cutscene_export == nullptr) return no_export();
             CutsceneExport& exporter = *state.cutscene_export;
             const bool was = exporter.running();
             exporter.cancel(state.cutscenes);
             if (state.cutscenes != nullptr) state.cutscenes->apply_camera(state.camera);
             Json out = export_json(exporter);
             out["cancelled"] = was;
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
