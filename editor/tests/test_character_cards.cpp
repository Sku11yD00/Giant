// The Details panel's cards for characters (ui/character_cards.h) and what they set: each part's
// own look with its file's behind it, and an entity's own shapes and jiggle (world::EntityCharacter).
#include "../src/animation_state.h"
#include "../src/details_cards.h"
#include "../src/editor_commands.h"
#include "../src/growth_state.h"
#include "../src/mesh_library.h"
#include "../src/ui/cards.h"
#include "../src/ui/character_cards.h"

#include "giant_test.h"
#include "cc_face_test_files.h"
#include "fbx_test_files.h"
#include "gltf_test_files.h"

#include "giant/world/prefab.h"

#include <imgui.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// The two-joint arm with the shapes "smile" (resting at 0.25) and "blink", and clips moving them.
std::string shape_arm() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_character_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "arm.glb";
    geometry::testing::SkinOptions o;
    o.morphs = true;
    o.morph_clip = true;
    o.smile_rest = 0.25f;
    const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// A Character Creator face: two parts, both skin, one shape (Brow_Raise_In_L); and a picture beside it.
std::string hero_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_character_tests" / "hero";
    std::filesystem::create_directories(dir);
    { std::ofstream(dir / "Hero.fbx", std::ios::binary) << testing::face_fbx(); }
    { std::ofstream(dir / "Hero.json", std::ios::binary) << testing::k_face_json; }
    { std::ofstream(dir / "Hero_NMUILMask.png", std::ios::binary) << "png"; }
    return (dir / "Hero.fbx").generic_string();
}

struct Stage {
    MeshLibrary meshes{nullptr};
    AnimationState animation{nullptr};
    GrowthState growth;
    ai::CommandRegistry commands;
    EditorState state;
    world::EntityId arm = 0;
    explicit Stage(const std::string& file = shape_arm()) {
        state.meshes = &meshes;
        state.animation = &animation;
        state.growth = &growth;
        register_scene_commands(commands, state);
        register_animation_commands(commands, state);
        const ai::CommandResult made = run("create_entity", {{"shape", "mesh"}, {"mesh", file}});
        GIANT_CHECK(made.ok);
        if (made.ok) arm = made.value["id"].get<world::EntityId>();
        step(0.0);
    }
    ai::CommandResult run(const char* name, const Json& args, u64 group = 0) {
        ai::ExecuteOptions options;
        options.record_history = true;
        options.merge_group = group;
        return commands.execute(name, args, options);
    }
    ai::CommandResult character(Json c) { return run("set_entity", {{"id", arm}, {"character", std::move(c)}}); }
    void step(double seconds) { animation.update(state.scene, meshes, state.scene.take_changes(), seconds); }
    // A shape's weight as drawn now; nothing when it is not posed.
    std::optional<float> weight(usize t) const {
        const AnimationState::Animated* a = animation.find(arm);
        return a != nullptr && t < a->morphs.size() ? std::optional<float>(a->morphs[t]) : std::nullopt;
    }
};

// The scene written and read back; nothing if it is refused.
std::optional<world::Scene> read(const std::string& text) {
    world::Scene out;
    if (world::load_scene(text, out)) return std::nullopt;
    return out;
}

bool near(std::optional<float> a, float b) { return a.has_value() && std::fabs(*a - b) < 1e-4f; }

} // namespace

