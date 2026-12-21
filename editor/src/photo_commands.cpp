// set_photo_mode, get_photo_mode, take_photo: photo mode while the world is
// played (photo_mode.h).
#include "cutscene_state.h"
#include "editor_commands.h"
#include "game_menus.h"
#include "photo_mode.h"
#include "play_state.h"

#include "giant/core/assert.h"
#include "giant/core/image.h"
#include "giant/core/png.h"
#include "giant/core/text.h"

#include <algorithm>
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
    Json out{{"on", photo.on()}, {"pictures", photo.pictures()}};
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

} // namespace

void register_photo_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_photo_mode",
         "Photo mode while the world is played: `on` true stops the game as a menu does (the player, bodies, "
         "weather, clock, scripts, key binds and trigger zones stand still) and frees the view from the player's "
         "eyes to be flown round the moment, within `reach` metres (0.5 to 10000, default 30) of where it was; "
         "`on` false hands the view back and the game goes on; `toggle` true turns it on or off (a game's key: "
         "bind_key may run it). While on, the person flies it (W A S D, Q down, E up, Shift faster, the mouse "
         "turns, the wheel zooms, Z and C tilt, X levels, F depth of field, [ and ] focus, - and = blur, H the "
         "game's UI, Enter or Space takes a picture, Esc leaves), and the fields here set it: `position`, `yaw`, "
         "`pitch`, `tilt` (degrees the picture is turned, -90 to 90), `fov` (vertical, 5 to 120), `focus` (metres "
         "to what is sharp: depth of field as a cutscene camera key's; null: none of its own), `focus_blur` (0 to "
         "1), `hide_ui` (the game's UI not drawn). Refused when not playing, under a menu, or while a cutscene has "
         "the view (which also end it). View only, not undoable. Returns get_photo_mode.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"toggle", {{"type", "boolean"}, {"description", "Turn it on if off, off if on (not with `on`)."}}},
                {"reach", number(0.5, PhotoMode::k_max_reach, "How far from where it began the view may go, metres.")},
                {"position",
                 {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e7}, {"maximum", 1e7}}},
                  {"description", "Where the view is, world metres (held within reach)."}}},
                {"yaw", number(-360, 360, "Degrees, as set_camera's.")},
                {"pitch", number(-89, 89, "Degrees, up positive.")},
                {"tilt", number(-PhotoMode::k_max_tilt, PhotoMode::k_max_tilt, "Degrees the picture is turned, clockwise positive.")},
                {"fov", number(PhotoMode::k_min_fov, PhotoMode::k_max_fov, "Vertical field of view, degrees.")},
                {"focus", {{"type", {"number", "null"}}, {"minimum", PhotoMode::k_min_focus}, {"maximum", PhotoMode::k_max_focus},
                           {"description", "Metres to what is sharp; null: no depth of field of its own."}}},
                {"focus_blur", number(0, 1, "How strong the blur away from the focus is.")},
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
                 photo.end(state.camera);
                 return CommandResult::success(report(state));
             }
             if (!photo.on()) {
                 if (std::string why = begin_refusal(state); !why.empty()) return CommandResult::failure(std::move(why));
                 photo.begin(state.camera, args.value("reach", PhotoMode::k_default_reach));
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
             photo.set_shot(s);
             photo.apply(state.camera);
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"get_photo_mode",
         "Photo mode (set_photo_mode): `on`, `pictures` (taken since the program began) and, while on, where the "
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
         "Takes a picture of the game as it looks now, at the window's full size, without the editor's panels "
         "(the game's UI in it unless photo mode hides it), and saves it as photos/<name>.png next to the program "
         "(`name`: letters, digits, - and _; default photo-<time>-<number>; one of that name is not written over). "
         "In photo mode or out of it. Returns `saved_to`, `width`, `height`, and the picture scaled to at most "
         "`max_width` (default 1024) to look at.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"max_width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 3840}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (!state.render_screenshot || state.window == nullptr) return CommandResult::failure("pictures are not available here");
             const std::string given = args.value("name", std::string());
             if (!safe_name(given)) return CommandResult::failure("name may only use letters, digits, - and _");
             const u32 width = state.window->pixel_width();
             const u32 height = state.window->pixel_height();
             if (width == 0 || height == 0) return CommandResult::failure("the window is minimised; restore it first");
             state.picture_only = true;
             const std::vector<u8> pixels = state.render_screenshot();
             state.picture_only = false;
             if (pixels.size() != static_cast<usize>(width) * height * 4) return CommandResult::failure("the picture could not be drawn");
             const std::string png = encode_png_rgba(width, height, pixels);
             if (png.empty()) return CommandResult::failure("the picture could not be encoded");
             std::error_code error;
             const std::filesystem::path folder = "photos";
             std::filesystem::create_directories(folder, error);
             std::filesystem::path path;
             if (!given.empty()) {
                 path = folder / (given + ".png");
                 if (std::filesystem::exists(path, error)) return CommandResult::failure("there is a picture named " + given + " already");
             } else {
                 const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                 for (u32 n = 0; n < 10000; ++n) {
                     path = folder / ("photo-" + std::to_string(now) + "-" + std::to_string(n) + ".png");
                     if (!std::filesystem::exists(path, error)) break;
                 }
             }
             {
                 std::ofstream file(path, std::ios::binary);
                 file.write(png.data(), static_cast<std::streamsize>(png.size()));
                 if (!file) return CommandResult::failure("could not write " + path_to_utf8(path));
             }
             if (state.photo != nullptr) state.photo->taken();
             const ImageRgba8 small = downscale_rgba(pixels, width, height, args.value("max_width", 1024u));
             CommandResult result = CommandResult::success(
                 {{"saved_to", path_to_utf8(std::filesystem::absolute(path, error))}, {"width", width}, {"height", height}});
             if (std::string shown = encode_png_rgba(small.width, small.height, small.pixels); !shown.empty()) {
                 result.images.push_back({"image/png", std::move(shown)});
             }
             return result;
         }});
}

} // namespace giant::editor
