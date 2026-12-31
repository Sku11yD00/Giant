// The Game panel's Autosave and How far the world loads, and the Picture panel's Graphics level
// (ui/run_sections.h), clicked and dragged in a window without a GPU over the real commands.
#include "../src/editor_commands.h"
#include "../src/far_ground.h"
#include "../src/game_menus.h"
#include "../src/game_saves.h"
#include "../src/scatter_placer.h"
#include "../src/ui/cards.h"
#include "../src/ui/run_sections.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Stage {
    ai::CommandRegistry commands;
    EditorState state;
    GameSaves saves;
    WorldStreaming world;
    ScatterPlacer scatter;
    FarGround far{nullptr};
    std::optional<GameMenus> menus;
    ImGuiContext* context = ImGui::CreateContext();
    std::vector<std::pair<std::string, Json>> ran;
    ImVec2 mouse{-100.0f, -100.0f};
    bool down = false;
    float bottom = 0.0f;
    const PanelSection* section = nullptr;
    Cards cards;
    std::string said; // every text of the last frame

    Stage() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigInputTrickleEventQueue = false;
        register_editor_commands(commands, state);
        GIANT_CHECK(add_run_sections(state) && !add_run_sections(state));
    }
    ~Stage() { ImGui::DestroyContext(context); }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    void there() {
        state.saves = &saves;
        state.world = &world;
        state.scatter = &scatter;
        state.far_ground = &far;
        state.menus = &menus.emplace(state);
    }
    void show(const char* panel, const char* title) {
        section = nullptr;
        for (const PanelSection* s : state.sections.of(panel)) {
            if (s->title == title) section = s;
        }
        GIANT_CHECK(section != nullptr);
        draw();
    }
    void draw() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(700, 600);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(300, 600));
        ImGui::Begin("panel", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::PushItemWidth(150.0f);
        ImGui::LogToBuffer();
        DetailsEdit edit;
        edit.run = [this](std::string_view command, Json args) {
            const ai::CommandResult r = commands.execute(std::string(command), args, {0, true});
            if (!r.ok) std::printf("  %s: %s\n", std::string(command).c_str(), r.error.c_str());
            GIANT_CHECK(r.ok);
            ran.emplace_back(std::string(command), std::move(args));
        };
        if (section != nullptr && cards.begin(section->title, section->icon, std::span<const std::string>(section->settings), section->about)) {
            section->draw(edit);
            cards.end();
        }
        said = GImGui->LogBuffer.c_str();
        ImGui::LogFinish();
        bottom = ImGui::GetCursorScreenPos().y;
        ImGui::End();
        ImGui::Render();
    }
    std::optional<ImVec2> find(const char* label, const char* in = nullptr) {
        const ImGuiID window = ImGui::FindWindowByName("panel")->ID;
        const ImGuiID id = ImHashStr(label, 0, in != nullptr ? ImHashStr(in, 0, window) : window);
        for (float y = 2.0f; y < bottom; y += 5.0f) {
            mouse = ImVec2(70.0f, y);
            draw();
            draw();
            if (GImGui->HoveredId == id) return mouse;
        }
        std::printf("  no control %s\n", label);
        return std::nullopt;
    }
    bool pull_in(const char* in, const char* label) {
        if (!find(label, in)) return false;
        down = true;
        draw();
        down = false;
        draw();
        draw();
        return true;
    }
    // The dot that puts `label` back as it comes.
    bool reset(const char* label) {
        const ImGuiID id = ImHashStr("##reset", 0, ImHashStr(label, 0, ImGui::FindWindowByName("panel")->ID));
        for (float y = 2.0f; y < bottom; y += 5.0f) {
            for (float x = 4.0f; x < 40.0f; x += 4.0f) {
                mouse = ImVec2(x, y);
                draw();
                if (GImGui->HoveredId != id) continue;
                down = true;
                draw();
                down = false;
                draw();
                draw();
                return true;
            }
        }
        return false;
    }
    // Pressed, pulled `by` points over ten frames, and let go.
    bool pull(const char* label, float by) {
        const std::optional<ImVec2> at = find(label);
        if (!at) return false;
        down = true;
        draw();
        for (int i = 1; i <= 10 && by != 0.0f; ++i) {
            mouse.x = at->x + by * static_cast<float>(i) / 10.0f;
            draw();
        }
        down = false;
        draw();
        draw();
        return true;
    }
};

} // namespace