GIANT_TEST("character: its own shapes are worn at rest and over a clip, under a held one, saved, and undone") {
    Stage s;
    if (s.arm == 0) return;
    GIANT_CHECK(s.animation.find(s.arm) == nullptr); // (nothing to play: the file's mesh is drawn)
    // Worn with no clip at all.
    GIANT_CHECK(s.character({{"shapes", {{"blink", 0.6}}}}).ok);
    s.step(0.016);
    GIANT_CHECK(near(s.weight(1), 0.6f) && near(s.weight(0), 0.25f));
    // Over a clip that moves both.
    GIANT_CHECK(s.run("play_animation", {{"id", s.arm}, {"clip", "smile"}, {"blend_seconds", 0}, {"start", 0.5}}).ok);
    s.step(0.0);
    GIANT_CHECK(near(s.weight(0), 0.5f) && near(s.weight(1), 0.6f));
    // A command's hold goes over it, and gives it back.
    GIANT_CHECK(s.run("set_morphs", {{"id", s.arm}, {"weights", {{"blink", 0.1}}}}).ok);
    GIANT_CHECK(near(s.weight(1), 0.1f));
    GIANT_CHECK(s.run("set_morphs", {{"id", s.arm}, {"weights", {{"blink", nullptr}}}}).ok);
    GIANT_CHECK(near(s.weight(1), 0.6f));
    // Read back, and through a scene file.
    const auto got = s.run("get_entity", {{"id", s.arm}});
    GIANT_CHECK(got.ok && got.value["character"]["shapes"].size() == 1);
    const world::EntityCharacter kept = s.state.scene.find(s.arm)->character;
    const auto loaded = read(world::save_scene(s.state.scene));
    GIANT_CHECK(loaded.has_value() && loaded->find(s.arm) != nullptr && loaded->find(s.arm)->character == kept);
    // Undone and done again.
    GIANT_CHECK(s.character({{"clear_shapes", true}}).ok);
    s.step(0.0);
    GIANT_CHECK(near(s.weight(1), 0.25f)); // (the clip's)
    GIANT_CHECK(s.commands.undo());
    s.step(0.0);
    GIANT_CHECK(near(s.weight(1), 0.6f));
}

GIANT_TEST("character: shapes let go with nothing to play, it is drawn from its file again; wrong ones are refused") {
    Stage s;
    if (s.arm == 0) return;
    GIANT_CHECK(s.character({{"shapes", {{"blink", 0.6}, {"smile", -0.5}}}}).ok);
    s.step(0.016);
    GIANT_CHECK(near(s.weight(0), -0.5f));
    GIANT_CHECK(s.character({{"shapes", {{"blink", nullptr}, {"smile", nullptr}}}}).ok);
    s.step(0.016);
    GIANT_CHECK(s.animation.find(s.arm) == nullptr);
    GIANT_CHECK(s.state.scene.find(s.arm)->character == world::EntityCharacter{});
    // One set to its rest weight changes nothing: not posed for it.
    GIANT_CHECK(s.character({{"shapes", {{"smile", 0.25}}}}).ok);
    s.step(0.016);
    GIANT_CHECK(s.animation.find(s.arm) == nullptr);
    GIANT_CHECK(!s.character({{"shapes", {{"nose", 1}}}}).ok);
    GIANT_CHECK(!s.character({{"shapes", {{"smile", 11}}}}).ok);
    GIANT_CHECK(!s.character({{"shapes", {{"smile", "big"}}}}).ok);
    GIANT_CHECK(!s.character({{"jiggle_hz", 0.1}}).ok);
    GIANT_CHECK(!s.character({{"bounce", 1}}).ok);
    const world::EntityCharacter before = s.state.scene.find(s.arm)->character;
    GIANT_CHECK(!s.character({{"shapes", {{"blink", 1}, {"nose", 1}}}}).ok);
    GIANT_CHECK(s.state.scene.find(s.arm)->character == before); // (all or nothing)
    const auto cube = s.run("create_entity", {{"shape", "cube"}});
    GIANT_CHECK(cube.ok && !s.run("set_entity", {{"id", cube.value["id"]}, {"character", {{"shapes", {{"smile", 1}}}}}}).ok);
}

