// set_photo_mode, get_photo_mode, take_photo: photo mode while the world is
// played (photo_mode.h).
#include "asset_thumbnails.h"
#include "cutscene_export.h"
#include "cutscene_state.h"
#include "cutscene_state.h"
#include "editor_commands.h"
#include "game_ui.h"
#include "game_menus.h"
#include "game_saves.h"
#include "large_photo.h"
#include "photo_mode.h"
#include "play_state.h"

#include "giant/core/assert.h"
#include "giant/core/image.h"
#include "giant/core/jobs.h"
#include "giant/core/log.h"
#include "giant/core/png.h"
#include "giant/core/text.h"
#include "giant/render/renderer.h"
#include "giant/rhi/rhi.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a photo command is registered twice");
}

Json number(double lo, double hi, const char* description) {
    return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", description}};
}

Json report(const EditorState& state) {
    const PhotoMode& photo = *state.photo;
    Json out{{"on", photo.on()}, {"pictures", photo.pictures()},
             {"writing", state.photo_writer != nullptr ? state.photo_writer->waiting() : 0u},
             {"folder", path_to_utf8(state.photo_folder)}};
    if (const LargePhoto* large = state.large_photo; large != nullptr) {
        if (large->running()) {
            out["taking"] = {{"name", path_to_utf8(large->job().path.filename())}, {"width", large->job().width}, {"height", large->job().height},
                             {"frames", large->frames()}};
        }
        if (!large->last_error().empty()) out["last_error"] = large->last_error();
    }
    out["size"] = photo.shot().size;
    if (!photo.on()) return out;
    const PhotoShot& s = photo.shot();
    out["position"] = {s.position.x, s.position.y, s.position.z};
    out["yaw"] = s.yaw;
    out["pitch"] = s.pitch;
    out["tilt"] = s.tilt;
    out["fov"] = s.fov;
    out["focus"] = s.focus > 0.0f ? Json(s.focus) : Json(nullptr);
    out["focus_blur"] = s.focus_blur;
    out["hide_ui"] = s.hide_ui;
    out["reach"] = photo.reach();
    out["from"] = {photo.anchor().x, photo.anchor().y, photo.anchor().z};
    return out;
}

// Why photo mode cannot begin now; empty: it can.
std::string begin_refusal(const EditorState& state) {
    if (state.photo == nullptr) return "photo mode is not available here";
    if (state.play == nullptr || !state.play->playing()) return "not playing (photo mode stops a game being played)";
    if (state.menus != nullptr && state.menus->menu() != GameMenus::Menu::none) return "a menu is open";
    if (state.cutscenes != nullptr && state.cutscenes->drives_camera()) return "a cutscene has the view";
    return {};
}

bool safe_name(const std::string& name) {
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

std::string size_text(u32 width, u32 height) { return std::to_string(width) + " x " + std::to_string(height); }

// The scale a picture asked for at `asked` can be taken at now (the largest the card has room for).
u32 scale_now(const EditorState& state, u32 asked) {
    const u32 width = state.window->pixel_width(), height = state.window->pixel_height();
    if (asked <= 1 || state.large_photo == nullptr) return 1;
    return photo_scale_that_fits(asked, width, height, state.renderer != nullptr ? state.renderer->target_bytes(width, height) : 0,
                                 state.device != nullptr ? state.device->video_memory() : rhi::VideoMemory{});
}

// The picture as a PNG at `path`. False: it could not be encoded or written (nothing half written is left).
bool write_picture(const std::filesystem::path& path, u32 width, u32 height, const std::vector<u8>& pixels) {
    const std::string png = encode_png_rgba(width, height, pixels);
    if (png.empty()) return false;
    std::ofstream file(path, std::ios::binary);
    file.write(png.data(), static_cast<std::streamsize>(png.size()));
    file.close();
    if (file) return true;
    std::error_code error;
    std::filesystem::remove(path, error);
    return false;
}

} // namespace

struct PhotoWriter::Inner {
    JobSystem jobs{1};
    WaitGroup group;
    std::atomic<u32> waiting{0};
    std::atomic<u32> fitted{0};
};