GIANT_TEST("run sections: with nothing there each says so; what they take as it comes is what it is") {
    Stage s;
    int ours = 0;
    for (const char* panel : {"Game", "Picture"}) {
        for (const PanelSection* one : s.state.sections.of(panel)) {
            s.section = one;
            s.draw();
            s.draw(); // (a window's first frame is not drawn)
            // (Others have sections there too.)
            if (one->title == "Autosave" || one->title == "How far the world loads" || one->title == "Graphics level") {
                ++ours;
                GIANT_CHECK(s.said.find("Not now") != std::string::npos);
            }
        }
    }
    GIANT_CHECK(ours == 3 && s.ran.empty() && s.saves.autosave_seconds == 300.0 && s.scatter.radius == 2048.0);
}

GIANT_TEST("run sections: autosave off, on, and its time dragged; the world's distances set once, when let go") {
    Stage s;
    s.there();
    s.show("Game", "Autosave");
    GIANT_CHECK(s.pull("Saves by itself", 0.0f) && s.saves.autosave_seconds == 0.0);
    GIANT_CHECK(s.pull("Saves by itself", 0.0f) && s.saves.autosave_seconds == 300.0);
    s.ran.clear();
    GIANT_CHECK(s.pull("Every", 40.0f) && s.saves.autosave_seconds > 330.0 && s.saves.autosave_seconds <= 7200.0 && s.ran.size() == 1);

    // Kept with the scene, one undo step, and in force at once; a session's own is said, and gives way.
    GIANT_CHECK(s.state.scene.run.autosave_seconds == s.saves.autosave_seconds && s.said.find("for now") == std::string::npos);
    const auto ok = [&s](const char* name, const Json& args) { return s.commands.execute(name, args, {}).ok; };
    const double dragged = s.saves.autosave_seconds;
    GIANT_CHECK(ok("undo", Json::object()) && s.saves.autosave_seconds == 300.0 && ok("redo", Json::object()) && s.saves.autosave_seconds == dragged);
    GIANT_CHECK(ok("set_autosave", {{"seconds", 0}}) && s.state.scene.run.autosave_seconds == dragged);
    s.draw();
    GIANT_CHECK(s.said.find("off for now") != std::string::npos && s.said.find("[x] Saves by itself") != std::string::npos);
    const usize steps = s.commands.execute("get_history", Json::object(), {}).value["undo"].size();
    GIANT_CHECK(s.pull_in("autosave_seconds", "Use the world's") && s.saves.autosave_seconds == dragged && s.said.find("for now") == std::string::npos);
    GIANT_CHECK(s.commands.execute("get_history", Json::object(), {}).value["undo"].size() == steps);
    GIANT_CHECK(ok("set_autosave", {{"seconds", 10}}));
    s.draw();
    GIANT_CHECK(s.said.find("at 10 seconds for now") != std::string::npos);
    follow_run_settings(s.state);
    GIANT_CHECK(s.saves.autosave_seconds == 10.0 && ok("set_run_settings", {{"autosave_seconds", dragged}}) && s.saves.autosave_seconds == dragged);
    GIANT_CHECK(s.reset("Every") && s.saves.autosave_seconds == 300.0 && !s.reset("Every"));
    GIANT_CHECK(s.said.find("Only in a world") != std::string::npos);

    s.show("Game", "How far the world loads");
    s.ran.clear();
    GIANT_CHECK(s.pull("Things and ground", 30.0f) && s.world.settings.load_radius != 1536.0 && s.ran.size() == 1);
    GIANT_CHECK(s.pull("Plants", 30.0f) && s.scatter.radius != 2048.0 && s.ran.size() == 2);
    GIANT_CHECK(s.pull("Far ground", 30.0f) && s.far.settings.radius[1] != 32768.0 && s.ran.size() == 3);
    // Its ends are ones the command takes.
    for (const char* label : {"Things and ground", "Plants", "Far ground"}) GIANT_CHECK(s.pull(label, 900.0f) && s.pull(label, -900.0f));
    GIANT_CHECK(s.world.settings.load_radius == 64.0 && s.scatter.radius == 128.0);
    // Put back, each is as a new one of its kind comes, and has no dot any more.
    for (const char* label : {"Things and ground", "Plants", "Far ground"}) GIANT_CHECK(s.reset(label) && !s.reset(label));
    GIANT_CHECK(s.world.settings.load_radius == StreamingSettings{}.load_radius && s.scatter.radius == ScatterPlacer{}.radius && s.far.settings.radius[1] == FarGroundSettings{}.radius[1]);
    // Nearer than the far ground can end: what is drawn is said.
    GIANT_CHECK(ok("set_run_settings", {{"far_radius", 0}}));
    s.draw();
    GIANT_CHECK(s.said.find("Drawn to 8192 m") != std::string::npos && ok("set_run_settings", {{"far_radius", nullptr}}));
    // Another world opened brings its own, and only what differs is set.
    s.ran.clear();
    GIANT_CHECK(ok("set_world_streaming", {{"scatter_radius", 500}}) && s.scatter.radius == 500.0);
    s.draw();
    GIANT_CHECK(s.said.find("at 500 m for now") != std::string::npos && s.said.find("2048 m") != std::string::npos && s.said.find("Drawn to") == std::string::npos);
    s.state.scene.run.load_radius = 4000.0;
    follow_run_settings(s.state);
    GIANT_CHECK(s.world.settings.load_radius == 4000.0 && s.scatter.radius == 500.0);
    const Json said = s.commands.execute("get_run_settings", Json::object(), {}).value;
    GIANT_CHECK(said["load_radius"] == 4000.0 && said["plant_radius"] == 2048.0 && said["in_force"]["plant_radius"] == 500.0);
    for (const Json& bad : {Json{{"load_radius", 10}}, Json{{"plant_radius", 99999}}, Json{{"autosave_seconds", -1}}, Json{{"far", 1}}}) GIANT_CHECK(!ok("set_run_settings", bad));
    // As new, what each part has by itself is what the world's settings say.
    GIANT_CHECK(world::RunSettings{}.autosave_seconds == GameSaves{}.autosave_seconds && world::RunSettings{}.load_radius == StreamingSettings{}.load_radius);
    GIANT_CHECK(world::RunSettings{}.plant_radius == ScatterPlacer{}.radius && world::RunSettings{}.far_radius == FarGroundSettings{}.radius[1]);
}