GIANT_TEST("character: its own jiggle goes over the editor's; off for all is off; null gives it back; a prefab's copy may differ") {
    JiggleSettings all;
    world::EntityCharacter own;
    GIANT_CHECK(AnimationState::jiggle_of(all, own).on && AnimationState::jiggle_of(all, own).amount == all.amount);
    own.jiggle_amount = 2.0f;
    own.jiggle_hz = 1.0f;
    GIANT_CHECK(AnimationState::jiggle_of(all, own).amount == 2.0f && AnimationState::jiggle_of(all, own).hz == 1.0f &&
                AnimationState::jiggle_of(all, own).damping == all.damping);
    own.jiggle = false;
    GIANT_CHECK(!AnimationState::jiggle_of(all, own).on);
    own.jiggle = true;
    all.on = false;
    GIANT_CHECK(!AnimationState::jiggle_of(all, own).on);

    Stage s;
    if (s.arm == 0) return;
    GIANT_CHECK(s.character({{"jiggle", false}, {"jiggle_amount", 0}, {"jiggle_damping", 0.05}}).ok);
    const world::EntityCharacter& set = s.state.scene.find(s.arm)->character;
    GIANT_CHECK(set.jiggle == std::optional<bool>(false) && set.jiggle_amount == std::optional<float>(0.0f));
    const auto loaded = read(world::save_scene(s.state.scene));
    GIANT_CHECK(loaded.has_value() && loaded->find(s.arm)->character == set);
    GIANT_CHECK(s.character({{"jiggle", nullptr}, {"jiggle_amount", nullptr}, {"jiggle_damping", nullptr}}).ok);
    GIANT_CHECK(s.state.scene.find(s.arm)->character == world::EntityCharacter{});
    world::Entity part, member;
    member.character.jiggle_amount = 2.0f;
    GIANT_CHECK((world::prefab_overrides(member, part) & world::prefab_bit(world::PrefabField::character)) != 0);
    world::copy_prefab_field(world::PrefabField::character, member, part);
    GIANT_CHECK(part.character == member.character);
}

GIANT_TEST("character: a scene file with broken shapes or jiggle is refused, not crashed on") {
    Stage s;
    if (s.arm == 0) return;
    GIANT_CHECK(s.character({{"shapes", {{"blink", 0.5}}}, {"jiggle_hz", 3}}).ok);
    const Json good = Json::parse(world::save_scene(s.state.scene));
    const auto reads = [&good](const Json& character) {
        Json j = good;
        j["entities"][0]["character"] = character;
        return read(j.dump()).has_value();
    };
    GIANT_CHECK(reads(good["entities"][0]["character"]));
    GIANT_CHECK(reads(Json::object()));
    // Written by hand out of order: read sorted, so that each is found and one put back is gone.
    Json j = good;
    j["entities"][0]["character"] = Json{{"shapes", {{"blink", 0.5}, {"smile", 1}}}};
    std::string text = j.dump();
    const std::string sorted = "\"blink\":0.5,\"smile\":1";
    GIANT_CHECK(text.find(sorted) != std::string::npos);
    if (const usize at = text.find(sorted); at != std::string::npos) text.replace(at, sorted.size(), "\"smile\":1,\"blink\":0.5");
    const auto turned = read(text);
    GIANT_CHECK(turned.has_value() && turned->entities()[0].character.shapes.size() == 2 && turned->entities()[0].character.shapes[0].name == "blink");
    for (const Json& bad : {Json(3), Json::array(), Json{{"shapes", 1}}, Json{{"shapes", {{"a", "b"}}}}, Json{{"shapes", {{"a", 1e9}}}},
                            Json{{"shapes", {{"", 0.5}}}}, Json{{"shapes", {{std::string(5000, 'x'), 0.5}}}}, Json{{"jiggle", 2}},
                            Json{{"jiggle_hz", 0}}, Json{{"jiggle_hz", nullptr}}, Json{{"jiggle_amount", 4}}, Json{{"other", 1}}}) {
        GIANT_CHECK(!reads(bad));
    }
    Json many = Json::object();
    for (usize i = 0; i <= world::k_max_entity_shapes; ++i) many["shapes"]["s" + std::to_string(i)] = 0.1;
    GIANT_CHECK(!reads(many));
}

