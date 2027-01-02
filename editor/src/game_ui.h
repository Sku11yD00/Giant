// The game's own UI in the editor (engine/ui): drawn over the scene, under
// the editor's panels, while playing (or always, or never: `show`). From
// the bottom: a crosshair, world markers (at their place or the screen's
// edge), screens from data (ui::Screen: named, drawn by layer, filled in
// from `values`, their compasses showing the markers, their buttons'
// clicks queued as events), short messages (toasts: "Saved", or what
// show_toast asks), a fade over everything (fade_to), and a mark while a
// save is being written (docs/architecture.md, "Game UI"). Each frame it
// sets the values `heading`, `playing` and, while playing, `player.speed`,
// `player.on_ground` and `player.climbing`. Built each frame
// after the frame's commands: a command's change shows from the next frame.
//
// Sized by the window: 1 UI unit is a pixel at 1080 lines high (scaled by
// height / 1080). The font's atlas is made and uploaded once, when this is
// made (characters beyond Latin join it as text brings them); a game's own
// typefaces (set_ui_font) are read on a job; a frame's UI is one canvas (a few draw calls). View state: nothing
// of it is saved or undone.
#pragma once

#include "giant/audio/lipsync.h"
#include "giant/core/types.h"
#include "giant/rhi/rhi.h"
#include "giant/ui/canvas.h"
#include "giant/ui/glyph_maker.h"
#include "giant/ui/hud.h"
#include "giant/ui/screen.h"

#include "giant/world/scene.h"

#include <functional>
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {
}

namespace giant::editor {

struct EditorState;
class Translations;

// A font file of the game's opened (nullptr, and `error` set: it is not there, or is no font). Any thread.
std::shared_ptr<const ui::FontFace> read_ui_font(const std::string& path, std::string& error);

class GameUi {
public:
    std::function<void(const ui::UiEvent& e)> pressed; // told of each button pressed on a screen of the game's own
    // Its font's atlas uploaded to `device` (null: not drawn: tests).
    // `jobs` (outliving it): what text shows beyond Latin letters is made on them (ui::GlyphMaker), from the
    // engine's font and the system's; null: it draws as '?'.
    explicit GameUi(rhi::Device* device, JobSystem* jobs = nullptr);
    ~GameUi();
    GameUi(const GameUi&) = delete;
    GameUi& operator=(const GameUi&) = delete;

    enum class Show : u8 { playing, always, never };
    static const char* to_string(Show show);
    Show show = Show::playing;
    // Times the window's scale (height / 1080): the player's UI scale setting (0.5 to 2).
    float ui_scale = 1.0f;

    // Shown for `seconds` (at most 30; the last 0.5 s fading), newest
    // lowest; at most k_max_toasts at once (the oldest goes).
    void toast(std::string text, double seconds = 3.0);
    static constexpr usize k_max_toasts = 4;
    static constexpr usize k_max_toast_bytes = 256;

    // The use prompt (use_state.h): "[E] open the gate", below the middle of
    // the view, while a use point can be used. `key` by its name (the
    // language's `key.<name>` when it has one), `label` with its "{#key}"s
    // said in the game's language (empty: the key alone). Made into text
    // only when it changes.
    void set_prompt(std::string_view key, const std::string& label);
    void clear_prompt();
    const std::string& prompt() const { return m_prompt_text; } // as shown ("": none)

    // Subtitles: the lines of what is being said (audio::LipSync's, each
    // shown while its part is spoken), bottom centre over the toasts,
    // "Speaker: text", the newest line lowest (at most k_max_spoken at once).
    // A player's settings: on, their size (0.5 to 2, times the UI's), and how dark the band behind
    // them is (0 none to 1 solid).
    struct SubtitleSettings {
        bool on = true;
        float size = 1.0f;
        bool speaker_names = true;
        float background = 0.6f;
    };
    SubtitleSettings subtitles;
    // A line starts being said (its sound played `rate` times as fast: a
    // giant's slowed voice, its subtitles as slow). The same speaker's last
    // line, still running, stops. Null or one with no lines: nothing shown.
    void say(std::string speaker, std::shared_ptr<const audio::LipSync> sync, float rate = 1.0f);
    static constexpr usize k_max_spoken = 4;
    struct ShownLine {
        std::string speaker;
        std::string text;
    };
    // The lines showing now, oldest first (whether or not the UI is drawn).
    std::vector<ShownLine> subtitle_lines() const;
    // `text` in the game's language: its "{#key}"s (and values) filled in when it has one (subtitles, toasts).
    std::string localized(const std::string& text) const;
    void stop_speech(); // every line said stops (a new scene, stop_sounds)

