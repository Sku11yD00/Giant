// An operating-system window with its event loop. SDL3 underneath; nothing
// outside engine/platform sees SDL.
#pragma once

#include "giant/core/types.h"
#include "giant/platform/input.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <optional>
#include <string>
#include <vector>

namespace giant::platform {

// The folder holding the running program (for files shipped next to it).
std::filesystem::path executable_dir();

struct WindowDesc {
    std::string title = "Giant";
    u32 width = 1600;
    u32 height = 900;
    bool resizable = true;
    bool hidden = false; // for tests and headless runs
    // Shown and drawn as any window, but it never takes the keyboard's focus, and it opens under
    // the other windows (on Windows) and stays there when sized: test runs on someone's machine
    // beside their own work. It has no taskbar button there: minimised, it is lost to the person
    // (and the editor idles while minimised). request_restore would make it the active window.
    bool background = false;
    bool fullscreen = false; // borderless, over the whole of its screen at the desktop's own resolution
};

// The native handle a graphics backend needs to create a swap chain.
// On Windows `hwnd` is the HWND; it is null on platforms without one.
struct NativeWindow {
    void* hwnd = nullptr;
};

// Opens a folder in the system's file manager (Explorer, Finder, the desktop's). False if it could not.
bool open_in_file_manager(const std::filesystem::path& folder);

// The PC runs on its battery now (false: plugged in, no battery, or not known).
bool on_battery();

class Window;
// One kind of file the system's Open dialog offers: its name and endings ("Pictures", "png;jpg").
struct FileKind {
    std::string name;
    std::string endings;
};
// Shows the system's Open dialog for one file (over `window`; null: on its own) and returns at once:
// `done` gets the file chosen, or nothing (cancelled, or no dialog here), later and maybe on another
// thread. Endings: ';' between them, no dots.
void choose_file(Window* window, std::vector<FileKind> kinds, std::function<void(std::optional<std::filesystem::path>)> done);

class Window {
public:
    // Returns null (and logs why) if the window cannot be created.
    static std::unique_ptr<Window> create(const WindowDesc& desc);
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // Processes pending events. Returns false once the user asked to close.
    // Keyboard and mouse input is collected for take_input_events().
    bool poll_events();
    // Goes on after the user asked to close (poll_events returned false): a question about unsaved work is up.
    void forget_close_request() { m_close_requested = false; }

    // Input received since the last call, oldest first.
    std::vector<InputEvent> take_input_events();

    // Text input (on-screen keyboards, IME composition) is only delivered
    // while enabled. Turn it on while a text field has focus.
    void set_text_input(bool enabled);

    // Relative mouse (looking around in play): the cursor hidden and held
    // in the window, motion reported as mouse_move's dx, dy.
    void set_relative_mouse(bool enabled);
    bool relative_mouse() const { return m_relative_mouse; }

    enum class Cursor : u8 { arrow, text, resize_all, resize_ns, resize_ew, resize_nesw,
                             resize_nwse, hand, not_allowed, hidden };
    void set_cursor(Cursor cursor);

    // Size of the drawable area in pixels (not points), as last seen by
    // poll_events or at creation.
    u32 pixel_width() const { return m_width; }
    u32 pixel_height() const { return m_height; }

    // Size in screen points, the unit request_size takes. Equal to the pixel
    // size unless the screen is high-DPI.
    u32 point_width() const;
    u32 point_height() const;
    // How much bigger than its points the system asks text to be drawn on this window's screen: its
    // display scaling on Windows and X11 (1.5 at 150%, where points are pixels), 1 where the points hold it already.
    float point_scale() const;
    // The same from the system's text scale in pixels and the pixels a point has (0: not known, so 1).
    static float point_scale(float display_scale, float pixel_density);

    // True once after the drawable size changed; the swap chain should resize.
    bool take_resized();

    // True once after poll_events (or wait_events) saw the window itself
    // handled: moved, sized, minimised or restored, focus come or gone, or
    // asked to be drawn again twice or more in the one poll. While its
    // title bar is held, or it is moved or sized, Windows runs the
    // window's messages itself and poll_events does not return (SDL asks
    // for a redraw every 10 ms meanwhile, which is the sign when nothing
    // moved): a long frame with this set was the desktop's doing, not the
    // program's.
    bool take_handled();

    // Minimised (or zero-sized): skip rendering and call wait_events instead.
    bool minimized() const { return m_minimized || m_width == 0 || m_height == 0; }

    // Sleeps until an event arrives or the timeout passes, then processes
    // events like poll_events. Use while minimised so the editor idles.
    bool wait_events(i32 timeout_ms);

    NativeWindow native() const;

    // Shows a picture drawn by the processor, pixel_width() x pixel_height() of 0x00RRGGBB, rows top to
    // bottom: for before a swap chain shows its first frame (after it, the system shows that one's
    // alone). False when it cannot, or the size is another. end_pixels gives its memory back.
    bool show_pixels(std::span<const u32> pixels, u32 width, u32 height);
    void end_pixels();

    // Off the screen for good, before the program ends (letting go of the device can take seconds).
    void hide();

    // Asks the OS to resize (in points) or minimise the window. The change arrives as an
    // event in the next poll_events (used by tests and the editor's layouts).
    void request_size(u32 width, u32 height);
    // Asks for the window borderless over the whole of its screen (at the desktop's resolution: no
    // display mode is changed), or back as a window of the size it had. The new size arrives as a
    // resize in a later poll_events. False (and logged): the OS would not.
    bool request_fullscreen(bool on);
    // As the OS has it now: over its whole screen; made as large as its screen's work area. (Its
    // size then is not the size it has as a plain window.)
    bool fullscreen() const;
    // The desktop mode of the screen the window is on: its size in pixels and refresh rate (zeros:
    // not known, as on the dummy driver).
    struct ScreenMode {
        u32 width = 0, height = 0, refresh_hz = 0;
    };
    ScreenMode screen_mode() const;
    bool maximized() const;
    // Whether it can take the keyboard's focus (not a WindowDesc::background window).
    bool focusable() const;
    // It has the keyboard's focus now.
    bool focused() const;
    void request_minimize();
    void request_restore();

    // The SDL window ID; tests use it to post synthetic OS events.
    u32 sdl_window_id_for_tests() const;

    friend void choose_file(Window* window, std::vector<FileKind> kinds, std::function<void(std::optional<std::filesystem::path>)> done);

    struct Impl;
    struct ConstructKey {
    private:
        friend class Window;
        ConstructKey() = default;
    };
    // Use Window::create; the key keeps this constructor private in practice.
    Window(ConstructKey, std::unique_ptr<Impl> impl);

private:
    std::unique_ptr<Impl> m_impl;
    u32 m_width = 0;
    u32 m_height = 0;
    bool m_resized = false;
    bool m_minimized = false;
    bool m_handled = false;
    bool m_close_requested = false;
    bool m_text_input = false;
    bool m_relative_mouse = false;
    Cursor m_cursor = Cursor::arrow;
    std::vector<InputEvent> m_input;
};

} // namespace giant::platform
