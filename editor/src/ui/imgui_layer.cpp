#include "imgui_layer.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "editor_fonts.h"
#include "icons.h"
#include "look.h"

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


constexpr float k_font_size = 15.0f; // points, at UI scale 1

ImVec4 c4(Rgb rgb, float a = 1.0f) { return to_imvec(rgb, a); }

// The theme's greys and accent into ImGui's colours: panels on `panel`, fields and buttons on `field` (lit
// toward `chip` when hovered), picked rows tinted with the accent, the accent alone for what is chosen or held.
void set_colors(ImGuiStyle& style, const ThemeSettings& settings) {
    ImGui::StyleColorsDark(&style);
    const ThemeColors& t = theme_colors(settings.theme);
    const Rgb accent = settings.accent;
    const Rgb control = control_accent(t, accent);
    // Hover goes one step further from the background: lighter in a dark theme, darker in a light one.
    const Rgb away = t.light ? Rgb{0, 0, 0} : Rgb{0xff, 0xff, 0xff};
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = c4(t.text);
    c[ImGuiCol_TextDisabled] = c4(t.text3);
    c[ImGuiCol_WindowBg] = c4(t.panel);
    c[ImGuiCol_ChildBg] = c4(t.panel, 0.0f);
    c[ImGuiCol_PopupBg] = c4(t.tip, 0.99f);
    c[ImGuiCol_Border] = c4(t.line);
    c[ImGuiCol_BorderShadow] = c4(t.app, 0.0f);
    c[ImGuiCol_FrameBg] = c4(t.field);
    c[ImGuiCol_FrameBgHovered] = c4(mix(t.field, t.chip, 0.6f));
    c[ImGuiCol_FrameBgActive] = c4(t.chip);
    c[ImGuiCol_TitleBg] = c4(t.app);
    c[ImGuiCol_TitleBgActive] = c4(t.app);
    c[ImGuiCol_TitleBgCollapsed] = c4(t.app);
    c[ImGuiCol_MenuBarBg] = c4(t.app);
    c[ImGuiCol_ScrollbarBg] = c4(t.panel, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = c4(t.chip);
    c[ImGuiCol_ScrollbarGrabHovered] = c4(t.line2);
    c[ImGuiCol_ScrollbarGrabActive] = c4(t.text3);
    c[ImGuiCol_CheckMark] = c4(control);
    c[ImGuiCol_CheckboxSelectedBg] = c4(t.field); // a ticked box stays a field: its mark says it is on
    c[ImGuiCol_SliderGrab] = c4(mix(control, t.field, 0.2f));
    c[ImGuiCol_SliderGrabActive] = c4(control);
    c[ImGuiCol_Button] = c4(t.field);
    c[ImGuiCol_ButtonHovered] = c4(mix(t.chip, away, 0.04f));
    c[ImGuiCol_ButtonActive] = c4(pressed_fill(t, accent)); // (the theme's text stays readable while held)
    c[ImGuiCol_Header] = c4(mix(t.field, accent, 0.18f));
    c[ImGuiCol_HeaderHovered] = c4(mix(t.field, accent, 0.10f));
    c[ImGuiCol_HeaderActive] = c4(mix(t.field, accent, 0.30f));
    c[ImGuiCol_Separator] = c4(t.line);
    c[ImGuiCol_SeparatorHovered] = c4(accent, 0.8f);
    c[ImGuiCol_SeparatorActive] = c4(accent);
    c[ImGuiCol_ResizeGrip] = c4(t.panel, 0.0f);
    c[ImGuiCol_ResizeGripHovered] = c4(accent, 0.7f);
    c[ImGuiCol_ResizeGripActive] = c4(accent);
    c[ImGuiCol_InputTextCursor] = c4(t.text);
    c[ImGuiCol_Tab] = c4(t.app);
    c[ImGuiCol_TabHovered] = c4(t.field);
    c[ImGuiCol_TabSelected] = c4(t.panel);
    c[ImGuiCol_TabSelectedOverline] = c4(accent);
    c[ImGuiCol_TabDimmed] = c4(t.app);
    c[ImGuiCol_TabDimmedSelected] = c4(t.panel);
    c[ImGuiCol_TabDimmedSelectedOverline] = c4(t.line2);
    c[ImGuiCol_DockingPreview] = c4(accent, 0.55f);
    c[ImGuiCol_DockingEmptyBg] = c4(t.app);
    c[ImGuiCol_PlotLines] = c4(accent);
    c[ImGuiCol_PlotLinesHovered] = c4(k_warn);
    c[ImGuiCol_PlotHistogram] = c4(accent);
    c[ImGuiCol_PlotHistogramHovered] = c4(k_warn);
    c[ImGuiCol_TableHeaderBg] = c4(t.raised);
    c[ImGuiCol_TableBorderStrong] = c4(t.line2);
    c[ImGuiCol_TableBorderLight] = c4(t.line);
    c[ImGuiCol_TableRowBg] = c4(t.panel, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = c4(t.text, t.light ? 0.03f : 0.025f);
    c[ImGuiCol_TextLink] = c4(t.light ? mix(accent, Rgb{0, 0, 0}, 0.25f) : mix(accent, Rgb{0xff, 0xff, 0xff}, 0.2f));
    c[ImGuiCol_TextSelectedBg] = c4(accent, 0.35f);
    c[ImGuiCol_TreeLines] = c4(t.line2);
    c[ImGuiCol_DragDropTarget] = c4(control);
    c[ImGuiCol_DragDropTargetBg] = c4(accent, 0.12f);
    c[ImGuiCol_UnsavedMarker] = c4(k_warn);
    c[ImGuiCol_NavCursor] = c4(control);
    c[ImGuiCol_NavWindowingHighlight] = c4(accent, 0.7f);
    c[ImGuiCol_NavWindowingDimBg] = c4(Rgb{0, 0, 0}, 0.35f);
    c[ImGuiCol_ModalWindowDimBg] = c4(Rgb{0, 0, 0}, 0.45f);
}

// Roomy enough to hit with a mouse at any size; Compact trims the padding, never the text.
void set_sizes(ImGuiStyle& style, Density density) {
    const bool compact = density == Density::compact;
    style.WindowPadding = compact ? ImVec2(7, 7) : ImVec2(10, 10);
    style.FramePadding = compact ? ImVec2(6, 3) : ImVec2(8, 5);
    style.ItemSpacing = compact ? ImVec2(6, 4) : ImVec2(8, 6);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.CellPadding = compact ? ImVec2(4, 2) : ImVec2(6, 3);
    style.IndentSpacing = 16;
    style.ScrollbarSize = 12;
    style.GrabMinSize = 10;
    style.WindowRounding = 6;
    style.ChildRounding = 8;
    style.FrameRounding = 6;
    style.PopupRounding = 8;
    style.ScrollbarRounding = 6;
    style.GrabRounding = 4;
    style.TabRounding = 6;
    style.WindowBorderSize = 1;
    style.ChildBorderSize = 1;
    style.PopupBorderSize = 1;
    style.FrameBorderSize = 0;
    style.TabBorderSize = 0;
    style.TabBarBorderSize = 1;
    style.TabBarOverlineSize = 2;
    style.DockingSeparatorSize = 2;
    style.WindowMenuButtonPosition = ImGuiDir_None; // panels close from their tab's x
    style.SeparatorTextBorderSize = 1;
    style.SeparatorTextPadding = ImVec2(0, 3);
    // Tooltips: after the pointer rests a moment (a quick pass over a toolbar shows none), disabled items too.
    style.HoverStationaryDelay = 0.12f;
    style.HoverDelayShort = 0.25f;
    style.HoverDelayNormal = 0.45f;
    style.HoverFlagsForTooltipMouse = ImGuiHoveredFlags_Stationary | ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled;
}

// One of the editor's fonts with Lucide's icons merged in (icons.h): an icon is a character of any text.
ImFont* add_font(ImGuiIO& io, std::span<const std::uint8_t> ttf, const char* name) {
    if (ttf.empty()) return nullptr;
    ImFontConfig font;
    font.FontDataOwnedByAtlas = false; // the bytes are built in and outlive the atlas
    std::snprintf(font.Name, sizeof(font.Name), "%s", name);
    ImFont* added = io.Fonts->AddFontFromMemoryTTF(const_cast<std::uint8_t*>(ttf.data()), static_cast<int>(ttf.size()), k_font_size, &font);
    if (added == nullptr) return nullptr;
    const std::span<const std::uint8_t> icon_ttf = fonts::icons();
    ImFontConfig icon;
    icon.FontDataOwnedByAtlas = false;
    icon.MergeMode = true;
    icon.GlyphOffset = ImVec2(0.0f, 2.0f); // Lucide's glyphs sit on the baseline: down to the middle of the text
    icon.GlyphMinAdvanceX = k_font_size; // every icon one square wide, so labels after them line up
    std::snprintf(icon.Name, sizeof(icon.Name), "Lucide icons");
    static const ImWchar k_icon_range[] = {static_cast<ImWchar>(icons::first_code), static_cast<ImWchar>(icons::last_code), 0};
    icon.GlyphRanges = k_icon_range; // only the icons from this font (Lucide also has Latin letters)
    if (io.Fonts->AddFontFromMemoryTTF(const_cast<std::uint8_t*>(icon_ttf.data()), static_cast<int>(icon_ttf.size()), k_font_size, &icon) == nullptr) {
        log_warning("editor", "the icon font could not be read: icons are left out");
    }
    return added;
}

} // namespace

ImGuiKey imgui_key_of(platform::Key key) { return to_imgui(key); }

void ImGuiLayer::apply_style() {
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    set_colors(style, m_theme);
    set_sizes(style, m_theme.density);
    style.ScaleAllSizes(m_scale);
    style.FontSizeBase = k_font_size;
    style.FontScaleMain = m_scale;
    m_scale_applied = m_scale;
    m_theme_applied = m_theme;
    // What the panels draw with (look.h).
    const ThemeColors& t = theme_colors(m_theme.theme);
    const Rgb fill = solid_fill(m_theme.accent);
    Look l = look();
    l.settings = m_theme;
    l.colors = &t;
    l.text = c4(t.text);
    l.text2 = c4(t.text2);
    l.text3 = c4(t.text3);
    l.accent = c4(m_theme.accent);
    l.accent_fill = c4(fill);
    l.on_accent = c4(text_on(fill));
    l.field = c4(t.field);
    l.raised = c4(t.raised);
    l.line = c4(t.line);
    l.control = c4(control_accent(t, m_theme.accent));
    l.text_font = m_text_font;
    l.bold_font = m_bold_font;
    set_look(l);
}

void ImGuiLayer::set_theme(const ThemeSettings& theme) { m_theme = theme; }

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

    // The editor's fonts, built in (editor_fonts.h), each with the icons; ImGui reads them from there and
    // keeps no copy. Roboto Regular first: the default for every panel.
    io.Fonts->TexDesiredFormat = ImTextureFormat_RGBA32;
    layer->m_text_font = add_font(io, fonts::text(), "Roboto");
    layer->m_bold_font = add_font(io, fonts::bold(), "Roboto Medium");
    if (layer->m_text_font == nullptr) {
        log_warning("editor", "the UI font could not be read; ImGui's own is used");
        layer->m_text_font = io.Fonts->AddFontDefault();
    }
    io.FontDefault = layer->m_text_font;
    layer->apply_style(); // (again: the look now names the fonts)
    return layer;
}

ImGuiLayer::~ImGuiLayer() {
    for (const UiTexture& t : m_textures) {
        m_device.destroy(t.texture); // deferred until the GPU is done with it
    }
    if (Look l = look(); m_text_font != nullptr && l.text_font == m_text_font) {
        l.text_font = nullptr; // (they go with the context: no panel may draw with them)
        l.bold_font = nullptr;
        set_look(l);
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
    if (m_scale != m_scale_applied || !(m_theme == m_theme_applied)) {
        apply_style(); // before the frame: every size and colour is read as panels begin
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