GIANT_TEST("run sections: the graphics level picked by hand, and put back to the PC's own") {
    Stage s;
    s.there();
    s.show("Picture", "Graphics level");
    const auto pick = [&s](int row) {
        GIANT_CHECK(s.pull("Level", 0.0f) && !GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window != nullptr);
        if (GImGui->OpenPopupStack.empty() || GImGui->OpenPopupStack.back().Window == nullptr) return;
        const ImGuiWindow* popup = GImGui->OpenPopupStack.back().Window;
        s.mouse = ImVec2(popup->Pos.x + 30.0f, popup->Pos.y + ImGui::GetStyle().WindowPadding.y + 6.0f + static_cast<float>(row) * ImGui::GetTextLineHeightWithSpacing());
        s.draw();
        s.down = true;
        s.draw();
        s.down = false;
        s.draw();
        s.draw();
    };
    pick(1); // (Auto is first, then Low)
    GIANT_CHECK(!s.menus->settings().graphics_auto && s.menus->settings().graphics == render::GraphicsQuality::low);
    pick(4);
    GIANT_CHECK(s.menus->settings().graphics == render::GraphicsQuality::ultra);
    // What automatic would be is the PC's own, whatever is picked by hand.
    GIANT_CHECK(s.pull("Level", 0.0f));
    const usize picks = s.said.find("Auto picks ");
    GIANT_CHECK(picks != std::string::npos);
    if (picks == std::string::npos) return;
    const std::string own = s.said.substr(picks + 11, s.said.find(' ', picks + 11) - picks - 11);
    GIANT_CHECK(own != "Ultra" && s.said.find("Auto (" + own + ")") != std::string::npos);
    s.mouse = ImVec2(-100.0f, -100.0f);
    s.down = true;
    s.draw();
    s.down = false;
    s.draw();
    s.draw();
    pick(0);
    GIANT_CHECK(s.menus->settings().graphics_auto && s.menus->settings().graphics == s.menus->graphics_pick().quality);
    pick(4);
    GIANT_CHECK(s.reset("Level") && s.menus->settings().graphics_auto);
}