PhotoWriter::PhotoWriter() : m(std::make_unique<Inner>()) {}
PhotoWriter::~PhotoWriter() { m->jobs.wait(m->group); }
void PhotoWriter::wait() { m->jobs.wait(m->group); }
u32 PhotoWriter::waiting() const { return m->waiting.load(); }
void PhotoWriter::write(std::filesystem::path path, u32 width, u32 height, std::vector<u8> pixels) {
    m->waiting.fetch_add(1);
    m->jobs.submit(m->group, [inner = m.get(), path = std::move(path), width, height, pixels = std::move(pixels)] {
        if (!write_picture(path, width, height, pixels)) log_warning("editor", "take_photo: could not write " + path_to_utf8(path));
        inner->waiting.fetch_sub(1);
    });
}

void PhotoWriter::write_fitted(std::filesystem::path path, u32 width, u32 height, std::vector<u8> pixels, u32 side) {
    m->waiting.fetch_add(1);
    m->jobs.submit(m->group, [inner = m.get(), path = std::move(path), width, height, pixels = std::move(pixels), side] {
        const Thumbnail fitted = shrink_image(width, height, pixels, side);
        const std::string png = fitted.rgba.empty() ? std::string() : encode_png_rgba(fitted.side, fitted.side, fitted.rgba);
        std::filesystem::path part = path;
        part += ".part";
        bool ok = !png.empty();
        if (ok) {
            std::ofstream out(part, std::ios::binary);
            out.write(png.data(), static_cast<std::streamsize>(png.size()));
            ok = static_cast<bool>(out);
        }
        std::error_code error;
        if (ok) std::filesystem::rename(part, path, error);
        if (!ok || error) {
            std::filesystem::remove(part, error);
            log_warning("editor", "could not write " + path_to_utf8(path));
        } else {
            inner->fitted.fetch_add(1);
        }
        inner->waiting.fetch_sub(1);
    });
}

bool PhotoWriter::take_fitted_written() { return m->fitted.exchange(0) > 0; }

void say_photo_size(EditorState& state) {
    if (state.photo == nullptr || state.game_ui == nullptr || state.window == nullptr) return;
    const u32 scale = scale_now(state, state.photo->shot().size);
    state.game_ui->toast("{#photo.size} " + size_text(state.window->pixel_width() * scale, state.window->pixel_height() * scale), 2.0);
}

void note_photo_subject(const EditorState& state, LargePhotoJob& job) {
    job.scene_generation = state.scene_generation;
    job.playing = state.play != nullptr && state.play->playing();
    job.menu = state.menus != nullptr ? static_cast<u32>(state.menus->menu()) : 0;
    job.loads = state.saves != nullptr ? state.saves->status().loads : 0;
    job.cutscene = state.cutscenes != nullptr && state.cutscenes->playing() ? state.cutscenes->cutscene().name : std::string();
}

const char* photo_subject_gone(const EditorState& state, const LargePhotoJob& job) {
    if (job.scene_generation != state.scene_generation) return "another scene was opened";
    if (job.playing != (state.play != nullptr && state.play->playing())) return "play began or stopped";
    if (job.loads != (state.saves != nullptr ? state.saves->status().loads : 0)) return "a game was loaded";
    if (job.menu != (state.menus != nullptr ? static_cast<u32>(state.menus->menu()) : 0)) return "a menu was opened or closed";
    const bool film = state.cutscenes != nullptr && state.cutscenes->playing();
    if (film ? job.cutscene != state.cutscenes->cutscene().name : !job.cutscene.empty()) return "a cutscene began or ended";
    return nullptr;
}

std::string photo_mode_refusal(const EditorState& state) { return begin_refusal(state); }

std::string begin_photo_mode(EditorState& state, float reach) {
    if (state.photo != nullptr && state.photo->on()) return {};
    if (std::string why = begin_refusal(state); !why.empty()) return why;
    state.photo->begin(state.camera, reach);
    // (What its keys are, in the player's language; H hides it with the rest of the game's UI.)
    if (state.game_ui != nullptr) state.game_ui->toast("{#photo.help}", 10.0);
    return {};
}