namespace {

// A head (first part), arms and two eyes, as a character's file has them.
MeshLibrary::Mesh body_mesh() {
    MeshLibrary::Mesh m;
    m.path = "body.fbx";
    world::Material head;
    head.skin = world::SkinLook{};
    head.skin->gloss = 0.85f;
    world::Material arm = head;
    arm.skin->gloss = 0.6f;
    world::Material eye;
    eye.eye = world::EyeLook{};
    eye.eye->painted = true;
    world::Material lash;
    lash.hair_cards = world::HairCardLook{};
    m.material = head;
    for (const auto& [name, look] : {std::pair{"Head", head}, std::pair{"Arm", arm}, std::pair{"Eye_L", eye}, std::pair{"Eye_R", eye},
                                     std::pair{"Lash", lash}, std::pair{"Shell", eye}}) {
        MeshLibrary::Part p;
        p.name = name;
        p.material = look;
        p.hidden = p.name == "Shell";
        m.parts.push_back(std::move(p));
    }
    return m;
}

} // namespace

GIANT_TEST("character cards: each part's look with its file's behind it; an edit goes to every part, a reset to each one's own") {
    const MeshLibrary::Mesh mesh = body_mesh();
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.material = *mesh.material;
    const std::vector<CharacterPart> skin = character_parts(e, &mesh, CharacterLook::skin);
    GIANT_CHECK(skin.size() == 2 && skin[0].own && skin[0].name == "Head" && !skin[1].own && skin[1].name == "Arm");
    GIANT_CHECK(character_parts(e, &mesh, CharacterLook::eye).size() == 2); // (the hidden shell is not drawn)
    GIANT_CHECK(character_parts(e, &mesh, CharacterLook::hair_cards).size() == 1);
    if (skin.size() != 2) return;
    const Json set = look_edit(skin, CharacterLook::skin, "gloss", Json(0.3));
    GIANT_CHECK(set["skin"]["gloss"] == 0.3 && set["parts"]["Arm"]["skin"]["gloss"] == 0.3 && set.size() == 2);
    const Json back = look_edit(skin, CharacterLook::skin, "gloss", std::nullopt);
    GIANT_CHECK(back["skin"]["gloss"].get<float>() == 0.85f && back["parts"]["Arm"]["skin"]["gloss"].get<float>() == 0.6f);
    const Json nested = look_edit(std::span(skin).first(1), CharacterLook::skin, "shine.cavity", Json(0.2));
    GIANT_CHECK(nested["skin"]["shine"]["cavity"] == 0.2 && !nested.contains("parts"));
    // A field the file's json leaves out goes back to the look's default.
    const auto lash = character_parts(e, &mesh, CharacterLook::hair_cards);
    GIANT_CHECK(look_edit(lash, CharacterLook::hair_cards, "recolor", std::nullopt)["parts"]["Lash"]["hair_cards"]["recolor"] == 0.0);
    // An entity's own look for a part, and a part whose look it took off.
    e.parts.push_back({"Arm", world::Material{}});
    GIANT_CHECK(character_parts(e, &mesh, CharacterLook::skin).size() == 1);
    e.parts.push_back({"Shell", *mesh.parts[5].material});
    GIANT_CHECK(character_parts(e, &mesh, CharacterLook::eye).size() == 3);
    // Skin with no file behind it: the look's defaults are automatic.
    world::Entity ball;
    ball.material.skin = world::SkinLook{};
    ball.material.skin->gloss = 0.2f;
    const auto alone = character_parts(ball, nullptr, CharacterLook::skin);
    GIANT_CHECK(alone.size() == 1 && alone[0].file == nullptr && look_automatic(alone[0], CharacterLook::skin)["gloss"] == 1.0);
    GIANT_CHECK(character_parts(world::Entity{}, nullptr, CharacterLook::skin).empty());
    GIANT_CHECK(shown_shape("Mouth_Smile_L") && !shown_shape("soft:belly:x") && !shown_shape("swell:CC_Base_L_Breast") && !shown_shape(""));
}

