// Sound commands: a sound played somewhere in the scene, heard at the
// camera as the world shapes it (audio_state.h); recorded to a WAV file;
// the mixer's state. View state, not undoable.
#include "animation_state.h"
#include "audio_state.h"
#include "cutscene_state.h"
#include "game_menus.h"
#include "game_ui.h"
#include "lip_shapes.h"
#include "footfall_state.h"
#include "growth_state.h"
#include "play_state.h"
#include "walker_state.h"
#include "editor_commands.h"
#include "physics_state.h"

#include "giant/audio/lipsync.h"
#include "giant/audio/sounds.h"
#include "giant/core/assert.h"
#include "giant/core/text.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <cmath>
#include <span>
#include <functional>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "audio command could not be registered");
}

Json point_schema(const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

DVec3 point_of(const Json& p) { return {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}; }
Json vec(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
Json dvec(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }

Json heard_json(const audio::Heard& h, const DVec3& at, const DVec3& listener) {
    Json taps = Json::array();
    for (const audio::Tap& t : h.taps)
        taps.push_back({{"delay", t.delay}, {"gain", t.gain}, {"lowpass", t.lowpass}, {"direction", vec(t.direction)}});
    const DVec3 d = listener - at;
    return {{"distance", std::sqrt(dot(d, d))},
            {"taps", std::move(taps)},
            {"occluded", h.occluded},
            {"openness", h.openness},
            {"mean_free_path", h.mean_free_path},
            {"hardness", h.hardness},
            {"reverb_send", h.reverb_send},
            {"reverb_seconds", h.reverb_seconds},
            {"casts", h.casts}};
}

Json play_properties() {
    return {{"sound", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64},
                       {"description", "A sound's name (get_audio lists them). Default gunshot."}}},
            {"at", point_schema("Where it is made, world metres [x, y, z].")},
            {"loudness", {{"type", "number"}, {"minimum", 0}, {"maximum", 10000},
                          {"description", "Its level at 1 m (1: the sound as made; a rifle about 100). Default 1."}}},
            {"rate", {{"type", "number"}, {"minimum", 0.125}, {"maximum", 4},
                      {"description", "How fast it is played (default 1: as made): at 0.5 an octave lower and twice as long."}}},
            {"rays", {{"type", "integer"}, {"minimum", 0}, {"maximum", 256},
                      {"description", "Echo rays cast from it (default 64; 0: the direct way only)."}}},
            {"max_distance", {{"type", "number"}, {"minimum", 1}, {"maximum", 20000},
                              {"description", "Metres an echoing surface may be from it (default 3000)."}}}};
}

struct PlayArgs {
    audio::SoundId sound = audio::k_no_sound;
    DVec3 at{};
    float loudness = 1.0f;
    float rate = 1.0f;
    audio::EchoSettings settings;
};

std::optional<PlayArgs> play_args(const Json& args, const AudioState& audio, std::string* error) {
    PlayArgs p;
    const std::string name = args.value("sound", std::string("gunshot"));
    const std::optional<audio::SoundId> id = audio.find(name);
    if (!id) {
        *error = "no sound called " + name + " (get_audio lists them)";
        return std::nullopt;
    }
    p.sound = *id;
    if (args.contains("at")) p.at = point_of(args["at"]);
    p.loudness = args.value("loudness", 1.0f);
    p.rate = args.value("rate", 1.0f);
    p.settings.rays = args.value("rays", 64u);
    p.settings.max_distance = args.value("max_distance", 3000.0);
    return p;
}

const char* k_heard_doc =
    "Returns how it is heard: `distance`, `taps` (the direct way first, then echoes, loudest first: `delay` "
    "seconds after it was made, `gain` against its level at 1 m, `lowpass` Hz, `direction` from the "
    "listener towards where it is heard from), `occluded` (something stands on the direct way: quieter, "
    "duller), `openness` (the share of rays that met nothing), `mean_free_path` (metres to what they met), "
    "`hardness`, `reverb_send` and `reverb_seconds` (the tail's level and length) and `casts`.";

} // namespace

