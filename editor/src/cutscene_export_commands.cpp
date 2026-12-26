// The export commands (timeline piece 3): export_cutscene renders a cutscene
// to disk at a fixed frame rate (cutscene_export.h), get_export_state
// reports it, cancel_export stops it. View state: nothing is undoable.
#include "asset_files.h"
#include "audio_state.h"
#include "cutscene_export.h"
#include "large_photo.h"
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
    j["preroll"] = job.preroll;
    j["prerolled"] = e.prerolled(); // (of preroll_frames: steps before frame 0)
    j["preroll_frames"] = e.preroll_frames();
    j["settle"] = job.settle;
    j["settle_waits"] = e.settle_waits();
    j["settle_gave_up"] = e.settle_gave_up();
    j["settle_stuck"] = e.settle_stuck(); // (busy taken as never coming: frames settle on what is more)
    j["held"] = e.held();
    j["readbacks"] = e.readbacks_in_flight(); // (captured on the GPU, not yet read back)
    j["frames_kept"] = job.png ? "png" : "none";
    j["supersampling"] = job.supersampling;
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
    if (state.large_photo != nullptr && state.large_photo->running()) {
        return CommandResult::failure("a picture is being taken (get_photo_mode `taking`; take_photo `cancel` gives it up)");
    }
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
    job.preroll = args.value("preroll", 0.0);
    if (!std::isfinite(job.preroll) || job.preroll < 0.0 || job.preroll > k_export_most_preroll) {
        return CommandResult::failure("preroll must be from 0 to 10 seconds");
    }
    job.settle = args.value("settle", true);
    job.supersampling = args.value("supersampling", state.render_settings.supersampling);
    if (!std::isfinite(job.supersampling) || job.supersampling < 1.0f || job.supersampling > 2.0f) {
        return CommandResult::failure("supersampling must be from 1 to 2");
    }
    // ffmpeg looked for once, now (a few file checks along PATH): the frames piped to it when it is there.
    if (job.video) job.ffmpeg = exporter.ffmpeg();
    const std::string frames = args.value("frames", job.video && !job.ffmpeg.empty() ? "none" : "png");
    job.png = frames == "png";
    if (!job.png && !job.video) return CommandResult::failure("frames \"none\" needs video: nothing would be kept (frames \"png\" keeps them)");
    if (!job.png && job.ffmpeg.empty()) {
        return CommandResult::failure("frames \"none\" pipes them to ffmpeg, which is not on PATH (frames \"png\" keeps them, for a video made later)");
    }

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
    // Room on the disk for it (about), and a little spare.
    const u64 needed = export_bytes_needed(job.width, job.height, export_frame_count(job.from, job.to, job.fps), job.fps, job.png, job.video);
    if (const fs::space_info space = fs::space(job.folder, ec); !ec && space.available < needed + k_export_spare_bytes) {
        return CommandResult::failure("not enough room on the disk: about " + std::to_string((needed + k_export_spare_bytes) >> 20) +
                                      " MB needed, " + std::to_string(space.available >> 20) + " MB free (a smaller size, fewer "
                                      "seconds, or frames \"none\" with ffmpeg take less)");
    }
    // Not someone's other files: a new or empty folder (marked as an export's now), or one an export made.
    if (const std::string bad = claim_export_folder(job.folder); !bad.empty()) return CommandResult::failure(bad);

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
         "drawn at `supersampling` (1 to 2; default the render settings'), into `folder` (a path inside the "
         "working folder, '/' between parts; default exports/<name>; made if need be; it must be new, empty "
         "or one an export made, which holds .giant_export: its old frames are cleared): sound.wav (its sounds "
         "and lines mixed at their times, 48 kHz stereo: each heard from where its camera is then, late and "
         "quieter by distance and panned, no echoes; also those made before `from` still sounding; softly "
         "limited below full scale) and, with `video` (default true) and ffmpeg on PATH, <name>.mp4 (H.264 "
         "yuv420p crf 18 tagged BT.709, AAC). `frames`: \"none\" (the default with ffmpeg and video) pipes "
         "each frame's pixels straight into ffmpeg, no image files; \"png\" (the default without ffmpeg) "
         "writes frame_000000.png on (the scene alone: no panels, gizmos or game UI), then makes the video of "
         "them. It runs over many frames: each moves the cutscene and the game's time on by exactly one "
         "frame's step, runs the events it passed, draws it, and hands its pixels to a worker (at most 3 "
         "frames held: the export waits for the workers, nothing is dropped). `preroll` (0 to 10 s, default 0) "
         "runs the game that long at fixed 1/fps steps before the first frame, the cutscene held at `from` "
         "(its camera there, no events fired, nothing written), so cloth, hair, particles, physics and water "
         "come to rest; it begins once the world at `from` is in. `settle` (default true) holds each frame still "
         "(time 0) while streaming near the camera is still busy (tiles, plants, voxel bricks and their light, "
         "textures changing; not the far ground), at most 120 loop frames a frame, the world streaming at "
         "loading rates meanwhile (taken as it is once it stops dropping: settle_gave_up, settle_stuck). "
         "Settled frames have had more frames of the voxel light gathering over them than live ones (their "
         "noise may differ frame to frame). Meanwhile the player and the "
         "editor camera are held, the speakers silent, and step_cutscene and the cutscene edits refused; "
         "stop_cutscene, play_cutscene or another scene fails it. Refused when the disk lacks room for it. "
         "Without ffmpeg the frames and sound.wav are left and `ffmpeg` is false. Writes files: not undoable. "
         "Follow it with get_export_state; cancel_export stops it. Returns get_export_state.",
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
                {"video", {{"type", "boolean"}, {"description", "Make an .mp4 with ffmpeg when it is on PATH. Default true."}}},
                {"preroll", {{"type", "number"}, {"minimum", 0}, {"maximum", k_export_most_preroll},
                             {"description", "Seconds the game runs at 1/fps steps before the first frame, the cutscene held at `from`. Default 0."}}},
                {"settle", {{"type", "boolean"},
                            {"description", "Hold each frame until streaming near the camera is done (120 loop frames at most). Default true."}}},
                {"frames", {{"enum", {"none", "png"}},
                            {"description", "none: piped to ffmpeg, no image files (default with ffmpeg); png: each kept as a PNG."}}},
                {"supersampling", {{"type", "number"}, {"minimum", 1}, {"maximum", 2},
                                   {"description", "Drawn this many times the size each way and averaged down. Default the render settings'."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) { return export_cutscene(state, args); }});

    add(registry,
        {"get_export_state",
         "The cutscene export under way or last made: `exporting`, `phase` (idle, frames: taking them; "
         "finishing: writing what is left, then ffmpeg; done, failed, cancelled), `name`, `folder` (as given) "
         "and `path`, `fps`, `width`, `height`, `from`, `to`, `frame` of `frames` taken, `written` (PNGs on "
         "disk, or frames fed to ffmpeg), `frames_kept` (png or none), `supersampling`, `sound_written`, "
         "`sounds` in the track and `sounds_missing` (not loaded, or their entity gone), `waits` (frames held "
         "still for a free readback or worker, or while the folder is readied) and `world_waits` (for the world "
         "round a camera cut), `preroll` (seconds asked), `prerolled` of `preroll_frames` (its steps), `settle`, "
         "`settle_waits` (loop frames held for streaming near the camera: each frame is drawn once first, then "
         "held while it still comes in), `settle_gave_up` (frames taken still busy: it stopped dropping for 8 "
         "loop frames, or 120 passed) and `settle_stuck` (what was left busy over 3 such frames in a row, taken "
         "as never coming: frames after settle on what is more; 0: none), `held` (frames read, not yet written; 3 at most), `readbacks` (frames drawn whose "
         "pixels are still on their way back from the GPU; 3 at most, 0 once it ended or stopped), `video` (not_yet, no_ffmpeg, running, made, failed, off), `ffmpeg` "
         "(found: true or false; null before it is looked for), `video_path` once made and `last_error`.",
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
