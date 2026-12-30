// Dear ImGui glue: feeds platform input to ImGui and turns its draw data into
// the graphics layer's plain UI frames. The editor's panels draw with ImGui
// between begin_frame and end_frame.
#pragma once

#include "giant/platform/input.h"
#include "giant/platform/window.h"
#include "giant/rhi/rhi.h"

#include "theme.h"

#include <imgui.h>

#include <memory>
#include <vector>

struct ImGuiContext;
struct ImFont;

namespace giant::editor {

// The key ImGui knows a platform key by (ImGuiKey_None: one it is not told of, a gamepad's buttons).
ImGuiKey imgui_key_of(platform::Key key);

class ImGuiLayer {
public:
    // `ini_path` stores the panel layout; null keeps it in memory only.
    static std::unique_ptr<ImGuiLayer> create(platform::Window& window, rhi::Device& device,
                                              const char* ini_path);
    ~ImGuiLayer();

    ImGuiLayer(const ImGuiLayer&) = delete;
    ImGuiLayer& operator=(const ImGuiLayer&) = delete;

    // Starts a UI frame: hands ImGui this frame's input and display size.
    void begin_frame(float delta_seconds, const std::vector<platform::InputEvent>& input);
    // Finishes the UI frame and converts it for drawing. Updates the mouse
    // cursor and text input to what ImGui wants.
    void end_frame();
    // The UI built by the last end_frame, in pixels.
    rhi::UiFrame frame() const { return {m_lists}; }
    // Inside a device frame, before the UI is drawn: copies what ImGui made or
    // changed in its textures (the font's glyphs, rasterized at the size and
    // pixel density they are drawn at) to the GPU, staged (nothing waits).
    void upload_textures();
    // After the UI is drawn in that frame: its textures back to their common
    // state, so the next frame can write to them.
    void after_draw(rhi::CommandList& cmd);

    // How big the panels are drawn (1: the base size; text stays sharp at any
    // size). Taken at the next begin_frame. Clamped to 0.5 to 3.
    void set_ui_scale(float scale);
    static constexpr float k_min_scale = 0.5f;
    static constexpr float k_max_scale = 3.0f;
    float ui_scale() const { return m_scale; }

    // The look (theme, accent, density), taken at the next begin_frame when it changed.
    void set_theme(const ThemeSettings& theme);
    const ThemeSettings& theme() const { return m_theme; }

    // True when the UI wants the keyboard (a text field has focus), so
    // shortcuts and game input should leave it alone.
    bool wants_keyboard() const;
    // True when the pointer is over a panel (or a panel is being dragged),
    // so clicks belong to the UI rather than the 3D viewport.
    bool wants_mouse() const;
    // Captured (playing): the mouse and keys belong to the game. The panels
    // get no mouse and only key releases; their focus is dropped.
    void set_captured(bool captured);

    struct ConstructKey {
    private:
        friend class ImGuiLayer;
        ConstructKey() = default;
    };
    ImGuiLayer(ConstructKey, platform::Window& window, rhi::Device& device);

private:
    platform::Window& m_window;
    rhi::Device& m_device;
    ImGuiContext* m_context = nullptr;
    bool m_captured = false;
    bool m_drop_focus = false;
    float m_scale = 1.0f;         // asked for (set_ui_scale)
    float m_scale_applied = 0.0f; // the style's now
    bool m_create_failed = false; // logged once
    ThemeSettings m_theme, m_theme_applied;
    ImFont* m_text_font = nullptr;
    ImFont* m_bold_font = nullptr;

    // ImGui's textures on the GPU, and their rows still to copy there.
    struct UiTexture {
        void* data = nullptr; // ImTextureData
        rhi::TextureHandle texture;
    };
    struct PendingRows {
        rhi::TextureHandle texture;
        u32 first_row = 0;
        std::vector<u8> rows; // whole rows, rgba8
    };
    std::vector<UiTexture> m_textures;
    std::vector<PendingRows> m_pending; // oldest first
    void take_texture_requests(); // after ImGui::Render
    void apply_style();

    // Converted draw data; m_lists views into the other three.
    std::vector<rhi::UiVertex> m_vertices;
    std::vector<u32> m_indices;
    std::vector<rhi::UiDrawCommand> m_commands;
    std::vector<rhi::UiDrawList> m_lists;
};

} // namespace giant::editor