void connect_sounds(EditorState& state) {
    if (state.physics == nullptr || state.audio == nullptr || state.audio->sounds_connected) return;
    state.audio->sounds_connected = true;
    std::function<void(std::span<const PhysicsState::ShotHit>)> before = state.physics->on_hits;
    state.physics->on_hits = [&state, before](std::span<const PhysicsState::ShotHit> hits) {
        if (before) before(hits);
        if (state.audio == nullptr) return;
        for (const PhysicsState::ShotHit& h : hits)
            state.audio->impact(state.scene, state.physics, h.hit.point, h.hit.energy);
    };
    std::function<void(std::span<const sim::WaterEntry>)> before_splash = state.physics->on_splashes;
    state.physics->on_splashes = [&state, before_splash](std::span<const sim::WaterEntry> entries) {
        if (before_splash) before_splash(entries);
        if (state.audio != nullptr) state.audio->splashes_from(state.scene, state.physics, entries);
    };
    // A grown foot put down is heard, and shakes the player's view (part 13).
    if (state.footfalls != nullptr) {
        std::function<void(const FootfallState::Footfall&)> before_fall = state.footfalls->on_footfall;
        state.footfalls->on_footfall = [&state, before_fall](const FootfallState::Footfall& fall) {
            if (before_fall) before_fall(fall);
            if (state.footfalls == nullptr) return;
            const FootfallState::Settings& s = state.footfalls->settings();
            if (state.audio != nullptr && s.sound > 0.0f) {
                // As loud as its weight landing, whatever `force` its blow is set to. (Heard where the
                // listener was last put: a frame old at most.)
                FootfallState::Settings weight = s;
                weight.force = 1.0f;
                (void)state.audio->footfall(state.scene, state.physics, fall.at, fall.size, FootfallState::blow(weight, fall.size).impulse, s.sound);
            }
            if (state.play != nullptr && state.play->playing()) {
                // (Only a player standing on the ground is shaken: PlayState::shake.)
                if (const std::optional<sim::CharacterState> player = state.play->player()) {
                    state.play->shake(FootfallState::shake(s, fall.size, length(player->position - fall.at)));
                }
            }
        };
    }
}

Json hear_shot(EditorState& state, const DVec3& origin, const Vec3& velocity, float mass, std::optional<double> range) {
    if (state.audio == nullptr) return nullptr;
    state.audio->update(state.camera, 0.0);
    const float drag = state.physics != nullptr ? state.physics->ballistics().settings().drag : 0.0007f;
    const AudioState::ShotHeard h = state.audio->shot(state.scene, state.physics, origin, velocity, mass, drag, range);
    Json out = {{"report", heard_json(h.report, origin, state.audio->listener())},
                {"report_loudness", h.report_loudness},
                {"crack", {{"heard", h.crack.heard}}}};
    if (h.crack.heard) {
        out["crack"] = {{"heard", true},
                        {"delay", h.crack.delay},
                        {"miss", h.crack.miss},
                        {"from", dvec(h.crack.from)},
                        {"direction", vec(h.crack.direction)},
                        {"speed", h.crack.speed},
                        {"distance", h.crack.distance},
                        {"gain", h.crack.gain},
                        {"loudness", h.crack_loudness},
                        {"occluded", h.crack_occluded}};
    }
    out["range"] = h.range;
    return out;
}

namespace {

Json subtitles_json(const GameUi& ui) {
    Json lines = Json::array();
    for (const GameUi::ShownLine& l : ui.subtitle_lines()) lines.push_back({{"speaker", l.speaker}, {"text", l.text}});
    return {{"on", ui.subtitles.on},
            {"size", ui.subtitles.size},
            {"background", ui.subtitles.background},
            {"speaker_names", ui.subtitles.speaker_names},
            {"lines", lines}};
}

} // namespace