    // Screens: loaded from JSON under `name` (1 to 64 bytes; the same name
    // replaced, its focus kept), drawn by `layer` (higher on top; the same
    // layer by name). False (and `error` set) if it is not a screen, or there
    // would be more than k_max_screens or k_max_widgets in all.
    bool load_screen(const std::string& name, std::string_view json, int layer, std::string& error);
    // A screen (loaded) laid out smaller when what it shows would not fit in the window at the UI's
    // scale (a menu at UI scale 2 on a small window): its scale times what makes it fit, never more
    // than 1, found again only when its size changes. False: no such screen.
    bool fit_to_window(std::string_view name);
    bool remove_screen(const std::string& name);
    void clear_screens(); // (all but the reserved ones)
    // Names starting "menu." are the editor's own menus (game_menus.h):
    // MCP may not load or remove them, clearing keeps them, and
    // take_events leaves their events for the menus.
    static bool reserved(std::string_view name) { return name.starts_with("menu."); }
    const ui::Screen* screen(std::string_view name) const;
    int layer(std::string_view name) const;
    std::vector<std::string> screen_names() const; // drawn first to last
    usize screen_widgets() const;
    static constexpr usize k_max_screens = 32;
    static constexpr usize k_max_widgets = 16384;
    static constexpr int k_max_layer = 1000;
    static constexpr int k_top_layer = k_max_layer + 1; // the reserved screens' alone: over every screen a game loads

    // What the screens show ("{ammo}", a bar's "health"), set by the game.
    ui::Values values;

    // Markers in the world (ui::Markers): drawn under the screens, on their compasses.
    ui::Markers markers;

    // The whole UI (and the scene under it) fading to `color` at `alpha`
    // (0 clear, 1 solid) over `seconds` (0: at once; at most 30).
    void fade_to(u32 color, float alpha, double seconds);
    float fade_alpha() const { return m_fade_alpha; }
    float fade_target() const { return m_fade_target; }
    u32 fade_color() const { return m_fade_color; }

    // Images screens may show by name (`image`): a texture the game owns
    // (rgba8_unorm, sampled). 0 forgets it; forget it (or update) before
    // destroying it, as the last frame's list may still draw it.
    void set_image(const std::string& name, rhi::TextureId texture);
    usize images() const { return m_images.size(); }

    // A click at `point` (pixels, as last laid out): the top button shown
    // there, on the top screen with one (a screen showing a background
    // there takes it from those under it), queued as an event (and
    // returned). Whoever calls these asks `showing` first.
    std::optional<ui::UiEvent> click(ui::Vec2 point);
    // Pointed at: that button is hovered on its screen.
    void point(ui::Vec2 point);
    // Keys on one screen: the focus moved (+1 next, -1 previous), or the
    // focused button activated (queued, returned). False / none if no such screen.
    bool move_focus(std::string_view screen, int step);
    std::optional<ui::UiEvent> activate(std::string_view screen);
    // The focus put on button `id` of that screen ("": none).
    void focus(std::string_view screen, std::string id);
    // A button pressed by id (as if clicked), if shown on that screen.
    std::optional<ui::UiEvent> press(std::string_view screen, std::string_view id);
    // The events since last taken, oldest first (at most k_max_events: the oldest go),
    // but the reserved screens'.
    std::vector<ui::UiEvent> take_events();
    // Only those of screens named starting with `prefix` (the rest left queued).
    std::vector<ui::UiEvent> take_events_of(std::string_view prefix);
    usize events() const { return m_events.size(); }
    static constexpr usize k_max_events = 64;

    // Each frame, after the translations' own update: another language's fonts, and all its text's characters
    // made before they are shown (cheap unless something changed).
    void follow_language(const Translations& translations, const world::Scene& scene);
    // Inside a frame, before it is drawn: glyphs made since to the GPU; and after it is drawn.
    void upload();
    void after_draw(rhi::CommandList& cmd);
    const ui::GlyphMaker* glyphs() const { return m_glyphs; }
    bool asking() const { return m_asking != nullptr; } // the language's text still being gone through
    // Characters of what is shown that are still being made (a picture of it waits for them).
    usize letters_to_come() const;
    // The game's own typefaces (world::Scene::ui_fonts): read and made on a job when they change, put on once all
    // are (the ones before shown till then). Each frame, before follow_language.
    // `generation`: another scene's (EditorState::scene_generation) has its files looked at again, if they changed.
    void follow_fonts(const world::Scene& scene, u64 generation);
    // Of each asked for: whether it is on, still coming (neither), or why it cannot be.
    struct FontStatus {
        std::string name, path, error;
        const ui::Font* font = nullptr;
    };
    const std::vector<FontStatus>& fonts() const { return m_fonts; }
    bool fonts_coming() const { return m_reading != nullptr; }