void register_photo_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_photo_mode",
         "Photo mode while the world is played: `on` true stops the game as a menu does (the player, bodies, "
         "weather, clock, scripts, key binds and trigger zones stand still) and frees the view from the player's "
         "eyes to be flown round the moment, within `reach` metres (0.5 to 10000, default 100) of where it was "
         "(through the ground and walls: nothing keeps it out); `on` false ends it and the game goes on; `toggle` "
         "true turns it on or off (a game's key: bind_key may run it, and that key leaves it too; the pause "
         "menu's Photo mode begins it as well). The picture alone is seen from it: the game's camera, what is "
         "heard and the world loaded stay with the player. While on, the person flies it (their own move keys: "
         "forward, back, left, right, run faster, jump up, down; Q and E down and up; the mouse turns, the wheel "
         "zooms, Z and V tilt, X levels, F depth of field, [ and ] focus, - and = blur, P the picture's size, H the game's UI, Enter "
         "takes a picture, Esc leaves; a toast says so on beginning), and the fields here set it: `position`, "
         "`yaw`, `pitch`, `tilt` (degrees the picture is turned clockwise, -90 to 90), `fov` (vertical, 5 to 120), "
         "`focus` (metres to what is sharp: depth of field as a cutscene camera key's; null: none of its own), "
         "`focus_blur` (0 to 1), `hide_ui` (the game's UI not drawn), `size` (the pictures it takes: the window's "
         "pixels times 1 to 8 each way; kept when it ends). Refused when not playing, under a menu, or "
         "while a cutscene has the view (which also end it). View only, not undoable. Returns get_photo_mode.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"toggle", {{"type", "boolean"}, {"description", "Turn it on if off, off if on (not with `on`)."}}},
                {"reach", number(0.5, PhotoMode::k_max_reach, "How far from where it began the view may go, metres.")},
                {"position",
                 {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -k_world_reach}, {"maximum", k_world_reach}}},
                  {"description", "Where the view is, world metres (held within reach)."}}},
                {"yaw", number(-360, 360, "Degrees, as set_camera's.")},
                {"pitch", number(-89, 89, "Degrees, up positive.")},
                {"tilt", number(-PhotoMode::k_max_tilt, PhotoMode::k_max_tilt, "Degrees the picture is turned, clockwise positive.")},
                {"fov", number(PhotoMode::k_min_fov, PhotoMode::k_max_fov, "Vertical field of view, degrees.")},
                {"focus", {{"type", {"number", "null"}}, {"minimum", PhotoMode::k_min_focus}, {"maximum", PhotoMode::k_max_focus},
                           {"description", "Metres to what is sharp; null: no depth of field of its own."}}},
                {"focus_blur", number(0, 1, "How strong the blur away from the focus is.")},
                {"size", {{"type", "integer"}, {"minimum", 1}, {"maximum", PhotoMode::k_most_size}, {"description", "A picture's pixels, times the window's each way."}}},
                {"hide_ui", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.photo == nullptr) return CommandResult::failure("photo mode is not available here");
             PhotoMode& photo = *state.photo;
             if (args.contains("on") && args.value("toggle", false)) return CommandResult::failure("give on or toggle, not both");
             bool on = photo.on();
             if (args.contains("on")) on = args["on"].get<bool>();
             if (args.value("toggle", false)) on = !on;
             if (!on) {
                 if (args.size() > (args.contains("on") ? 1u : 0u) + (args.contains("toggle") ? 1u : 0u)) {
                     return CommandResult::failure("photo mode is off (on: true begins it)");
                 }
                 photo.end();
                 return CommandResult::success(report(state));
             }
             if (!photo.on()) {
                 if (std::string why = begin_photo_mode(state, args.value("reach", PhotoMode::k_default_reach)); !why.empty()) {
                     return CommandResult::failure(std::move(why));
                 }
             } else if (args.contains("reach")) {
                 photo.set_reach(args["reach"].get<float>());
             }
             PhotoShot s = photo.shot();
             if (args.contains("position")) {
                 s.position = {args["position"][0].get<double>(), args["position"][1].get<double>(), args["position"][2].get<double>()};
             }
             s.yaw = args.value("yaw", s.yaw);
             s.pitch = args.value("pitch", s.pitch);
             s.tilt = args.value("tilt", s.tilt);
             s.fov = args.value("fov", s.fov);
             if (args.contains("focus")) s.focus = args["focus"].is_null() ? 0.0f : args["focus"].get<float>();
             s.focus_blur = args.value("focus_blur", s.focus_blur);
             s.hide_ui = args.value("hide_ui", s.hide_ui);
             s.size = args.value("size", s.size);
             photo.set_shot(s);
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"get_photo_mode",
         "Photo mode (set_photo_mode): `on`, `pictures` (taken since the program began), `writing` (taken, not yet "
         "on disk), `taking` (a picture larger than the window still being drawn: `name`, `width`, `height`, `frames` "
         "drawn for it), `last_error` (why the last such one failed), `size` (take_photo's `scale` in it), `folder` "
         "(where take_photo saves) and, while on, where the "
         "view is (`position`, `yaw`, `pitch`, `tilt`, `fov`), its `focus` (null: none) and `focus_blur`, `hide_ui`, "
         "`reach` and `from` (where it began).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.photo == nullptr) return CommandResult::failure("photo mode is not available here");
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"take_photo",
         "Takes a picture of the game as it looks now, at the window's full size or `scale` times its pixels each "
         "way (1 to 8, no side past 16384; default: photo mode's `size` in it, else 1), without the editor's panels, "
         "and saves it as <name>.png in the pictures folder (a game: `photos` beside the person's settings; the "
         "editor: `photos` in its working folder). `name`: letters, digits, - and _; default photo-<time>-<number>; "
         "one of that name is not written over. `ui`: the game's UI in the picture (default: not in photo mode, "
         "as shown out of it). The file is encoded and written on another thread (there a moment after this "
         "returns; get_photo_mode `writing` counts those still to come). A "
         "larger one is drawn over the next frames, finer detail coming in, the game standing still meanwhile "
         "(`taking`: true; get_photo_mode's `taking` is gone and `pictures` one more once it is done; one at a time; given up by `cancel` true, by play "
         "stopped, a menu opened or closed, a cutscene begun or ended, a game loaded or another scene), "
         "at the largest scale the graphics card has room for (`asked_scale` when that is less); what glows, blurs and grains "
         "is as wide as on the screen. Returns `saved_to`, `width`, `height`, "
         "and, unless larger, with `preview` (default true) the picture scaled to at most `max_width` (default 1024) to look at.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"ui", {{"type", "boolean"}}},
                {"scale", {{"type", "integer"}, {"minimum", 1}, {"maximum", PhotoMode::k_most_size}}},
                {"cancel", {{"type", "boolean"}, {"description", "Give up the larger picture being taken (alone)."}}},
                {"preview", {{"type", "boolean"}}},
                {"max_width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 3840}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (args.value("cancel", false)) {
                 if (args.size() > 1) return CommandResult::failure("cancel goes alone");
                 const bool one = state.large_photo != nullptr && state.large_photo->running();
                 if (one) state.large_photo->cancel("given up by command");
                 return CommandResult::success({{"cancelled", one}});
             }
             if (!state.render_screenshot || state.window == nullptr) return CommandResult::failure("pictures are not available here");
             const std::string given = args.value("name", std::string());
             if (!safe_name(given)) return CommandResult::failure("name may only use letters, digits, - and _");
             const u32 width = state.window->pixel_width();
             const u32 height = state.window->pixel_height();
             if (width == 0 || height == 0) return CommandResult::failure("the window is minimised; restore it first");
             if (state.large_photo != nullptr && state.large_photo->running()) {
                 return CommandResult::failure("a picture is being taken (get_photo_mode `taking`)");
             }
             std::error_code error;
             const std::filesystem::path& folder = state.photo_folder;
             std::filesystem::create_directories(folder, error);
             if (!std::filesystem::is_directory(folder, error)) return CommandResult::failure("could not make the folder " + path_to_utf8(folder));
             std::filesystem::path path;
             if (!given.empty()) {
                 path = folder / (given + ".png");
                 if (std::filesystem::exists(path, error)) return CommandResult::failure("there is a picture named " + given + " already");
             } else {
                 const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                 bool free_name = false;
                 for (u32 n = 0; n < 10000 && !free_name; ++n) {
                     path = folder / ("photo-" + std::to_string(now) + "-" + std::to_string(n) + ".png");
                     free_name = !std::filesystem::exists(path, error);
                 }
                 if (!free_name) return CommandResult::failure("too many pictures this second");
             }
             const bool in_photo_mode = state.photo != nullptr && state.photo->on();
             const u32 asked = args.value("scale", in_photo_mode ? state.photo->shot().size : 1u);
             if (const u32 scale = scale_now(state, asked); scale > 1) {
                 if (state.cutscene_export != nullptr && state.cutscene_export->running()) return CommandResult::failure("a cutscene is being exported");
                 LargePhotoJob job;
                 job.path = path;
                 job.width = width * scale;
                 job.height = height * scale;
                 job.scale = scale;
                 if (state.photo != nullptr) job.mode = *state.photo;
                 job.camera = state.camera;
                 job.ui = args.value("ui", !in_photo_mode);
                 note_photo_subject(state, job);
                 if (std::string why = state.large_photo->start(std::move(job)); !why.empty()) return CommandResult::failure(std::move(why));
                 {
                     std::ofstream holds(path, std::ios::binary); // (kept at once, as below)
                 }
                 if (in_photo_mode) state.photo->forget_take();
                 // (Not over a picture with the game's UI in it: it would be in the picture.)
                 if (state.game_ui != nullptr && !args.value("ui", !in_photo_mode)) state.game_ui->toast("{#photo.taking} " + size_text(width * scale, height * scale), 10.0);
                 Json out{{"saved_to", path_to_utf8(std::filesystem::absolute(path, error))}, {"width", width * scale}, {"height", height * scale},
                          {"scale", scale}, {"taking", true}};
                 if (scale < asked) out["asked_scale"] = asked;
                 return CommandResult::success(std::move(out));
             }
             const bool was_only = std::exchange(state.picture_only, true);
             const bool was_ui = std::exchange(state.picture_ui, args.value("ui", !in_photo_mode));
             std::vector<u8> pixels = state.render_screenshot();
             state.picture_only = was_only;
             state.picture_ui = was_ui;
             if (pixels.size() != static_cast<usize>(width) * height * 4) return CommandResult::failure("the picture could not be drawn");
             CommandResult result = CommandResult::success(
                 {{"saved_to", path_to_utf8(std::filesystem::absolute(path, error))}, {"width", width}, {"height", height}});
             if (args.value("preview", true)) {
                 const ImageRgba8 small = downscale_rgba(pixels, width, height, args.value("max_width", 1024u));
                 if (std::string shown = encode_png_rgba(small.width, small.height, small.pixels); !shown.empty()) {
                     result.images.push_back({"image/png", std::move(shown)});
                 }
             }
             {
                 // (Kept at once, empty: a second picture of this name or number does not take the same file.)
                 std::ofstream holds(path, std::ios::binary);
             }
             if (state.photo_writer != nullptr) {
                 state.photo_writer->write(path, width, height, std::move(pixels));
             } else if (!write_picture(path, width, height, pixels)) {
                 return CommandResult::failure("could not write " + path_to_utf8(path));
             }
             if (state.photo != nullptr) state.photo->taken();
             if (in_photo_mode && state.game_ui != nullptr) state.game_ui->toast("{#photo.saved}", 2.0);
             return result;
         }});
}

} // namespace giant::editor