void register_audio_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"play_sound",
         std::string("Plays a sound made at `at`, heard at the camera as the world shapes it: late by its "
                     "distance over the speed of sound (343 m/s), quieter with distance, its highs taken by the "
                     "air (far shots rumble), muffled through what stands between, and echoed by what is round "
                     "it (rays from it meet fixed bodies, kits and the ground near through the physics, the "
                     "terrain far: a cliff answers seconds later from its side; rock and concrete echo more than "
                     "soil and leaves), with a reverb tail as long as the place is big and hard. ") +
             k_heard_doc,
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"at"})},
              {"properties", play_properties()}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("audio is not available");
             std::string error;
             const std::optional<PlayArgs> p = play_args(args, *state.audio, &error);
             if (!p) return CommandResult::failure(error);
             state.audio->update(state.camera, 0.0); // heard where the camera is now
             if (state.physics != nullptr) state.physics->flush(state.scene);
             const audio::Heard heard =
                 state.audio->play(state.scene, state.physics, p->sound, p->at, p->loudness, p->settings, p->rate);
             Json out = heard_json(heard, p->at, state.audio->listener());
             out["device"] = state.audio->device();
             return CommandResult::success(std::move(out));
         }});

    Json speak_props = play_properties();
    speak_props.erase("at");
    speak_props["rate"]["description"] = "How fast it is played, in place of what its size gives (a line recorded for her size: 1).";
    speak_props["id"] = {{"type", "integer"}, {"minimum", 1}, {"description", "Whose voice it is."}};
    speak_props["sound"]["description"] = "The sound it makes (get_audio lists them; load_sound adds a recorded one). Default tone.";
    speak_props["loudness"]["description"] = "A person's level at 1 m (default 1); its size is put on top.";
    add(registry,
        {"speak",
         "An entity's voice at its size (giant-scale characters, part 13): `sound` is played from its mouth "
         "(1.55 m over its origin, a character's feet, for each time the scene's height scale and how much "
         "it has grown: grow) played at its size to the power of the voice pitch (set_growth_pulse's voice_pitch, "
         "default -0.15: slower and lower, 0.71 of the rate at ten times, half at most from a hundred; a "
         "positive one raises it as it grows, 1.5 at most; `rate` puts another in its place) and louder by its size "
         "(1000 times at most), then heard as play_sound has it: late by its distance, echoed and muffled "
         "by the world. Its size is how much it has grown (as its footfalls': one only placed large "
         "sounds as a person). A sound is sped or slowed whole (its pace with its pitch); nothing is said for it: "
         "the game picks the sound. A sound with lip sync (bake_lip_sync; load_sound reads it from beside the "
         "file, or works it out by itself) moves the speaker's mouth with it (a skinned character whose face has "
         "Character Creator's visemes or ARKit's mouth shapes, else whose skeleton has a jaw joint, turned open "
         "up to 12 degrees; slowed with the voice) and shows its subtitles in the game's UI "
         "(set_subtitles). Not undoable, nothing is saved. Returns `at` (the mouth), `size`, "
         "`rate`, `loudness` (at 1 m, as played), how it is heard, as play_sound, and with lip sync `lips` "
         "(what moves: character_creator, arkit, jaw, or none with `lips_error` saying why) and "
         "`subtitles` (its lines); `lip_sync` \"baking\" while load_sound still works its lip sync out (said "
         "without lips, and no `lips` yet).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"id"})},
              {"properties", speak_props}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("audio is not available");
             Json with_sound = args;
             if (!with_sound.contains("sound")) with_sound["sound"] = "tone";
             std::string error;
             const std::optional<PlayArgs> p = play_args(with_sound, *state.audio, &error);
             if (!p) return CommandResult::failure(error);
             const world::EntityId id = args["id"].get<world::EntityId>();
             const world::Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity " + std::to_string(id));
             // Where it stands and is drawn (a body's or a walker's pose), and its size.
             world::Transform root = e->transform;
             if (state.physics != nullptr) {
                 state.physics->flush(state.scene);
                 if (const auto at = state.physics->poses().find(id); at != state.physics->poses().end()) root = at->second;
             }
             if (state.walkers != nullptr) {
                 if (const auto at = state.walkers->poses().find(id); at != state.walkers->poses().end()) root = at->second;
             }
             if (state.cutscenes != nullptr) { // (moved by the cutscene playing: drawn there first of all)
                 if (const auto at = state.cutscenes->poses().find(id); at != state.cutscenes->poses().end()) root = at->second;
             }
             float grown = state.growth != nullptr ? state.growth->size(id) : 1.0f;
             if (!(grown > 0.0f) || !std::isfinite(grown)) grown = 1.0f;
             const float size = grown;
             const float tall = std::fabs(root.scale.y) * grown;
             if (!(tall > 1e-4f) || !std::isfinite(tall)) return CommandResult::failure("entity " + std::to_string(id) + " has no size");
             const Vec3 up = rotate(root.rotation, Vec3{0.0f, 1.55f * tall, 0.0f});
             const DVec3 mouth = root.position + DVec3{up.x, up.y, up.z};
             state.audio->update(state.camera, 0.0); // heard where the camera is now
             const audio::Heard heard =
                 state.audio->speak(state.scene, state.physics, p->sound, mouth, size, p->loudness, p->settings,
                                    args.contains("rate") ? p->rate : 0.0f);
             Json out = heard_json(heard, mouth, state.audio->listener());
             out["at"] = dvec(mouth);
             out["size"] = size;
             out["rate"] = args.contains("rate") ? p->rate : AudioState::voice_rate(size, state.audio->voice_pitch);
             out["loudness"] = p->loudness * AudioState::voice_gain(size);
             out["device"] = state.audio->device();
             // Its lips and subtitles, where the sound has lip sync (one still being worked out: said without,
             // `lip_sync` "baking", and no `lips` until it has some).
             const std::string sound_name = with_sound["sound"].get<std::string>();
             if (state.audio->lips(sound_name) == AudioState::Lips::baking) out["lip_sync"] = "baking";
             if (const auto sync = state.audio->lipsync(sound_name)) {
                 const float rate = args.contains("rate") ? p->rate : AudioState::voice_rate(size, state.audio->voice_pitch);
                 std::string lips_error = "animation is not available";
                 LipRig rig = LipRig::none;
                 if (state.animation != nullptr && state.meshes != nullptr) {
                     state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
                     lips_error = state.animation->speak(state.scene, *state.meshes, id, sync, rate, &rig);
                 }
                 out["lips"] = !lips_error.empty()                  ? "none"
                               : rig == LipRig::character_creator ? "character_creator"
                               : rig == LipRig::arkit             ? "arkit"
                                                                  : "jaw";
                 if (!lips_error.empty()) out["lips_error"] = lips_error;
                 if (state.game_ui != nullptr) {
                     state.game_ui->say(!sync->speaker.empty() ? sync->speaker : e->name, sync, rate);
                 }
                 out["subtitles"] = sync->lines.size();
             }
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"bake_lip_sync",
         "Works out a voice line's lip sync and subtitles from its sound, once, and saves them beside it "
         "(`path` line.wav -> line.lipsync, readable JSON), so speak moves a face's mouth with it and shows "
         "its subtitles. No text is needed for the mouth (any language: it reads how loud the voice is, "
         "where it hisses, and its vowels from their formants, 100 times a second, the lips a little ahead "
         "of the sound); `text` gives the subtitles, its sentences spread over the spoken stretches by "
         "their length, each starting at a pause (one longer than 84 characters is cut at a word). "
         "`speaker` is shown before them (else the speaking entity's name). A sound loaded under a name "
         "from that file takes it at once. Not undoable (it writes a file). Returns `path` written, "
         "`seconds`, `frames`, the `lines` and how much of the line each mouth shape holds (`shapes`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"path"})},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}, {"description", "The voice line's WAV file."}}},
                {"text", {{"type", "string"}, {"maxLength", 65536}, {"description", "What is said, for the subtitles (default none)."}}},
                {"speaker", {{"type", "string"}, {"maxLength", 128}, {"description", "Who says it (default: the entity speaking)."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             const std::string path = args["path"].get<std::string>();
             const std::optional<audio::Sound> sound = audio::load_wav(path);
             if (!sound) return CommandResult::failure("not a WAV file it reads (16-bit PCM or 32-bit float): " + path);
             const audio::LipSync sync =
                 audio::bake_lipsync(*sound, args.value("text", std::string{}), args.value("speaker", std::string{}));
             const std::string out_path = audio::lipsync_path_for(path);
             {
                 // (Written beside it, then moved over it: a failed write leaves the old file whole.)
                 const std::string text = audio::save_lipsync(sync);
                 const std::filesystem::path temp = path_from_utf8(out_path + ".writing");
                 bool written = false;
                 {
                     std::ofstream file(temp, std::ios::binary | std::ios::trunc);
                     written = file && file.write(text.data(), static_cast<std::streamsize>(text.size())) && file.flush();
                 }
                 if (!written) {
                     std::error_code ignored;
                     std::filesystem::remove(temp, ignored);
                     return CommandResult::failure("could not write " + out_path);
                 }
                 std::error_code moved;
                 std::filesystem::rename(temp, path_from_utf8(out_path), moved);
                 if (moved) {
                     std::filesystem::remove(temp, moved);
                     return CommandResult::failure("could not write " + out_path);
                 }
             }
             if (state.audio != nullptr) {
                 const auto shared = std::make_shared<const audio::LipSync>(sync);
                 const auto same_file = [](const std::string& a, const std::string& b) {
                     std::error_code e1, e2;
                     if (a == b) return true;
                     const auto ca = std::filesystem::weakly_canonical(path_from_utf8(a), e1),
                                cb = std::filesystem::weakly_canonical(path_from_utf8(b), e2);
                     return !e1 && !e2 && !ca.empty() && ca == cb;
                 };
                 for (const std::string& name : state.audio->names()) {
                     if (same_file(state.audio->path_of(name), path)) state.audio->set_lipsync(name, shared);
                 }
             }
             Json lines = Json::array();
             for (const audio::SubtitleLine& l : sync.lines) lines.push_back({{"start", l.start}, {"end", l.end}, {"text", l.text}});
             Json shapes = Json::object();
             std::array<double, audio::k_viseme_count> sums{};
             for (const auto& f : sync.frames) {
                 for (usize v = 0; v < audio::k_viseme_count; ++v) sums[v] += f[v] / 255.0;
             }
             for (usize v = 0; v < audio::k_viseme_count; ++v) {
                 shapes[audio::to_string(static_cast<audio::Viseme>(v))] =
                     sync.frames.empty() ? 0.0 : std::round(sums[v] / static_cast<double>(sync.frames.size()) * 1000.0) / 1000.0;
             }
             return CommandResult::success({{"path", out_path},
                                            {"seconds", sync.seconds()},
                                            {"frames", sync.frames.size()},
                                            {"lines", lines},
                                            {"shapes", shapes}});
         }});

    add(registry,
        {"set_subtitles",
         "The player's subtitle settings: `on` (default on), `size` (0.5 to 2 times the UI's, default 1), "
         "`speaker_names` (\"Name: line\", default on), `background` (the dark band behind them, 0 none to 1 solid, default 0.6). "
         "Shown in the game's UI (while it shows: get_game_ui). They are the player's settings (set_game_settings' subtitles, "
         "subtitle_size, subtitle_names, subtitle_background; the Accessibility page): kept with those (a game's settings file too: for a scene's own moment leave them be), not undone. Returns them and the lines showing now.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"size", {{"type", "number"}, {"minimum", 0.5}, {"maximum", 2}}},
                {"speaker_names", {{"type", "boolean"}}},
                {"background", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.game_ui == nullptr) return CommandResult::failure("the game's UI is not available");
             GameUi::SubtitleSettings& s = state.game_ui->subtitles;
             s.on = args.value("on", s.on);
             s.size = args.value("size", s.size);
             s.speaker_names = args.value("speaker_names", s.speaker_names);
             s.background = args.value("background", s.background);
             if (state.menus != nullptr) { // (the player's settings say the same: the page shows it, the file keeps it)
                 GameMenus::Settings kept = state.menus->settings();
                 kept.subtitles = s.on, kept.subtitle_size = s.size, kept.subtitle_names = s.speaker_names, kept.subtitle_background = s.background;
                 state.menus->set_settings(kept);
             }
             return CommandResult::success(subtitles_json(*state.game_ui));
         }});

    add(registry,
        {"get_subtitles",
         "The subtitle settings (set_subtitles) and the lines showing now (`lines`: `speaker`, `text`, oldest first).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, false,
         [&state](const Json&, CommandContext&) {
             if (state.game_ui == nullptr) return CommandResult::failure("the game's UI is not available");
             return CommandResult::success(subtitles_json(*state.game_ui));
         }});

    Json record_props = play_properties();
    record_props["seconds"] = {{"type", "number"}, {"minimum", 0.01}, {"maximum", 60},
                               {"description", "Seconds recorded from when it is made (default 4)."}};
    record_props["path"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024},
                            {"description", "The .wav file to write (16-bit stereo, 48 kHz)."}};
    add(registry,
        {"record_audio",
         std::string("As play_sound, but the sound alone is rendered for `seconds` into a WAV file at `path` "
                     "instead of the speakers (to listen to, or check: what arrives when). Adds `path`, `peak` "
                     "(of the recording, 0 to 1) and `first_heard` (seconds until it is first heard, -1: never). ") +
             k_heard_doc,
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"at", "path"})},
              {"properties", record_props}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("audio is not available");
             std::string error;
             const std::optional<PlayArgs> p = play_args(args, *state.audio, &error);
             if (!p) return CommandResult::failure(error);
             state.audio->update(state.camera, 0.0); // heard where the camera is now
             if (state.physics != nullptr) state.physics->flush(state.scene);
             const AudioState::Recording r = state.audio->record(state.scene, state.physics, p->sound, p->at,
                                                                 p->loudness, p->settings, args.value("seconds", 4.0), p->rate);
             const std::string path = args["path"].get<std::string>();
             if (!audio::save_wav(path, r.frames, 2)) return CommandResult::failure("could not write " + path);
             Json out = heard_json(r.heard, p->at, state.audio->listener());
             out["path"] = path;
             out["peak"] = r.peak;
             out["first_heard"] = r.first_heard;
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"load_sound",
         "Loads a WAV file (16-bit PCM or 32-bit float, mono or stereo, any rate: mixed to mono at 48 kHz) as "
         "the sound `name`, for play_sound and speak. A name, once given, is kept (256 sounds at most); the same file under the same name again is no fault. Its lip "
         "sync: a .lipsync file beside it (bake_lip_sync's, with subtitles) is read now; else, with `auto_lips` "
         "(default true) and at most 120 s long, it is worked out in the background with no text (no subtitles), "
         "or read from the editor's cache (giant_cache/lipsync in the working folder, by the file's whole path "
         "and its bytes: baked once), never written beside the sound. Returns `name`, `seconds` and "
         "`lip_sync`: \"ready\", \"baking\" (speak plays it without lips until it is done, a moment) or \"none\".",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"name", "path"})},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}},
                {"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}},
                {"auto_lips",
                 {{"type", "boolean"},
                  {"description", "Lip sync worked out for it when no .lipsync lies beside it (default true)."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("audio is not available");
             const std::string name = args["name"].get<std::string>();
             const std::string error = state.audio->load(name, args["path"].get<std::string>(), args.value("auto_lips", true));
             if (!error.empty()) return CommandResult::failure(error);
             const audio::Sound* s = state.audio->mixer().sound(*state.audio->find(name));
             return CommandResult::success({{"name", name},
                                            {"seconds", s != nullptr ? s->seconds() : 0.0},
                                            {"lip_sync", AudioState::to_string(state.audio->lips(name))}});
         }});

    add(registry,
        {"stop_sounds", "Stops every sound playing (and the reverb tail, and the lines being said: their lips and subtitles). The water heard round the camera, the rain and wind of the weather and the scene's sound emitters carry on (set again each frame).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, false,
         [&state](const Json&, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("audio is not available");
             state.audio->stop_all();
             if (state.animation != nullptr) state.animation->stop_speech(); // (their lines go with them)
             if (state.game_ui != nullptr) state.game_ui->stop_speech();
             return CommandResult::success({{"stopped", true}});
         }});

    add(registry,
        {"mute_sounds",
         "Mutes every sound (on true, the default; false: heard again), as the toolbar's speaker button and Ctrl+M do: "
         "the mix still runs, so what plays keeps its time and only none of it reaches the speakers (eased over a few "
         "milliseconds, no click). Kept between runs; a run started with the --muted launch option (the gates and "
         "probes) is muted until this sets it. View state: not undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"on": {"type": "boolean", "description": "Default true."}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             state.layout.set_muted(args.value("on", true));
             if (state.audio != nullptr) state.audio->mixer().muted.store(state.layout.muted(), std::memory_order_relaxed);
             return CommandResult::success({{"muted", state.layout.muted()}});
         }});

    add(registry,
        {"get_audio",
         "The sound: `device` (the speakers' driver; empty: none, the mix runs silent), the sounds by name, "
         "the listener (the camera), the mixer (`voices` playing, `taps` in them, `frames` rendered, "
         "`dropped` plays, voices `stolen` (cut short for a play no quieter than what they had left), `peak` of the last render before the limiter, `reverb_seconds`), sounds `played`, `shots` heard (fire), bullet `impacts` heard, `footfalls` heard (a grown foot put down: set_footfalls) and the last one's `footfall_loudness` (at 1 m), `footfall_rate` (how slowed for its size) and `footfall_heard` (its loudest tap as played, 1 at most), `splashes` heard (things gone into water) and the last one's `splash_loudness` and `splash_plop` (a small thing's plop, not a splash), the weather's `air` (1 dry; rain, snow and fog take the highs sooner) and `snow_cover` (deadening echoes off the ground), the weather heard: `rain_heard` (falling in the open), `roof_heard` (rain on the roof under cover) and `wind_heard` (their loudness, 0 none), `thunders` heard (one for each lightning strike within 20 km, late by its distance; `thunders_waiting`: seen, their sound still on its way) and the last one's `thunder` (`distance` metres, `delay` seconds, `gain`, `lowpass` Hz), "
         "`muted` (mute_sounds) and `gain` (what reaches the speakers now, of the mix: 0 muted, ramped), "
         "`ambience` (sounds played round and round heard now), `muffle` (Hz: the whole mix's lowpass; under water a few hundred), "
         "the `water` heard round the listener (`shore`, `sea` and `river` loudness about 0 to 1.5, `under` the surface, `depth` metres), "
         "the last one's `heard` (as play_sound returns), and the loaded sounds' lip sync (`lip_sync` {name: \"ready\", "
         "\"baking\" or \"none\"}; `lip_sync_baked` and `lip_sync_cached`: worked out by load_sound, or read from its cache, ever).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, false,
         [&state](const Json&, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("audio is not available");
             const AudioState& a = *state.audio;
             const audio::MixerStats s = a.mixer().stats();
             Json out = {{"device", a.device_name()},
                         {"sounds", a.names()},
                         {"listener", dvec(a.listener())},
                         {"voices", s.voices},
                         {"taps", s.taps},
                         {"frames", s.frames},
                         {"dropped", s.dropped},
                         {"stolen", s.stolen},
                         {"peak", s.peak},
                         {"reverb_seconds", s.reverb_seconds},
                         {"played", a.played()},
                         {"shots", a.shots()},
                         {"impacts", a.impacts()},
                         {"splashes", a.splashes()},
                         {"footfalls", a.footfalls()},
                         {"footfall_loudness", a.last_footfall_loudness()},
                         {"footfall_rate", a.last_footfall_rate()},
                         {"footfall_heard", a.last_footfall_heard()},
                         {"splash_loudness", a.last_splash_loudness()},
                         {"splash_plop", a.last_splash_small()},
                         {"air", a.air()},
                         {"snow_cover", a.snow_cover()},
                         {"rain_heard", a.weather_heard().rain},
                         {"roof_heard", a.weather_heard().roof},
                         {"wind_heard", a.weather_heard().wind},
                         {"thunders", a.thunders()},
                         {"thunders_waiting", a.thunders_waiting()},
                         {"thunder", {{"distance", a.last_thunder().distance},
                                      {"delay", a.last_thunder().delay},
                                      {"gain", a.last_thunder().gain},
                                      {"lowpass", a.last_thunder().lowpass}}},
                         {"ambience", s.ambience},
                         {"muffle", s.muffle},
                         {"muted", state.layout.muted()},
                         {"gain", s.gain},
                         {"water", {{"shore", a.water_heard().shore},
                                    {"sea", a.water_heard().sea},
                                    {"river", a.water_heard().river},
                                    {"under", a.water_heard().under},
                                    {"depth", a.water_heard().depth}}},
                         {"speed_of_sound", audio::k_speed_of_sound}};
             if (a.last()) {
                 out["heard"] = heard_json(*a.last(), a.listener(), a.listener());
                 out["heard"].erase("distance"); // (where it was made is not kept)
             }
             Json lips = Json::object();
             for (const std::string& name : a.names()) {
                 if (!a.path_of(name).empty()) lips[name] = AudioState::to_string(a.lips(name));
             }
             out["lip_sync"] = std::move(lips);
             out["lip_sync_baked"] = a.lips_baked();
             out["lip_sync_cached"] = a.lips_cached();
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