    // Each frame: built for a `width` by `height` pixel target.
    void update(const EditorState& state, double seconds, float width, float height);
    bool shown() const { return m_shown; }
    // Whether it would be shown now (`show`, and playing), before the next frame says so.
    bool showing(const EditorState& state) const;
    rhi::UiDrawList list() const { return m_shown ? m_canvas.list() : rhi::UiDrawList{}; }

    const ui::Font* font() const { return m_font; } // what text with no typeface named is written in
    const std::string& error() const { return m_error; } // the font's, if it failed
    float scale() const { return m_scale; }
    usize toasts() const { return m_toasts.size(); }
    usize vertices() const { return m_shown ? m_canvas.vertices() : 0; }
    usize commands() const { return m_shown ? m_canvas.commands() : 0; }
    double build_ms() const { return m_build_ms; }

private:
    struct Loaded {
        std::unique_ptr<ui::Screen> screen;
        int layer = 0;
        bool fit = false;   // fit_to_window
        float shrink = 1.0f; // (what fits it: times the UI's scale)
    };
    void reorder(); // m_order from m_screens
    ui::Screen* find_screen(std::string_view name);
    void queue(const ui::UiEvent& e);

    std::map<std::string, Loaded, std::less<>> m_screens;
    std::vector<std::pair<std::string, Loaded*>> m_order; // drawn first to last
    std::map<std::string, rhi::TextureId, std::less<>> m_images;
    std::deque<ui::UiEvent> m_events;
    struct Toast {
        std::string text;
        double left = 0.0; // seconds
    };
    rhi::Device* m_device = nullptr;
    // A font, what makes its glyphs and where they are on the GPU.
    struct Typeface {
        std::unique_ptr<ui::Font> font;
        std::unique_ptr<ui::GlyphMaker> glyphs;
        std::vector<rhi::TextureHandle> atlas; // by the font's page
        // Of each page: no texture could be made (its characters are not drawn), and one was, but what it holds is
        // not yet written (undefined: not drawn from).
        std::array<bool, ui::Font::k_max_pages> failed{}, empty{};
    };
    JobSystem* m_jobs = nullptr;
    WaitGroup m_group;
    Typeface m_own;                  // the engine's (always kept: what the game's have not is drawn from it)
    std::vector<Typeface> m_games;   // the game's
    ui::Font* m_font = nullptr;      // of m_own, or the game's "text"
    ui::GlyphMaker* m_glyphs = nullptr;
    struct Reading; // the game's fonts being read on a job
    std::shared_ptr<Reading> m_reading;
    std::vector<world::UiFont> m_fonts_asked;
    u64 m_fonts_revision = 0, m_fonts_generation = 0;
    // Of each file asked for as it was read: when written, how long.
    std::vector<std::pair<i64, u64>> m_fonts_stamps;
    std::vector<Typeface> m_coming;  // read, their textures made one a frame
    std::vector<Typeface> m_leaving; // let go of, the few letters being made not yet given up
    double m_first_wait = 0.0;       // seconds a game's first typefaces were waited for, its text not drawn
    bool m_any_yet = false;
    std::vector<FontStatus> m_fonts;
    bool put_on_fonts(); // false: not all their textures yet
    void set_glyph_files(); // every font's, for the language
    template <typename F> void each_face(F&& f) {
        f(m_own);
        for (Typeface& t : m_games) f(t);
    }
    u64 m_language_seen = ~u64{0}; // Translations::builds
    std::string m_language;
    void begin_language(const Translations& translations, const world::Scene& scene);
    // The language's strings still to be asked for, some a frame.
    std::shared_ptr<const ui::Values::Strings> m_asking;
    ui::Values::Strings::const_iterator m_asking_at;
    bool upload_page(Typeface& face, usize page);
    void let_go(Typeface& face); // its textures
    std::string m_error;
    ui::Canvas m_canvas;
    std::deque<Toast> m_toasts;
    std::string m_prompt_key, m_prompt_label, m_prompt_text;
    struct Spoken {
        std::string speaker;
        std::shared_ptr<const audio::LipSync> sync;
        float rate = 1.0f;
        double seconds = 0.0; // into the line (its sound's time)
    };
    std::vector<Spoken> m_spoken;
    bool m_shown = false;
    float m_scale = 1.0f;
    float m_width = 0.0f, m_height = 0.0f; // the last frame's (0: none yet)
    ui::Rect m_area{};                     // where its screens, toasts and subtitles go: the viewport between the panels
    u32 m_fade_color = 0;
    float m_fade_alpha = 0.0f, m_fade_target = 0.0f, m_fade_rate = 0.0f; // alpha a second
    double m_build_ms = 0.0;
    u64 m_saves_seen = 0, m_autosaves_seen = 0; // as last seen
    bool m_saves_known = false;
    u64 m_failures_seen = 0;
};

} // namespace giant::editor