namespace {

// `open`: every card and fold opened again (clicks on their headers close them). Returns how far down it goes.
float frame(ImVec2 mouse, bool down, Stage& s, Cards& cards, DetailsEdit& edit, bool open = false) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(700, 3000);
    io.DeltaTime = 1.0f / 60.0f;
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(420, 3000));
    ImGui::Begin("character cards test", nullptr, ImGuiWindowFlags_NoDecoration);
    if (open) ImGui::GetStateStorage()->SetAllInt(1);
    for (const DetailsCardSpec& card : s.state.details_cards.cards()) {
        const world::Entity* e = s.state.scene.find(s.arm);
        if (e == nullptr) break;
        if (card.shows && !card.shows(*e)) continue;
        ImGui::PushID(card.title.c_str());
        if (cards.begin(card.title, card.icon, std::span<const std::string>(card.settings), card.about)) {
            card.draw(*e, edit);
            cards.end();
        }
        ImGui::PopID();
    }
    const float bottom = ImGui::GetCursorScreenPos().y;
    ImGui::End();
    ImGui::Render();
    return bottom;
}

} // namespace

GIANT_TEST("character cards: shown for what has them, once each") {
    Stage s;
    if (s.arm == 0) return;
    const usize others = s.state.details_cards.cards().size(); // (the scene's own: grime)
    add_character_cards(s.state);
    add_character_cards(s.state); // (a second time adds nothing)
    GIANT_CHECK(s.state.details_cards.cards().size() == others + 5);
    const auto shown = [&s](const char* title) { return s.state.details_cards.find(title)->shows(*s.state.scene.find(s.arm)); };
    GIANT_CHECK(!shown("Skin") && !shown("Eyes and hair cards") && shown("Face and body shapes") && shown("Jiggle and growth"));
    GIANT_CHECK(s.run("set_entity", {{"id", s.arm}, {"skin", Json::object()}}).ok);
    GIANT_CHECK(shown("Skin"));
    // The mouth's card: for a part whose colour picture has shading worked in. Its settings go
    // through set_entity's maps, one field at a time, and back to the file's (here: the defaults).
    GIANT_CHECK(!shown("Mouth and face shading"));
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_character_tests";
    { std::ofstream(dir / "teeth.png", std::ios::binary) << "png"; }
    Json maps = Json::object();
    maps["base_color"] = (dir / "teeth.png").generic_string();
    maps["shade"]["kinds"] = (dir / "teeth.png").generic_string();
    maps["shade"]["second_brightness"] = 0.6;
    GIANT_CHECK(s.run("set_entity", {{"id", s.arm}, {"maps", maps}}).ok);
    GIANT_CHECK(shown("Mouth and face shading"));
    {
        const world::Entity as_shown = *s.state.scene.find(s.arm);
        const std::vector<CharacterPart> parts = character_parts(as_shown, s.meshes.find_normalized(as_shown.mesh), CharacterLook::colour_shade);
        GIANT_CHECK(parts.size() == 1 && parts[0].own);
        Json edit = look_edit(parts, CharacterLook::colour_shade, "shade.brightness", Json(0.5));
        GIANT_CHECK(edit["maps"]["shade"]["brightness"] == 0.5 && edit.size() == 1);
        edit["id"] = s.arm;
        GIANT_CHECK(s.run("set_entity", edit).ok);
        const world::ColourShade& now = s.state.scene.find(s.arm)->material.maps.shade;
        GIANT_CHECK(now.brightness[0] == 0.5f && now.brightness[1] == 0.6f && !now.kinds.empty());
        Json back = look_edit(parts, CharacterLook::colour_shade, "shade.second_brightness", std::nullopt);
        GIANT_CHECK(back["maps"]["shade"]["second_brightness"] == 1.0);
        back["id"] = s.arm;
        GIANT_CHECK(s.run("set_entity", back).ok && s.state.scene.find(s.arm)->material.maps.shade.brightness[1] == 1.0f);
        GIANT_CHECK(shown("Mouth and face shading")); // (still: it names its image)
    }
    s.state.growth = nullptr; // (and no soft parts: nothing on it)
    GIANT_CHECK(!shown("Jiggle and growth"));
}

