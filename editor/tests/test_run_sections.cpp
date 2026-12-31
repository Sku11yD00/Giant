// The Game panel's Autosave and How far the world loads, and the Picture panel's Graphics level
// (ui/run_sections.h), clicked and dragged in a window without a GPU over the real commands.
#include "../src/editor_commands.h"
#include "../src/far_ground.h"
#include "../src/game_menus.h"
#include "../src/game_saves.h"
#include "../src/scatter_placer.h"
#include "../src/ui/run_sections.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <optional>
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
        ImGui::Indent(16.0f); // (a card's margin, where the reset dots are)
        DetailsEdit edit;
        edit.run = [this](std::string_view command, Json args) {
            const ai::CommandResult r = commands.execute(std::string(command), args, {0, true});
            if (!r.ok) std::printf("  %s: %s\n", std::string(command).c_str(), r.error.c_str());
            GIANT_CHECK(r.ok);
            ran.emplace_back(std::string(command), std::move(args));
        };
        if (section != nullptr) section->draw(edit);
        bottom = ImGui::GetCursorScreenPos().y;
        ImGui::End();
        ImGui::Render();
    }
    std::optional<ImVec2> find(const char* label) {
        const ImGuiID id = ImHashStr(label, 0, ImGui::FindWindowByName("panel")->ID);
        for (float y = 2.0f; y < bottom; y += 5.0f) {
            mouse = ImVec2(70.0f, y);
            draw();
            draw();
            if (GImGui->HoveredId == id) return mouse;
        }
        std::printf("  no control %s\n", label);
        return std::nullopt;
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
    for (const char* panel : {"Game", "Picture"}) {
        for (const PanelSection* one : s.state.sections.of(panel)) {
            s.section = one;
            s.draw();
        }
    }
    GIANT_CHECK(s.ran.empty() && s.saves.autosave_seconds == 300.0 && s.scatter.radius == 2048.0);
}

GIANT_TEST("run sections: autosave off, on, and its time dragged; the world's distances set once, when let go") {
    Stage s;
    s.there();
    s.show("Game", "Autosave");
    GIANT_CHECK(s.pull("Saves by itself", 0.0f) && s.saves.autosave_seconds == 0.0);
    GIANT_CHECK(s.pull("Saves by itself", 0.0f) && s.saves.autosave_seconds == 300.0);
    s.ran.clear();
    GIANT_CHECK(s.pull("Every", 40.0f) && s.saves.autosave_seconds > 330.0 && s.saves.autosave_seconds <= 7200.0 && s.ran.size() == 1);

    s.show("Game", "How far the world loads");
    s.ran.clear();
    GIANT_CHECK(s.pull("Things and ground", 30.0f) && s.world.settings.load_radius != 1536.0 && s.ran.size() == 1);
    GIANT_CHECK(s.pull("Plants", 30.0f) && s.scatter.radius != 2048.0 && s.ran.size() == 2);
    GIANT_CHECK(s.pull("Far ground", 30.0f) && s.far.settings.radius[1] != 32768.0 && s.ran.size() == 3);
    // Its ends are ones the command takes.
    for (const char* label : {"Things and ground", "Plants", "Far ground"}) GIANT_CHECK(s.pull(label, 900.0f) && s.pull(label, -900.0f));
    GIANT_CHECK(s.world.settings.load_radius == 64.0 && s.scatter.radius == 128.0);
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
    pick(0);
    GIANT_CHECK(s.menus->settings().graphics_auto && s.menus->settings().graphics == s.menus->graphics_pick().quality);
}
