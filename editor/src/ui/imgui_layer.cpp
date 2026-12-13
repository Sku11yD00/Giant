#include "imgui_layer.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/ui/font.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>

namespace giant::editor {

namespace {

using platform::InputEvent;
using platform::Key;

static_assert(sizeof(ImDrawIdx) == sizeof(u32), "the build sets ImDrawIdx to 32 bits");
static_assert(sizeof(ImDrawVert) == sizeof(rhi::UiVertex), "same vertex layout");

ImGuiKey to_imgui(Key key) {
    const auto k = static_cast<u16>(key);
    if (key >= Key::a && key <= Key::z) {
        return static_cast<ImGuiKey>(ImGuiKey_A + (k - static_cast<u16>(Key::a)));
    }
    if (key >= Key::n0 && key <= Key::n9) {
        return static_cast<ImGuiKey>(ImGuiKey_0 + (k - static_cast<u16>(Key::n0)));
    }
    if (key >= Key::f1 && key <= Key::f12) {
        return static_cast<ImGuiKey>(ImGuiKey_F1 + (k - static_cast<u16>(Key::f1)));
    }
    switch (key) {
    case Key::tab: return ImGuiKey_Tab;
    case Key::left: return ImGuiKey_LeftArrow;
    case Key::right: return ImGuiKey_RightArrow;
    case Key::up: return ImGuiKey_UpArrow;
    case Key::down: return ImGuiKey_DownArrow;
    case Key::page_up: return ImGuiKey_PageUp;
    case Key::page_down: return ImGuiKey_PageDown;
    case Key::home: return ImGuiKey_Home;
    case Key::end: return ImGuiKey_End;
    case Key::insert: return ImGuiKey_Insert;
    case Key::del: return ImGuiKey_Delete;
    case Key::backspace: return ImGuiKey_Backspace;
    case Key::space: return ImGuiKey_Space;
    case Key::enter: return ImGuiKey_Enter;
    case Key::escape: return ImGuiKey_Escape;
    case Key::apostrophe: return ImGuiKey_Apostrophe;
    case Key::comma: return ImGuiKey_Comma;
    case Key::minus: return ImGuiKey_Minus;
    case Key::period: return ImGuiKey_Period;
    case Key::slash: return ImGuiKey_Slash;
    case Key::semicolon: return ImGuiKey_Semicolon;
    case Key::equals: return ImGuiKey_Equal;
    case Key::left_bracket: return ImGuiKey_LeftBracket;
    case Key::backslash: return ImGuiKey_Backslash;
    case Key::right_bracket: return ImGuiKey_RightBracket;
    case Key::grave: return ImGuiKey_GraveAccent;
    case Key::left_ctrl: return ImGuiKey_LeftCtrl;
    case Key::left_shift: return ImGuiKey_LeftShift;
    case Key::left_alt: return ImGuiKey_LeftAlt;
    case Key::left_super: return ImGuiKey_LeftSuper;
    case Key::right_ctrl: return ImGuiKey_RightCtrl;
    case Key::right_shift: return ImGuiKey_RightShift;
    case Key::right_alt: return ImGuiKey_RightAlt;
    case Key::right_super: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

int to_imgui(platform::MouseButton button) {
    switch (button) {
    case platform::MouseButton::left: return 0;
    case platform::MouseButton::right: return 1;
    case platform::MouseButton::middle: return 2;
    case platform::MouseButton::x1: return 3;
    case platform::MouseButton::x2: return 4;
    }
    return 0;
}

platform::Window::Cursor to_cursor(ImGuiMouseCursor cursor) {
    using C = platform::Window::Cursor;
    switch (cursor) {
    case ImGuiMouseCursor_None: return C::hidden;
    case ImGuiMouseCursor_TextInput: return C::text;
    case ImGuiMouseCursor_ResizeAll: return C::resize_all;
    case ImGuiMouseCursor_ResizeNS: return C::resize_ns;
    case ImGuiMouseCursor_ResizeEW: return C::resize_ew;
    case ImGuiMouseCursor_ResizeNESW: return C::resize_nesw;
    case ImGuiMouseCursor_ResizeNWSE: return C::resize_nwse;
    case ImGuiMouseCursor_Hand: return C::hand;
    case ImGuiMouseCursor_NotAllowed: return C::not_allowed;
    default: return C::arrow;
    }
}


constexpr float k_font_size = 16.0f; // points, at UI scale 1

// The editor's look: a calm graphite with one blue accent for what is chosen
// or held, rounded a little, roomy enough to hit with a mouse at any size.
void set_colors(ImGuiStyle& style) {
    ImGui::StyleColorsDark(&style);
    ImVec4* c = style.Colors;
    const auto rgb = [](int r, int g, int b, float a = 1.0f) {
        return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a);
    };
    const ImVec4 accent = rgb(66, 140, 230);
    c[ImGuiCol_Text] = rgb(225, 227, 230);
    c[ImGuiCol_TextDisabled] = rgb(128, 132, 138);
    c[ImGuiCol_WindowBg] = rgb(30, 31, 34);
    c[ImGuiCol_ChildBg] = rgb(30, 31, 34, 0.0f);
    c[ImGuiCol_PopupBg] = rgb(36, 37, 41, 0.98f);
    c[ImGuiCol_Border] = rgb(52, 54, 58);
    c[ImGuiCol_FrameBg] = rgb(43, 45, 49);
    c[ImGuiCol_FrameBgHovered] = rgb(54, 57, 62);
    c[ImGuiCol_FrameBgActive] = rgb(60, 64, 70);
    c[ImGuiCol_TitleBg] = rgb(24, 25, 27);
    c[ImGuiCol_TitleBgActive] = rgb(24, 25, 27);
    c[ImGuiCol_TitleBgCollapsed] = rgb(24, 25, 27);
    c[ImGuiCol_MenuBarBg] = rgb(24, 25, 27);
    c[ImGuiCol_ScrollbarBg] = rgb(30, 31, 34, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = rgb(62, 65, 70);
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(78, 82, 88);
    c[ImGuiCol_ScrollbarGrabActive] = rgb(92, 96, 104);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = rgb(110, 116, 125);
    c[ImGuiCol_SliderGrabActive] = accent;
    c[ImGuiCol_Button] = rgb(48, 50, 55);
    c[ImGuiCol_ButtonHovered] = rgb(62, 66, 72);
    c[ImGuiCol_ButtonActive] = rgb(52, 112, 184);
    c[ImGuiCol_Header] = rgb(48, 50, 55);
    c[ImGuiCol_HeaderHovered] = rgb(58, 62, 68);
    c[ImGuiCol_HeaderActive] = rgb(40, 92, 160);
    c[ImGuiCol_Separator] = rgb(52, 54, 58);
    c[ImGuiCol_SeparatorHovered] = accent;
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = rgb(0, 0, 0, 0.0f);
    c[ImGuiCol_ResizeGripHovered] = accent;
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_Tab] = rgb(30, 31, 34);
    c[ImGuiCol_TabHovered] = rgb(54, 57, 62);
    c[ImGuiCol_TabSelected] = rgb(44, 46, 51);
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = rgb(26, 27, 29);
    c[ImGuiCol_TabDimmedSelected] = rgb(36, 38, 42);
    c[ImGuiCol_TabDimmedSelectedOverline] = rgb(80, 84, 90);
    c[ImGuiCol_DockingPreview] = rgb(66, 140, 230, 0.6f);
    c[ImGuiCol_DockingEmptyBg] = rgb(20, 20, 22, 0.0f);
    c[ImGuiCol_TableHeaderBg] = rgb(38, 40, 44);
    c[ImGuiCol_TableRowBgAlt] = rgb(255, 255, 255, 0.025f);
    c[ImGuiCol_TextSelectedBg] = rgb(66, 140, 230, 0.35f);
    c[ImGuiCol_NavCursor] = accent;
}

void set_sizes(ImGuiStyle& style) {
    style.WindowPadding = ImVec2(8, 8);
    style.FramePadding = ImVec2(7, 4);
    style.ItemSpacing = ImVec2(8, 5);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.IndentSpacing = 16;
    style.ScrollbarSize = 13;
    style.GrabMinSize = 10;
    style.WindowRounding = 4;
    style.ChildRounding = 3;
    style.FrameRounding = 3;
    style.PopupRounding = 4;
    style.ScrollbarRounding = 6;
    style.GrabRounding = 3;
    style.TabRounding = 3;
    style.WindowBorderSize = 1;
    style.FrameBorderSize = 0;
    style.TabBorderSize = 0;
    style.WindowMenuButtonPosition = ImGuiDir_None; // panels close from their tab's x
    style.SeparatorTextBorderSize = 2;
}

} // namespace

void ImGuiLayer::apply_style() {
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    set_colors(style);
    set_sizes(style);
    style.ScaleAllSizes(m_scale);
    style.FontSizeBase = k_font_size;
    style.FontScaleMain = m_scale;
    m_scale_applied = m_scale;
}

void ImGuiLayer::set_ui_scale(float scale) {
    m_scale = std::isfinite(scale) ? std::clamp(scale, k_min_scale, k_max_scale) : 1.0f;
}

ImGuiLayer::ImGuiLayer(ConstructKey, platform::Window& window, rhi::Device& device)
    : m_window(window), m_device(device) {}

std::unique_ptr<ImGuiLayer> ImGuiLayer::create(platform::Window& window, rhi::Device& device,
                                               const char* ini_path) {
    IMGUI_CHECKVERSION();
    auto layer = std::make_unique<ImGuiLayer>(ConstructKey{}, window, device);
    layer->m_context = ImGui::CreateContext();
    ImGui::SetCurrentContext(layer->m_context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = ini_path;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.BackendFlags |= ImGuiBackendFlags_HasMouseCursors | ImGuiBackendFlags_RendererHasVtxOffset |
                       ImGuiBackendFlags_RendererHasTextures; // glyphs made at the size drawn: sharp at any scale
    io.BackendPlatformName = "giant_platform";
    io.BackendRendererName = "giant_rhi";
    layer->apply_style();

    // Roboto Medium, built into the engine (giant/ui/font.h); ImGui reads it
    // from there and keeps no copy.
    const std::span<const u8> ttf = ui::default_font_ttf();
    ImFontConfig font;
    font.FontDataOwnedByAtlas = false;
    std::snprintf(font.Name, sizeof(font.Name), "Roboto Medium");
    io.Fonts->TexDesiredFormat = ImTextureFormat_RGBA32;
    if (io.Fonts->AddFontFromMemoryTTF(const_cast<u8*>(ttf.data()), static_cast<int>(ttf.size()), k_font_size, &font) == nullptr) {
        log_warning("editor", "the UI font could not be read; ImGui's own is used");
        io.Fonts->AddFontDefault();
    }
    return layer;
}

ImGuiLayer::~ImGuiLayer() {
    for (const UiTexture& t : m_textures) {
        m_device.destroy(t.texture); // deferred until the GPU is done with it
    }
    if (m_context != nullptr) {
        ImGui::DestroyContext(m_context);
    }
}

void ImGuiLayer::take_texture_requests() {
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
        if (tex->Status == ImTextureStatus_OK || tex->Status == ImTextureStatus_Destroyed) {
            continue;
        }
        const auto held = std::find_if(m_textures.begin(), m_textures.end(), [tex](const UiTexture& t) { return t.data == tex; });
        const auto copy_rows = [this, tex](rhi::TextureHandle texture, int first, int count) {
            const usize row = static_cast<usize>(tex->Width) * 4;
            const u8* from = static_cast<const u8*>(tex->GetPixelsAt(0, first));
            m_pending.push_back({texture, static_cast<u32>(first), std::vector<u8>(from, from + row * static_cast<usize>(count))});
        };
        if (tex->Status == ImTextureStatus_WantDestroy) {
            if (held != m_textures.end()) {
                std::erase_if(m_pending, [&](const PendingRows& p) { return p.texture == held->texture; });
                m_device.destroy(held->texture); // deferred until the GPU is done with it
                m_textures.erase(held);
            }
            tex->SetTexID(ImTextureID_Invalid);
            tex->SetStatus(ImTextureStatus_Destroyed);
        } else if (tex->Status == ImTextureStatus_WantCreate) {
            GIANT_ASSERT(tex->Format == ImTextureFormat_RGBA32 && held == m_textures.end(), "UI textures are new RGBA");
            rhi::TextureDesc desc;
            desc.width = static_cast<u32>(tex->Width);
            desc.height = static_cast<u32>(tex->Height);
            desc.format = rhi::Format::rgba8_unorm; // UI colours are gamma-space
            desc.usage = rhi::TextureUsage::sampled;
            desc.name = "UI texture";
            // Made empty (nothing waits), its contents copied inside a frame (upload_textures).
            const rhi::TextureHandle texture = m_device.create_texture(desc);
            if (!texture.valid()) {
                if (!m_create_failed) log_error("editor", "could not create a UI texture"); // its draws are skipped; asked again next frame
                m_create_failed = true;
                continue;
            }
            m_textures.push_back({tex, texture});
            copy_rows(texture, 0, tex->Height);
            tex->SetTexID(static_cast<ImTextureID>(rhi::ui_texture_id(texture)));
            tex->SetStatus(ImTextureStatus_OK);
        } else if (tex->Status == ImTextureStatus_WantUpdates) {
            if (held != m_textures.end()) {
                copy_rows(held->texture, tex->UpdateRect.y, tex->UpdateRect.h); // whole rows round the changes
            }
            tex->SetStatus(ImTextureStatus_OK);
        }
    }
}

void ImGuiLayer::upload_textures() {
    // All of it: what ImGui changed is drawn this frame (a new glyph, or an atlas made anew as it grew).
    // Usually a few kilobytes; a whole atlas only when the UI's size changed (asked for, or a resize that
    // settled), and staged without waiting either way.
    for (const PendingRows& p : m_pending) {
        (void)m_device.write_texture(p.texture, 0, p.first_row, p.rows); // (a refusal is logged by the device)
    }
    m_pending.clear();
}

void ImGuiLayer::after_draw(rhi::CommandList& cmd) {
    // Drawing moved them to shader_read; write_texture takes a texture in its common state (next frame).
    for (const UiTexture& t : m_textures) {
        cmd.barrier(t.texture, rhi::ResourceState::common);
    }
}

void ImGuiLayer::begin_frame(float delta_seconds, const std::vector<InputEvent>& input) {
    ImGui::SetCurrentContext(m_context);
    ImGuiIO& io = ImGui::GetIO();
    const float points_w = static_cast<float>(m_window.point_width());
    const float points_h = static_cast<float>(m_window.point_height());
    io.DisplaySize = ImVec2(points_w, points_h);
    if (points_w > 0.0f && points_h > 0.0f) {
        io.DisplayFramebufferScale =
            ImVec2(static_cast<float>(m_window.pixel_width()) / points_w,
                   static_cast<float>(m_window.pixel_height()) / points_h);
    }
    io.DeltaTime = delta_seconds > 0.0f ? delta_seconds : 1.0f / 60.0f;
    if (m_scale != m_scale_applied) {
        apply_style(); // before the frame: every size is read as panels begin
    }

    if (m_captured) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }
    for (const InputEvent& e : input) {
        // Captured: no hover or clicks from the hidden cursor, no keys
        // pressed (a release, of a key or a button, still lets go of one
        // held before).
        const bool release = (e.type == InputEvent::Type::key || e.type == InputEvent::Type::mouse_button) && !e.down;
        if (m_captured && e.type != InputEvent::Type::focus && !release) {
            continue;
        }
        switch (e.type) {
        case InputEvent::Type::mouse_move: io.AddMousePosEvent(e.x, e.y); break;
        case InputEvent::Type::mouse_left: io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); break;
        case InputEvent::Type::mouse_button:
            io.AddMousePosEvent(e.x, e.y);
            io.AddMouseButtonEvent(to_imgui(e.button), e.down);
            break;
        case InputEvent::Type::mouse_wheel:
            io.AddMouseWheelEvent(-e.x, e.y); // ImGui: +x scrolls left, ours scrolls right
            break;
        case InputEvent::Type::key: {
            using platform::modifier::alt;
            using platform::modifier::ctrl;
            using platform::modifier::shift;
            using platform::modifier::super;
            io.AddKeyEvent(ImGuiMod_Ctrl, (e.modifiers & ctrl) != 0);
            io.AddKeyEvent(ImGuiMod_Shift, (e.modifiers & shift) != 0);
            io.AddKeyEvent(ImGuiMod_Alt, (e.modifiers & alt) != 0);
            io.AddKeyEvent(ImGuiMod_Super, (e.modifiers & super) != 0);
            const ImGuiKey key = to_imgui(e.key);
            if (key != ImGuiKey_None) {
                io.AddKeyEvent(key, e.down);
            }
            break;
        }
        case InputEvent::Type::text: io.AddInputCharactersUTF8(e.text.c_str()); break;
        case InputEvent::Type::focus: io.AddFocusEvent(e.down); break;
        case InputEvent::Type::file_dropped: break; // (main: import_assets)
        }
    }
    ImGui::NewFrame();
    if (m_drop_focus) {
        ImGui::SetWindowFocus(nullptr); // no panel keeps the keys (Space would press its button)
        m_drop_focus = false;
    }
}