GIANT_TEST("character cards: a part put back to its file's look keeps none of its own; a file's value a hair past a limit goes back") {
    Stage s(hero_file());
    const MeshLibrary::Mesh* mesh = s.meshes.find(hero_file());
    GIANT_CHECK(s.arm != 0 && mesh != nullptr && mesh->parts.size() == 2);
    if (s.arm == 0 || mesh == nullptr || mesh->parts.size() != 2) return;
    const auto entity = [&s]() -> const world::Entity& { return *s.state.scene.find(s.arm); };
    const auto put = [&](std::string_view field, const std::optional<Json>& value) {
        Json args = look_edit(character_parts(entity(), mesh, CharacterLook::skin), CharacterLook::skin, field, value);
        args["id"] = s.arm;
        const auto r = s.run("set_entity", args);
        if (!r.ok) std::printf("       %s\n", r.error.c_str());
        return r.ok;
    };
    GIANT_CHECK(character_parts(entity(), mesh, CharacterLook::skin).size() == 2);
    const world::Entity as_placed = entity();
    GIANT_CHECK(put("gloss", Json(0.123)) && entity().parts.size() == 1 && entity().material.skin->gloss == 0.123f);
    GIANT_CHECK(put("gloss", std::nullopt) && entity() == as_placed);
    // Every setting to both its ends and back, each taken: (limits as floats are not the schema's.)
    for (const char* field : {"scatter", "strength", "transmission", "gloss", "lobe_mix", "detail_strength", "displacement_depth"}) {
        for (const double v : {static_cast<double>(0.1f) * 100.0, -1.0}) GIANT_CHECK(put(field, Json(v))); // (held to the field's own range)
        GIANT_CHECK(put(field, std::nullopt));
    }
    GIANT_CHECK(entity() == as_placed);
    GIANT_CHECK(!s.character({{"shapes", {{"soft:belly:x", 1}}}}).ok);
}

