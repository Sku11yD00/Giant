#include "giant/platform/window.h"

#include "giant/core/log.h"

#include <SDL3/SDL.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>

namespace giant::platform {

struct Window::Impl {
    SDL_Window* window = nullptr;
    // System cursors, created on first use and owned here.
    std::array<SDL_Cursor*, SDL_SYSTEM_CURSOR_COUNT> cursors{};
};

std::filesystem::path executable_dir() {
    const char* base = SDL_GetBasePath(); // owned by SDL, cached
    if (base == nullptr) {
        return std::filesystem::current_path();
    }
    const std::string utf8 = base;
    std::filesystem::path dir(std::u8string(utf8.begin(), utf8.end()));
    if (!dir.has_filename()) {
        dir = dir.parent_path(); // SDL ends the path with a separator
    }
    return dir;
}

Window::Window(ConstructKey, std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

std::unique_ptr<Window> Window::create(const WindowDesc& desc) {
    // Reference-counted by SDL, released in ~Window.
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        log_error("platform", std::string("could not start video: ") + SDL_GetError());
        return nullptr;
    }

    SDL_WindowFlags flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (desc.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    // A background window is made hidden and shown once it is put under the others (below).
    if (desc.hidden || desc.background) {
        flags |= SDL_WINDOW_HIDDEN;
    }
    if (desc.fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }
    if (desc.background) {
        // (On Windows: WS_EX_NOACTIVATE, so it is shown and sized without being made the active
        // window. SDL sizes it without changing its place among the windows, and shows such a
        // window without changing it either. Its own raising, after a message box, would make it
        // the foreground window unless told not to: for the whole program, which has this one window.)
        flags |= SDL_WINDOW_NOT_FOCUSABLE;
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
    }

    auto impl = std::make_unique<Impl>();
    impl->window = SDL_CreateWindow(desc.title.c_str(), static_cast<int>(desc.width),
                                    static_cast<int>(desc.height), flags);
    if (impl->window == nullptr) {
        log_error("platform", std::string("could not create window: ") + SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return nullptr;
    }

    if (desc.background && !desc.hidden) {
#if defined(_WIN32)
        // Windows puts a new window over all the others, active or not: under them instead, then shown.
        if (HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(impl->window),
                                                                 SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))) {
            SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
#endif
        SDL_ShowWindow(impl->window);
    }

    auto window = std::make_unique<Window>(ConstructKey{}, std::move(impl));
    int w = 0;
    int h = 0;
    SDL_GetWindowSizeInPixels(window->m_impl->window, &w, &h);
    window->m_width = static_cast<u32>(w > 0 ? w : 0);
    window->m_height = static_cast<u32>(h > 0 ? h : 0);
    log_info("platform", "window created (" + std::to_string(w) + "x" + std::to_string(h) +
                             " pixels, video driver " + SDL_GetCurrentVideoDriver() + ")");
    return window;
}

Window::~Window() {
    for (SDL_Cursor* cursor : m_impl->cursors) {
        if (cursor != nullptr) {
            SDL_DestroyCursor(cursor);
        }
    }
    if (m_impl->window != nullptr) {
        SDL_DestroyWindow(m_impl->window);
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    if (SDL_WasInit(0) == 0) {
        SDL_Quit(); // last user gone: release SDL's global state too
    }
}

bool Window::request_fullscreen(bool on) {
    if (!SDL_SetWindowFullscreen(m_impl->window, on)) {
        log_error("platform", std::string("could not change the window's mode: ") + SDL_GetError());
        return false;
    }
    return true;
}

bool Window::fullscreen() const { return (SDL_GetWindowFlags(m_impl->window) & SDL_WINDOW_FULLSCREEN) != 0; }

bool on_battery() { return SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY; }

Window::ScreenMode Window::screen_mode() const {
    ScreenMode out;
    const SDL_DisplayID display = SDL_GetDisplayForWindow(m_impl->window);
    const SDL_DisplayMode* mode = display != 0 ? SDL_GetDesktopDisplayMode(display) : nullptr;
    if (mode == nullptr || mode->w <= 0 || mode->h <= 0) return out;
    // (A mode's size is in points; a high-DPI screen has more pixels to each.)
    const float density = mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
    out.width = static_cast<u32>(std::lround(static_cast<float>(mode->w) * density));
    out.height = static_cast<u32>(std::lround(static_cast<float>(mode->h) * density));
    out.refresh_hz = mode->refresh_rate > 0.0f ? static_cast<u32>(std::lround(mode->refresh_rate)) : 0;
    return out;
}

bool Window::maximized() const { return (SDL_GetWindowFlags(m_impl->window) & SDL_WINDOW_MAXIMIZED) != 0; }

bool Window::focusable() const { return (SDL_GetWindowFlags(m_impl->window) & SDL_WINDOW_NOT_FOCUSABLE) == 0; }

bool Window::focused() const { return (SDL_GetWindowFlags(m_impl->window) & SDL_WINDOW_INPUT_FOCUS) != 0; }

void Window::request_size(u32 width, u32 height) {
    SDL_SetWindowSize(m_impl->window, static_cast<int>(width), static_cast<int>(height));
    SDL_SyncWindow(m_impl->window);
}

u32 Window::point_width() const {
    int w = 0;
    SDL_GetWindowSize(m_impl->window, &w, nullptr);
    return static_cast<u32>(w > 0 ? w : 0);
}

u32 Window::point_height() const {
    int h = 0;
    SDL_GetWindowSize(m_impl->window, nullptr, &h);
    return static_cast<u32>(h > 0 ? h : 0);
}

float Window::point_scale() const {
    return point_scale(SDL_GetWindowDisplayScale(m_impl->window), SDL_GetWindowPixelDensity(m_impl->window));
}

float Window::point_scale(float display_scale, float pixel_density) {
    if (!(display_scale > 0.0f) || !(pixel_density > 0.0f)) return 1.0f; // (0: SDL could not tell)
    return display_scale / pixel_density;
}

u32 Window::sdl_window_id_for_tests() const { return SDL_GetWindowID(m_impl->window); }

namespace {
// The dummy video driver (tests, machines with no screen) has no minimise and sends no event for one:
// the window keeps the state itself there, so what hangs on it can be tried.
bool driver_minimises() {
    const char* driver = SDL_GetCurrentVideoDriver();
    return driver == nullptr || std::string_view(driver) != "dummy";
}
} // namespace

void Window::request_minimize() {
    SDL_MinimizeWindow(m_impl->window);
    SDL_SyncWindow(m_impl->window);
    if (!driver_minimises()) {
        m_minimized = true;
        m_handled = true;
    }
}

void Window::request_restore() {
    SDL_RestoreWindow(m_impl->window);
    SDL_SyncWindow(m_impl->window);
    if (!driver_minimises()) {
        m_minimized = false;
        m_handled = true;
    }
}

namespace {
bool is_ours(const SDL_Event& event, SDL_Window* window) {
    return event.window.windowID == SDL_GetWindowID(window);
}

bool is_ours(SDL_WindowID id, SDL_Window* window) { return id == SDL_GetWindowID(window); }

Key to_key(SDL_Keycode key) {
    if (key >= SDLK_A && key <= SDLK_Z) {
        return static_cast<Key>(static_cast<u16>(Key::a) + (key - SDLK_A));
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        return static_cast<Key>(static_cast<u16>(Key::n0) + (key - SDLK_0));
    }
    if (key >= SDLK_F1 && key <= SDLK_F12) {
        return static_cast<Key>(static_cast<u16>(Key::f1) + (key - SDLK_F1));
    }
    switch (key) {
    case SDLK_TAB: return Key::tab;
    case SDLK_LEFT: return Key::left;
    case SDLK_RIGHT: return Key::right;
    case SDLK_UP: return Key::up;
    case SDLK_DOWN: return Key::down;
    case SDLK_PAGEUP: return Key::page_up;
    case SDLK_PAGEDOWN: return Key::page_down;
    case SDLK_HOME: return Key::home;
    case SDLK_END: return Key::end;
    case SDLK_INSERT: return Key::insert;
    case SDLK_DELETE: return Key::del;
    case SDLK_BACKSPACE: return Key::backspace;
    case SDLK_SPACE: return Key::space;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: return Key::enter;
    case SDLK_ESCAPE: return Key::escape;
    case SDLK_APOSTROPHE: return Key::apostrophe;
    case SDLK_COMMA: return Key::comma;
    case SDLK_MINUS: return Key::minus;
    case SDLK_PERIOD: return Key::period;
    case SDLK_SLASH: return Key::slash;
    case SDLK_SEMICOLON: return Key::semicolon;
    case SDLK_EQUALS: return Key::equals;
    case SDLK_LEFTBRACKET: return Key::left_bracket;
    case SDLK_BACKSLASH: return Key::backslash;
    case SDLK_RIGHTBRACKET: return Key::right_bracket;
    case SDLK_GRAVE: return Key::grave;
    case SDLK_LCTRL: return Key::left_ctrl;
    case SDLK_LSHIFT: return Key::left_shift;
    case SDLK_LALT: return Key::left_alt;
    case SDLK_LGUI: return Key::left_super;
    case SDLK_RCTRL: return Key::right_ctrl;
    case SDLK_RSHIFT: return Key::right_shift;
    case SDLK_RALT: return Key::right_alt;
    case SDLK_RGUI: return Key::right_super;
    default: return Key::unknown;
    }
}

u8 to_modifiers(SDL_Keymod mod) {
    u8 out = 0;
    if ((mod & SDL_KMOD_CTRL) != 0) out |= modifier::ctrl;
    if ((mod & SDL_KMOD_SHIFT) != 0) out |= modifier::shift;
    if ((mod & SDL_KMOD_ALT) != 0) out |= modifier::alt;
    if ((mod & SDL_KMOD_GUI) != 0) out |= modifier::super;
    return out;
}

bool to_button(Uint8 sdl_button, MouseButton& out) {
    switch (sdl_button) {
    case SDL_BUTTON_LEFT: out = MouseButton::left; return true;
    case SDL_BUTTON_RIGHT: out = MouseButton::right; return true;
    case SDL_BUTTON_MIDDLE: out = MouseButton::middle; return true;
    case SDL_BUTTON_X1: out = MouseButton::x1; return true;
    case SDL_BUTTON_X2: out = MouseButton::x2; return true;
    default: return false;
    }
}
} // namespace

void Window::set_text_input(bool enabled) {
    if (enabled == m_text_input) {
        return;
    }
    m_text_input = enabled;
    if (enabled) {
        SDL_StartTextInput(m_impl->window);
    } else {
        SDL_StopTextInput(m_impl->window);
    }
}

void Window::set_relative_mouse(bool enabled) {
    if (enabled == m_relative_mouse) {
        return;
    }
    if (SDL_SetWindowRelativeMouseMode(m_impl->window, enabled)) {
        m_relative_mouse = enabled;
    }
}

void Window::set_cursor(Cursor cursor) {
    if (cursor == m_cursor) {
        return;
    }
    m_cursor = cursor;
    if (cursor == Cursor::hidden) {
        SDL_HideCursor();
        return;
    }
    SDL_SystemCursor id = SDL_SYSTEM_CURSOR_DEFAULT;
    switch (cursor) {
    case Cursor::text: id = SDL_SYSTEM_CURSOR_TEXT; break;
    case Cursor::resize_all: id = SDL_SYSTEM_CURSOR_MOVE; break;
    case Cursor::resize_ns: id = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
    case Cursor::resize_ew: id = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
    case Cursor::resize_nesw: id = SDL_SYSTEM_CURSOR_NESW_RESIZE; break;
    case Cursor::resize_nwse: id = SDL_SYSTEM_CURSOR_NWSE_RESIZE; break;
    case Cursor::hand: id = SDL_SYSTEM_CURSOR_POINTER; break;
    case Cursor::not_allowed: id = SDL_SYSTEM_CURSOR_NOT_ALLOWED; break;
    default: break;
    }
    SDL_Cursor*& slot = m_impl->cursors[static_cast<usize>(id)];
    if (slot == nullptr) {
        slot = SDL_CreateSystemCursor(id);
    }
    if (slot != nullptr) {
        SDL_SetCursor(slot);
    }
    SDL_ShowCursor();
}

bool Window::take_handled() {
    const bool handled = m_handled;
    m_handled = false;
    return handled;
}

bool open_in_file_manager(const std::filesystem::path& folder) {
    // A file URL: forward slashes, spaces and other bytes escaped (UTF-8).
    std::u8string utf8 = folder.generic_u8string();
    std::string url = "file://";
    if (!utf8.empty() && utf8[0] != u8'/') url += '/'; // (C:/... on Windows)
    static constexpr char k_hex[] = "0123456789ABCDEF";
    for (const char8_t c8 : utf8) {
        const auto c = static_cast<unsigned char>(c8);
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' ||
                           c == '_' || c == '.' || c == '~' || c == ':';
        if (plain) {
            url += static_cast<char>(c);
        } else {
            url += '%';
            url += k_hex[c >> 4];
            url += k_hex[c & 15];
        }
    }
    return SDL_OpenURL(url.c_str());
}

namespace {

// What the dialog's callback needs, kept until it is called (SDL keeps pointers to the filters).
struct Choice {
    std::vector<FileKind> kinds;
    std::vector<SDL_DialogFileFilter> filters;
    std::function<void(std::optional<std::filesystem::path>)> done;
};

void SDLCALL chosen(void* data, const char* const* files, int) {
    std::unique_ptr<Choice> choice(static_cast<Choice*>(data));
    std::optional<std::filesystem::path> file;
    if (files != nullptr && files[0] != nullptr) {
        const std::string utf8 = files[0];
        file = std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
    }
    if (choice->done) choice->done(std::move(file));
}

} // namespace

void choose_file(Window* window, std::vector<FileKind> kinds, std::function<void(std::optional<std::filesystem::path>)> done) {
    auto choice = std::make_unique<Choice>();
    choice->kinds = std::move(kinds);
    choice->done = std::move(done);
    for (const FileKind& k : choice->kinds) choice->filters.push_back({k.name.c_str(), k.endings.c_str()});
    SDL_Window* sdl = window != nullptr ? window->m_impl->window : nullptr;
    Choice* data = choice.release(); // (the callback takes it back, whatever happens: SDL always calls it)
    SDL_ShowOpenFileDialog(chosen, data, sdl, data->filters.data(), static_cast<int>(data->filters.size()), nullptr, false);
}

bool Window::wait_events(i32 timeout_ms) {
    SDL_WaitEventTimeout(nullptr, timeout_ms); // wakes on any event, leaves it queued
    return poll_events();
}

bool Window::show_pixels(std::span<const u32> pixels, u32 width, u32 height) {
    if (pixels.size() < usize{width} * height || width == 0 || height == 0) return false;
    // (The system's own drawing, never through a graphics device.)
    SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0", SDL_HINT_OVERRIDE);
    SDL_Surface* const to = SDL_GetWindowSurface(m_impl->window);
    if (to == nullptr || to->w != static_cast<int>(width) || to->h != static_cast<int>(height)) return false;
    if (!SDL_ConvertPixels(to->w, to->h, SDL_PIXELFORMAT_XRGB8888, pixels.data(), to->w * 4, to->format, to->pixels, to->pitch)) {
        return false;
    }
    return SDL_UpdateWindowSurface(m_impl->window);
}

void Window::end_pixels() {
    if (SDL_WindowHasSurface(m_impl->window)) SDL_DestroyWindowSurface(m_impl->window);
}

void Window::hide() {
    SDL_HideWindow(m_impl->window);
}

std::vector<InputEvent> Window::take_input_events() {
    std::vector<InputEvent> out;
    out.swap(m_input);
    return out;
}

bool Window::poll_events() {
    SDL_Window* const window = m_impl->window;
    SDL_Event event;
    u32 exposed = 0;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_EVENT_WINDOW_EXPOSED:
            // While Windows holds the window's messages (its title bar or a border held, moved or
            // not), SDL asks for it to be drawn again every 10 ms: several in one poll is that.
            if (is_ours(event, window) && ++exposed >= 2) {
                m_handled = true;
            }
            break;
        case SDL_EVENT_WINDOW_MOVED:
        case SDL_EVENT_WINDOW_RESIZED:
            if (is_ours(event, window)) {
                m_handled = true;
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (is_ours(event.motion.windowID, window)) {
                InputEvent input;
                input.type = InputEvent::Type::mouse_move;
                input.x = event.motion.x;
                input.y = event.motion.y;
                input.dx = event.motion.xrel;
                input.dy = event.motion.yrel;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (is_ours(event.button.windowID, window)) {
                InputEvent input;
                input.type = InputEvent::Type::mouse_button;
                if (to_button(event.button.button, input.button)) {
                    input.x = event.button.x;
                    input.y = event.button.y;
                    input.down = event.button.down;
                    m_input.push_back(std::move(input));
                }
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (is_ours(event.wheel.windowID, window)) {
                const float flip = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
                InputEvent input;
                input.type = InputEvent::Type::mouse_wheel;
                input.x = event.wheel.x * flip;
                input.y = event.wheel.y * flip;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (is_ours(event.key.windowID, window)) {
                InputEvent input;
                input.type = InputEvent::Type::key;
                input.key = to_key(event.key.key);
                input.modifiers = to_modifiers(event.key.mod);
                input.down = event.key.down;
                input.repeat = event.key.repeat;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (is_ours(event.text.windowID, window) && event.text.text != nullptr) {
                InputEvent input;
                input.type = InputEvent::Type::text;
                input.text = event.text.text;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (is_ours(event, window)) {
                m_handled = true;
                InputEvent input;
                input.type = InputEvent::Type::focus;
                input.down = event.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_DROP_FILE:
            if (is_ours(event.drop.windowID, window) && event.drop.data != nullptr) {
                InputEvent input;
                input.type = InputEvent::Type::file_dropped;
                input.x = event.drop.x;
                input.y = event.drop.y;
                input.text = event.drop.data;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (is_ours(event, window)) {
                InputEvent input;
                input.type = InputEvent::Type::mouse_left;
                m_input.push_back(std::move(input));
            }
            break;
        case SDL_EVENT_WINDOW_MINIMIZED:
            if (is_ours(event, m_impl->window)) {
                m_minimized = true;
                m_handled = true;
            }
            break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_MAXIMIZED:
            if (is_ours(event, m_impl->window)) {
                m_minimized = false;
                m_handled = true;
            }
            break;
        case SDL_EVENT_QUIT:
            m_close_requested = true;
            break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            if (is_ours(event, m_impl->window)) {
                m_close_requested = true;
            }
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            if (is_ours(event, m_impl->window)) {
                const u32 w = static_cast<u32>(event.window.data1 > 0 ? event.window.data1 : 0);
                const u32 h = static_cast<u32>(event.window.data2 > 0 ? event.window.data2 : 0);
                if (w != m_width || h != m_height) {
                    m_width = w;
                    m_height = h;
                    m_resized = true;
                    m_handled = true;
                }
            }
            break;
        default:
            break;
        }
    }
    return !m_close_requested;
}

bool Window::take_resized() {
    const bool resized = m_resized;
    m_resized = false;
    return resized;
}

NativeWindow Window::native() const {
    NativeWindow native;
#if defined(_WIN32)
    native.hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(m_impl->window),
                                         SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#endif
    return native;
}

} // namespace giant::platform