void ImGuiLayer::set_captured(bool captured) {
    if (captured == m_captured) return;
    m_captured = captured;
    m_drop_focus = captured;
    if (captured) {
        ImGui::SetCurrentContext(m_context);
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX); // no hover left behind
    }
}

void ImGuiLayer::end_frame() {
    ImGui::SetCurrentContext(m_context);
    ImGui::Render();
    take_texture_requests();
    const ImGuiIO& io = ImGui::GetIO();
    m_window.set_text_input(io.WantTextInput);
    m_window.set_cursor(io.MouseDrawCursor ? platform::Window::Cursor::hidden
                                           : to_cursor(ImGui::GetMouseCursor()));

    // Convert to pixels: ImGui works in points, the swap chain in pixels.
    const ImDrawData* draw = ImGui::GetDrawData();
    m_vertices.clear();
    m_indices.clear();
    m_commands.clear();
    m_lists.clear();
    if (draw == nullptr || !draw->Valid) {
        return;
    }
    const ImVec2 scale = draw->FramebufferScale;
    const ImVec2 origin = draw->DisplayPos;
    struct Range {
        usize vertex_begin, vertex_count, index_begin, index_count, command_begin, command_count;
    };
    std::vector<Range> ranges;
    for (const ImDrawList* list : draw->CmdLists) {
        Range range{m_vertices.size(), static_cast<usize>(list->VtxBuffer.Size), m_indices.size(),
                    static_cast<usize>(list->IdxBuffer.Size), m_commands.size(), 0};
        for (const ImDrawVert& v : list->VtxBuffer) {
            m_vertices.push_back({(v.pos.x - origin.x) * scale.x, (v.pos.y - origin.y) * scale.y,
                                  v.uv.x, v.uv.y, v.col});
        }
        m_indices.insert(m_indices.end(), list->IdxBuffer.begin(), list->IdxBuffer.end());
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback != nullptr) {
                // The editor adds no callbacks; ImGui's reset marker needs no work.
                GIANT_ASSERT(cmd.UserCallback == ImDrawCallback_ResetRenderState,
                             "UI draw callbacks are not supported");
                continue;
            }
            rhi::UiDrawCommand out;
            out.first_index = cmd.IdxOffset;
            out.index_count = cmd.ElemCount;
            out.vertex_offset = cmd.VtxOffset;
            out.clip_min_x = (cmd.ClipRect.x - origin.x) * scale.x;
            out.clip_min_y = (cmd.ClipRect.y - origin.y) * scale.y;
            out.clip_max_x = (cmd.ClipRect.z - origin.x) * scale.x;
            out.clip_max_y = (cmd.ClipRect.w - origin.y) * scale.y;
            // (Read without GetTexID's assert: a texture that could not be made yet is skipped.)
            out.texture = static_cast<rhi::TextureId>(cmd.TexRef._TexData != nullptr ? cmd.TexRef._TexData->TexID : cmd.TexRef._TexID);
            if (out.texture == 0) {
                continue;
            }
            m_commands.push_back(out);
            ++range.command_count;
        }
        ranges.push_back(range);
    }
    // Views are made after all appends, so no vector moves under them.
    for (const Range& r : ranges) {
        m_lists.push_back({std::span<const rhi::UiVertex>(m_vertices).subspan(r.vertex_begin,
                                                                              r.vertex_count),
                           std::span<const u32>(m_indices).subspan(r.index_begin, r.index_count),
                           std::span<const rhi::UiDrawCommand>(m_commands)
                               .subspan(r.command_begin, r.command_count)});
    }
}

bool ImGuiLayer::wants_mouse() const {
    ImGui::SetCurrentContext(m_context);
    return ImGui::GetIO().WantCaptureMouse;
}

bool ImGuiLayer::wants_keyboard() const {
    ImGui::SetCurrentContext(m_context);
    return ImGui::GetIO().WantCaptureKeyboard;
}

} // namespace giant::editor