GIANT_TEST("character cards: stressed: random clicks and drags on every control, each change one that works, each drag one undo step") {
    Stage s(hero_file());
    const MeshLibrary::Mesh* mesh = s.meshes.find(hero_file());
    if (s.arm == 0 || mesh == nullptr || mesh->parts.size() != 2) return;
    add_character_cards(s.state);
    const std::string picture = (std::filesystem::path(hero_file()).parent_path() / "Hero_NMUILMask.png").generic_string();
    const Json looks[] = {
        {{"skin", {{"detail_normal", picture}, {"displacement", picture}, {"shine", {{"cavity_map", picture}, {"areas", {{{"mask", picture}, {"gloss", {1, 1, 1, 1}}}}}}}}}},
        {{"eye", {{"painted", true}, {"limbal_to", 1.5}, {"white_to", 1.5}, {"shade_to", 0.9}}}},
        {{"hair_cards", {{"id_map", picture}, {"flow_map", picture}, {"root_map", picture}}}},
    };
    const std::string second = mesh->parts[1].name;

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    Cards cards;
    usize sent = 0, refused = 0, drags = 0;
    std::map<std::string, usize> fields;
    std::string why;
    u64 epoch = 1;
    DetailsEdit edit;
    edit.run = [&](std::string_view command, Json args) {
        if (command != "set_entity") return; // (growth: needs a simulation)
        ++sent;
        for (const char* k : {"skin", "eye", "hair_cards", "character"}) {
            if (!args.contains(k)) continue;
            for (const auto& [name, v] : args[k].items()) ++fields[std::string(k) + "." + name];
        }
        const auto r = s.run("set_entity", args, (static_cast<u64>(ImGui::GetItemID()) << 32) | epoch); // (as EditorPanels::edit_group)
        if (!r.ok) {
            ++refused;
            why = r.error;
        }
    };
    edit.set = [&](std::string_view field, Json value) { edit.run("set_entity", {{"id", s.arm}, {std::string(field), std::move(value)}}); };
    std::mt19937 rng(12);
    std::uniform_real_distribution<float> x(0.0f, 300.0f), y(0.0f, 1.0f), dx(-250.0f, 250.0f);
    for (int round = 0; round < 1500; ++round) {
        if (round % 100 == 0) {
            const auto wear = [&] {
                Json args = looks[(round / 100) % 3];
                args["parts"] = Json::object();
                args["parts"][second] = looks[(round / 100) % 3];
                args["id"] = s.arm;
                const auto r = s.run("set_entity", args);
                if (!r.ok) std::printf("       %s\n", r.error.c_str());
                GIANT_CHECK(r.ok);
            };
            wear();
            // (A fold never clicked is not in the storage `open` turns on: each is clicked once.)
            for (float row = 0.0f; round < 300 && row < 2000.0f; row += 7.0f) {
                frame(ImVec2(20, row), false, s, cards, edit, true);
                frame(ImVec2(20, row), true, s, cards, edit);
                frame(ImVec2(20, row), false, s, cards, edit);
            }
            wear();
        }
        const float bottom = frame(ImVec2(-100, -100), false, s, cards, edit, true);
        const ImVec2 at(x(rng), y(rng) * bottom);
        frame(at, false, s, cards, edit);
        const world::Entity before = *s.state.scene.find(s.arm);
        ++epoch;
        const usize sent_before = sent;
        frame(at, true, s, cards, edit);
        const float by = round % 4 != 0 ? dx(rng) : 0.0f;
        for (const float t : {0.3f, 0.6f, 1.0f}) frame(ImVec2(at.x + by * t, at.y), true, s, cards, edit);
        frame(ImVec2(at.x + by, at.y), false, s, cards, edit);
        s.step(0.016);
        if (sent > sent_before && !(before == *s.state.scene.find(s.arm))) {
            const world::Entity after = *s.state.scene.find(s.arm);
            GIANT_CHECK(s.commands.undo() && *s.state.scene.find(s.arm) == before); // (however many frames it took)
            GIANT_CHECK(s.commands.redo() && *s.state.scene.find(s.arm) == after);
            ++drags;
        }
    }
    std::printf("       %zu changes sent in %zu drags and clicks, %zu refused %s\n      ", sent, drags, refused, why.c_str());
    for (const auto& [name, n] : fields) std::printf(" %s %zu", name.c_str(), n);
    std::printf("\n");
    GIANT_CHECK(drags > 200);
    GIANT_CHECK(refused == 0);
    GIANT_CHECK(fields.size() >= 45); // (of the 53 the cards hold)
    for (const char* k : {"skin.shine", "skin.lobe_roughness", "hair_cards.dyes", "eye.limbal_from", "character.shapes"}) GIANT_CHECK(fields[k] > 0);
    GIANT_CHECK(read(world::save_scene(s.state.scene)).has_value());
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("character: stressed, a thousand random shape sets, undos and clips never leave a weight behind") {
    Stage s;
    if (s.arm == 0) return;
    std::mt19937 rng(5);
    const char* const names[] = {"smile", "blink"};
    for (int i = 0; i < 1000; ++i) {
        Json shapes = Json::object();
        const auto what = rng() % 6;
        const float w = static_cast<float>(static_cast<int>(rng() % 2001) - 1000) / 100.0f;
        if (what < 3) shapes[names[rng() % 2]] = w;
        else if (what == 3) shapes[names[rng() % 2]] = nullptr;
        if (what < 4) GIANT_CHECK(s.character({{"shapes", shapes}}).ok);
        else if (what == 4) (void)s.commands.undo();
        else GIANT_CHECK(s.run("set_animation", {{"id", s.arm}, {"clip", rng() % 2 == 0 ? "" : "smile"}}).ok);
        s.step(0.01);
        const world::Entity* e = s.state.scene.find(s.arm);
        if (e == nullptr) { // (undone past its making)
            GIANT_CHECK(s.commands.redo());
            s.step(0.01);
            continue;
        }
        for (const world::ShapeWeight& own : e->character.shapes) {
            const usize t = own.name == "smile" ? 0 : 1;
            const auto now = s.weight(t);
            GIANT_CHECK(now ? near(now, own.weight) : own.name == "smile" && own.weight == 0.25f);
        }
    }
}
