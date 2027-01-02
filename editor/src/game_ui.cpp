#include "game_ui.h"
#include "translations.h"

#include "editor_commands.h"
#include "game_menus.h"
#include "game_saves.h"
#include "play_state.h"
#include "system_fonts.h"
#include "viewport_camera.h"

#include "giant/core/log.h"
#include "giant/core/text.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace giant::editor {

namespace {

constexpr float k_lines = 1080.0f; // UI units down a screen

} // namespace

const char* GameUi::to_string(Show show) {
    switch (show) {
    case Show::playing: return "playing";
    case Show::always: return "always";
    case Show::never: return "never";
    }
    return "playing";
}

std::string GameUi::localized(const std::string& text) const {
    return text.find("{#") == std::string::npos ? text : ui::fill_text(text, values);
}

// The game's fonts, read and made on a job.
struct GameUi::Reading {
    std::vector<world::UiFont> asked;
    struct Made {
        std::unique_ptr<ui::Font> font;
        std::string error;
    };
    std::vector<Made> made;
    std::atomic<bool> done{false}, stop{false};
    bool grows = false; // (someone makes what it lacks)

    void run() {
        made.resize(asked.size());
        for (usize i = 0; i < asked.size() && !stop; ++i) {
            try {
                if (const std::shared_ptr<const ui::FontFace> face = read_ui_font(asked[i].path, made[i].error)) {
                    made[i].font = ui::Font::load(face, made[i].error);
                    if (made[i].font != nullptr) made[i].font->grow(grows); // (its tables made here)
                }
            } catch (const std::exception& e) { // (no memory for it)
                made[i].error = e.what();
            }
        }
        done.store(true, std::memory_order_release);
    }
};

std::shared_ptr<const ui::FontFace> read_ui_font(const std::string& path, std::string& error) {
    error.clear();
    std::vector<u8> bytes;
    try {
        const std::filesystem::path file = path_from_utf8(path);
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        if (ec || !std::filesystem::is_regular_file(file, ec)) {
            error = path + " is not there";
            return nullptr;
        }
        if (size > (u64{64} << 20)) {
            error = path + " is larger than 64 MB";
            return nullptr;
        }
        bytes.resize(static_cast<usize>(size));
        std::ifstream in(file, std::ios::binary);
        if (bytes.empty() || !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
            error = path + " could not be read";
            return nullptr;
        }
    } catch (const std::exception&) {
        error = path + " is not a path";
        return nullptr;
    }
    std::shared_ptr<const ui::FontFace> face = ui::FontFace::open(std::move(bytes), 0, error);
    if (face == nullptr) error = path + ": " + error;
    return face;
}

GameUi::GameUi(rhi::Device* device, JobSystem* jobs) : m_device(device), m_jobs(jobs) {
    values.set_strings(Translations::engine_strings_shared()); // (the engine's English, until a game's language is put on)
    m_own.font = ui::Font::load_default(m_error);
    m_font = m_own.font.get();
    if (m_font == nullptr) {
        log_error("editor", "the game UI's font: " + m_error);
        return;
    }
    if (m_jobs != nullptr) {
        m_own.glyphs = std::make_unique<ui::GlyphMaker>(*m_jobs);
        m_glyphs = m_own.glyphs.get();
        set_glyph_files();
    }
    if (m_device == nullptr) return;
    if (!upload_page(m_own, 0)) {
        m_error = "could not make the font's texture";
        log_error("editor", "the game UI: " + m_error);
    }
}

GameUi::~GameUi() {
    if (m_reading != nullptr) m_reading->stop = true;
    if (m_jobs != nullptr) m_jobs->wait(m_group);
    each_face([&](Typeface& face) { let_go(face); });
    for (Typeface& face : m_coming) let_go(face);
}

void GameUi::let_go(Typeface& face) {
    for (const rhi::TextureHandle t : face.atlas) {
        if (t.valid()) m_device->destroy(t);
    }
    face.atlas.clear();
}

bool GameUi::upload_page(Typeface& face, usize page) {
    ui::Font& font = *face.font;
    const std::vector<u8>& pixels = font.pages()[page].pixels;
    if (face.atlas.size() <= page) face.atlas.resize(page + 1);
    if (face.atlas[page].valid()) {
        const usize row = font.atlas_width();
        for (const ui::Font::Page::Rows& r : font.pages()[page].dirty) {
            // (Not taken, no room for it this frame: all of them again the next.)
            if (!m_device->write_texture(face.atlas[page], 0, r.from, {pixels.data() + r.from * row, (r.to - r.from) * row})) return true;
        }
        font.clean(page);
        if (face.empty[page]) font.more_textures[page] = rhi::ui_texture_id(face.atlas[page]);
        face.empty[page] = false;
        return true;
    }
    rhi::TextureDesc desc;
    desc.width = font.atlas_width();
    desc.height = font.atlas_height();
    desc.format = rhi::Format::r8_unorm;
    desc.usage = rhi::TextureUsage::sampled;
    desc.name = "game UI font atlas";
    // (The first as it is loaded; another is made empty before it is needed, and its rows written as they fill.)
    face.atlas[page] = page == 0 ? m_device->create_texture(desc, pixels) : m_device->create_texture(desc);
    if (!face.atlas[page].valid()) return false;
    face.empty[page] = page != 0;
    if (page == 0) {
        font.clean(page);
        font.texture = rhi::ui_texture_id(face.atlas[page]);
    }
    return true;
}

void GameUi::upload() {
    if (m_device == nullptr || m_font == nullptr) return;
    each_face([&](Typeface& face) {
        if (face.font == nullptr || face.font->texture == 0) return;
        for (usize i = 0; i < face.font->pages().size(); ++i) {
            if (face.failed[i]) continue;
            const bool begun = i < face.atlas.size() && face.atlas[i].valid();
            if (begun && face.font->pages()[i].dirty.empty()) continue;
            if (!upload_page(face, i) || (!begun && !face.font->pages()[i].dirty.empty() && !upload_page(face, i))) {
                face.failed[i] = true; // (not tried each frame: again with another language)
                log_error("editor", "the game UI: no room for more of its font");
            }
        }
    });
}

void GameUi::after_draw(rhi::CommandList& cmd) {
    // (Drawing moved them to shader_read; write_texture takes a texture in its common state.)
    each_face([&](const Typeface& face) {
        for (const rhi::TextureHandle t : face.atlas) {
            if (t.valid()) cmd.barrier(t, rhi::ResourceState::common);
        }
    });
}

usize GameUi::letters_to_come() const {
    usize n = m_own.font != nullptr ? m_own.font->shown_to_come() : 0;
    for (const Typeface& face : m_games) n += face.font->shown_to_come();
    return n + (m_reading != nullptr ? 1 : 0);
}

void GameUi::set_glyph_files() {
    // What one has not is drawn from the text's, the game's others as they are listed, the engine's, then the system's.
    std::vector<std::shared_ptr<const ui::FontFace>> faces;
    if (m_font != nullptr) faces.push_back(m_font->face());
    for (const Typeface& face : m_games) faces.push_back(face.font->face());
    if (m_own.font != nullptr) faces.push_back(m_own.font->face());
    std::vector<std::shared_ptr<const ui::FontFace>> once;
    for (std::shared_ptr<const ui::FontFace>& face : faces) {
        if (std::find(once.begin(), once.end(), face) == once.end()) once.push_back(std::move(face));
    }
    const std::vector<ui::FontFile> files = system_fonts(m_language);
    each_face([&](Typeface& face) {
        if (face.glyphs != nullptr) face.glyphs->set_files(*face.font, files, once);
    });
}

namespace {

std::vector<std::pair<i64, u64>> stamps_of(const std::vector<world::UiFont>& fonts) {
    std::vector<std::pair<i64, u64>> out;
    for (const world::UiFont& f : fonts) {
        std::error_code ec;
        std::pair<i64, u64> stamp{0, 0};
        try {
            const std::filesystem::path path = path_from_utf8(f.path);
            const auto size = std::filesystem::file_size(path, ec);
            if (!ec) stamp.second = size;
            const auto time = std::filesystem::last_write_time(path, ec);
            if (!ec) stamp.first = static_cast<i64>(time.time_since_epoch().count());
        } catch (const std::exception&) { // (no path: no file)
        }
        out.push_back(stamp);
    }
    return out;
}

} // namespace

void GameUi::follow_fonts(const world::Scene& scene, u64 generation) {
    if (m_own.font == nullptr) return;
    std::erase_if(m_leaving, [](Typeface& face) { return face.glyphs == nullptr || face.glyphs->stopped(); });
    if (m_reading != nullptr && m_reading->done.load(std::memory_order_acquire)) (void)put_on_fonts();
    const bool same = scene.ui_fonts == m_fonts_asked, other_scene = generation != m_fonts_generation;
    m_fonts_generation = generation;
    if (same && scene.ui_fonts.empty()) return;
    if (same && !other_scene && scene.ui_fonts_revision == m_fonts_revision) return;
    std::vector<std::pair<i64, u64>> stamps = stamps_of(scene.ui_fonts);
    if (same && other_scene && stamps == m_fonts_stamps) {
        m_fonts_revision = scene.ui_fonts_revision;
        return;
    }
    m_fonts_stamps = std::move(stamps);
    m_fonts_asked = scene.ui_fonts;
    m_fonts_revision = scene.ui_fonts_revision;
    m_fonts.clear();
    for (const world::UiFont& f : m_fonts_asked) m_fonts.push_back({f.name, f.path, {}, nullptr});
    if (m_reading != nullptr) m_reading->stop = true;
    for (Typeface& face : m_coming) let_go(face);
    m_coming.clear();
    m_reading = std::make_shared<Reading>(); // (one still being read finishes for nobody)
    m_reading->asked = m_fonts_asked;
    m_reading->grows = m_jobs != nullptr;
    if (m_fonts_asked.empty() || m_jobs == nullptr) {
        m_reading->run();
        while (!put_on_fonts()) {}
        return;
    }
    m_jobs->submit(m_group, [reading = m_reading] { reading->run(); });
}

bool GameUi::put_on_fonts() {
    const std::shared_ptr<Reading> read = m_reading;
    // Their textures, one a frame (four megabytes each).
    if (m_coming.size() < read->made.size()) {
        Reading::Made& made = read->made[m_coming.size()];
        Typeface face;
        face.font = std::move(made.font);
        if (face.font != nullptr && m_device != nullptr && !upload_page(face, 0)) {
            made.error = "no room for its texture";
            face.font = nullptr;
        }
        m_coming.push_back(std::move(face));
        if (m_coming.size() < read->made.size()) return false;
    }
    m_reading = nullptr;
    m_any_yet = true;
    m_own.font->set_named({});
    for (Typeface& face : m_games) {
        let_go(face);
        if (face.glyphs != nullptr && !face.glyphs->stopped()) m_leaving.push_back(std::move(face)); // (its last letters are not waited for)
    }
    m_games.clear();
    m_games.reserve(read->made.size()); // (their fonts are pointed at)
    m_font = m_own.font.get();
    m_glyphs = m_own.glyphs.get();
    m_fonts.clear();
    std::vector<std::pair<std::string, const ui::Font*>> named;
    for (usize i = 0; i < read->made.size(); ++i) {
        FontStatus status{read->asked[i].name, read->asked[i].path, std::move(read->made[i].error), nullptr};
        if (Typeface& face = m_coming[i]; face.font != nullptr) {
            if (m_jobs != nullptr) face.glyphs = std::make_unique<ui::GlyphMaker>(*m_jobs);
            status.font = face.font.get();
            named.emplace_back(status.name, status.font);
            if (status.name == world::k_text_font) {
                m_font = face.font.get();
                m_glyphs = face.glyphs.get();
            }
            m_games.push_back(std::move(face));
        }
        if (!status.error.empty()) log_warning("editor", "the game's font '" + status.name + "': " + status.error);
        m_fonts.push_back(std::move(status));
    }
    m_coming.clear();
    m_font->set_named(std::move(named));
    set_glyph_files();
    m_language_seen = ~u64{0}; // (its text asked for again, of these)
    return true;
}

void GameUi::follow_language(const Translations& translations, const world::Scene& scene) {
    if (m_glyphs == nullptr) return;
    if (translations.builds() != m_language_seen || translations.language() != m_language) begin_language(translations, scene);
    // (A long game's text is a million letters: some tens of thousands a frame, a fraction of a millisecond.)
    if (m_asking == nullptr) return;
    usize bytes = 0;
    for (; m_asking_at != m_asking->end() && bytes < 65536; ++m_asking_at) {
        ui::GlyphMaker::want(*m_font, m_asking_at->second);
        bytes += m_asking_at->second.size() + 16;
    }
    if (m_asking_at == m_asking->end()) m_asking.reset();
}

void GameUi::begin_language(const Translations& translations, const world::Scene& scene) {
    const bool other = translations.language() != m_language;
    m_language_seen = translations.builds();
    each_face([](Typeface& face) { face.failed = {}; });
    m_language = translations.language();
    set_glyph_files();
    each_face([&](Typeface& face) {
        if (other && face.font->no_room_count() > 0) face.font->forget_put(); // (full of what the language before said)
    });
    // The languages' names first (a player picks one by it), then all that this one says.
    for (const world::Language& l : scene.languages) ui::GlyphMaker::want(*m_font, l.name);
    m_asking = translations.strings();
    if (m_asking != nullptr) m_asking_at = m_asking->begin();
}

void GameUi::say(std::string speaker, std::shared_ptr<const audio::LipSync> sync, float rate) {
    if (sync == nullptr || sync->lines.empty()) return;
    if (m_glyphs != nullptr) {
        for (const auto& line : sync->lines) ui::GlyphMaker::want(*m_font, line.text); // (all of it now: made before its lines are said)
    }
    if (!speaker.empty()) std::erase_if(m_spoken, [&](const Spoken& s) { return s.speaker == speaker; });
    if (m_spoken.size() >= k_max_spoken) m_spoken.erase(m_spoken.begin());
    if (speaker.size() > audio::k_max_speaker_bytes) {
        usize n = audio::k_max_speaker_bytes;
        while (n > 0 && (static_cast<u8>(speaker[n]) & 0xC0) == 0x80) --n; // (not inside a letter)
        speaker.resize(n);
    }
    const float r = std::isfinite(rate) && rate > 0.0f ? std::clamp(rate, 0.1f, 4.0f) : 1.0f;
    m_spoken.push_back({std::move(speaker), std::move(sync), r, 0.0});
}

std::vector<GameUi::ShownLine> GameUi::subtitle_lines() const {
    std::vector<ShownLine> out;
    for (const Spoken& s : m_spoken) {
        if (const audio::SubtitleLine* line = audio::subtitle_at(*s.sync, s.seconds)) {
            out.push_back({localized(s.speaker.empty() ? s.sync->speaker : s.speaker), localized(line->text)});
        }
    }
    return out;
}

void GameUi::stop_speech() { m_spoken.clear(); }

void GameUi::set_prompt(std::string_view key, const std::string& label) {
    if (!m_prompt_text.empty() && m_prompt_key == key && m_prompt_label == label) return;
    m_prompt_key = key;
    m_prompt_label = label;
    std::string shown;
    if (!key.empty()) {
        const std::string* said = values.string("key." + m_prompt_key);
        shown = "[" + (said != nullptr ? *said : GameMenus::key_shown(key)) + "]";
    }
    if (!label.empty()) {
        if (!shown.empty()) shown += ' ';
        shown += localized(label);
    }
    // (A language's string may be long and of many lines: the prompt is one short line.)
    constexpr usize k_most = 160;
    if (shown.size() > k_most) {
        usize n = k_most;
        while (n > 0 && (static_cast<unsigned char>(shown[n]) & 0xC0) == 0x80) --n; // (not through a character)
        shown.resize(n);
    }
    for (char& ch : shown) {
        if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) ch = ' ';
    }
    m_prompt_text = shown.empty() ? std::string("[ ]") : std::move(shown);
}

void GameUi::clear_prompt() {
    if (!m_prompt_text.empty()) m_prompt_text.clear(); // (made again when next shown: the language may have changed)
}

void GameUi::toast(std::string text, double seconds) {
    if (text.size() > k_max_toast_bytes) {
        usize n = k_max_toast_bytes;
        while (n > 0 && (static_cast<u8>(text[n]) & 0xC0) == 0x80) --n; // (not inside a letter)
        text.resize(n);
    }
    if (!std::isfinite(seconds)) seconds = 3.0;
    while (m_toasts.size() >= k_max_toasts) m_toasts.pop_front();
    m_toasts.push_back({std::move(text), std::clamp(seconds, 0.1, 30.0)});
}

bool GameUi::fit_to_window(std::string_view name) {
    const auto it = m_screens.find(std::string(name));
    if (it == m_screens.end()) return false;
    it->second.fit = true;
    return true;
}

bool GameUi::load_screen(const std::string& name, std::string_view json, int layer, std::string& error) {
    error.clear();
    if (name.empty() || name.size() > 64) {
        error = "a screen's name is 1 to 64 bytes";
        return false;
    }
    if (layer < -k_max_layer || layer > (reserved(name) ? k_top_layer : k_max_layer)) {
        error = "a layer is from -" + std::to_string(k_max_layer) + " to " + std::to_string(k_max_layer);
        return false;
    }
    std::unique_ptr<ui::Screen> loaded = ui::Screen::load(json, error);
    if (loaded == nullptr) return false;
    const auto it = m_screens.find(name);
    if (it == m_screens.end() && m_screens.size() >= k_max_screens) {
        error = "at most " + std::to_string(k_max_screens) + " screens";
        return false;
    }
    const usize others = screen_widgets() - (it != m_screens.end() ? it->second.screen->widgets() : 0);
    if (others + loaded->widgets() > k_max_widgets) {
        error = "at most " + std::to_string(k_max_widgets) + " widgets on all screens";
        return false;
    }
    if (m_glyphs != nullptr) ui::GlyphMaker::want(*m_font, json); // (its text's characters, made before it is shown where they can be)
    // Laid out now for the last frame's size, so it is clicked (and hidden) as it will be drawn.
    if (m_font != nullptr && m_area.w > 0.0f && m_area.h > 0.0f)
        loaded->lay_out(*m_font, values, {m_area.w, m_area.h}, m_scale, nullptr, {m_area.x, m_area.y});
    if (it != m_screens.end()) {
        // Replaced: the focus kept where its button still is and is shown (none before the first frame).
        const std::string focus = it->second.screen->focused();
        if (!focus.empty() && loaded->find(focus) != nullptr && loaded->find(focus)->type == ui::WidgetType::button)
            loaded->focus(focus);
        it->second.screen = std::move(loaded); // (fit_to_window kept)
        it->second.layer = layer;
    } else {
        m_screens.emplace(name, Loaded{std::move(loaded), layer});
    }
    reorder();
    return true;
}

bool GameUi::remove_screen(const std::string& name) {
    if (m_screens.erase(name) == 0) return false;
    reorder();
    return true;
}

const ui::Screen* GameUi::screen(std::string_view name) const {
    const auto it = m_screens.find(name);
    return it != m_screens.end() ? it->second.screen.get() : nullptr;
}

ui::Screen* GameUi::find_screen(std::string_view name) {
    const auto it = m_screens.find(name);
    return it != m_screens.end() ? it->second.screen.get() : nullptr;
}

int GameUi::layer(std::string_view name) const {
    const auto it = m_screens.find(name);
    return it != m_screens.end() ? it->second.layer : 0;
}

void GameUi::reorder() {
    m_order.clear();
    for (auto& [name, loaded] : m_screens) m_order.emplace_back(name, &loaded);
    std::stable_sort(m_order.begin(), m_order.end(), [](const auto& a, const auto& b) { return a.second->layer < b.second->layer; });
}

void GameUi::clear_screens() {
    std::erase_if(m_screens, [](const auto& entry) { return !reserved(entry.first); });
    reorder();
}

std::vector<std::string> GameUi::screen_names() const {
    std::vector<std::string> out;
    for (const auto& entry : m_order) out.push_back(entry.first);
    return out;
}

usize GameUi::screen_widgets() const {
    usize n = 0;
    for (const auto& [name, loaded] : m_screens) n += loaded.screen->widgets();
    return n;
}

void GameUi::set_image(const std::string& name, rhi::TextureId texture) {
    if (name.empty() || name.size() > 128) return;
    if (texture == 0) {
        m_images.erase(name);
    } else if (m_images.size() < 1024 || m_images.contains(name)) {
        m_images[name] = texture;
    }
}

void GameUi::queue(const ui::UiEvent& e) {
    while (m_events.size() >= k_max_events) m_events.pop_front();
    m_events.push_back(e);
    if (pressed && !e.screen.starts_with("menu.")) pressed(e);
}

std::optional<ui::UiEvent> GameUi::click(ui::Vec2 p) {
    for (auto it = m_order.rbegin(); it != m_order.rend(); ++it) {
        if (const std::optional<std::string> id = it->second->screen->click(p)) {
            const ui::UiEvent e{it->first, *id};
            queue(e);
            return e;
        }
        if (it->second->screen->covers(p)) break; // (over the screens under it)
    }
    return std::nullopt;
}

void GameUi::point(ui::Vec2 p) {
    for (auto it = m_order.rbegin(); it != m_order.rend(); ++it) {
        if (it->second->screen->button_at(p) != nullptr) {
            it->second->screen->point(p);
            return;
        }
        if (it->second->screen->covers(p)) return;
    }
}

bool GameUi::move_focus(std::string_view name, int step) {
    ui::Screen* s = find_screen(name);
    if (s == nullptr) return false;
    s->move_focus(step);
    return true;
}

std::optional<ui::UiEvent> GameUi::activate(std::string_view name) {
    ui::Screen* s = find_screen(name);
    if (s == nullptr) return std::nullopt;
    const std::optional<std::string> id = s->activate();
    if (!id) return std::nullopt;
    const ui::UiEvent e{std::string(name), *id};
    queue(e);
    return e;
}

std::optional<ui::UiEvent> GameUi::press(std::string_view name, std::string_view id) {
    ui::Screen* s = find_screen(name);
    if (s == nullptr) return std::nullopt;
    const ui::Widget* w = s->find(id);
    if (w == nullptr || w->type != ui::WidgetType::button || !s->shown(id)) return std::nullopt;
    s->focus(std::string(id));
    const ui::UiEvent e{std::string(name), std::string(id)};
    queue(e);
    return e;
}

std::vector<ui::UiEvent> GameUi::take_events_of(std::string_view prefix) {
    std::vector<ui::UiEvent> out;
    std::erase_if(m_events, [&](const ui::UiEvent& e) {
        if (!e.screen.starts_with(prefix)) return false;
        out.push_back(e);
        return true;
    });
    return out;
}

std::vector<ui::UiEvent> GameUi::take_events() {
    std::vector<ui::UiEvent> out;
    std::erase_if(m_events, [&](const ui::UiEvent& e) {
        if (reserved(e.screen)) return false;
        out.push_back(e);
        return true;
    });
    return out;
}

void GameUi::focus(std::string_view name, std::string id) {
    if (ui::Screen* s = find_screen(name)) s->focus(std::move(id));
}

void GameUi::fade_to(u32 color, float alpha, double seconds) {
    if (!std::isfinite(alpha)) alpha = 0.0f;
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    m_fade_color = color & 0x00FFFFFFu;
    m_fade_target = std::clamp(alpha, 0.0f, 1.0f);
    seconds = std::min(seconds, 30.0);
    if (seconds <= 0.0) {
        m_fade_alpha = m_fade_target;
        m_fade_rate = 0.0f;
    } else {
        m_fade_rate = std::max(std::fabs(m_fade_target - m_fade_alpha) / static_cast<float>(seconds), 1e-4f);
    }
}

bool GameUi::showing(const EditorState& state) const {
    const bool playing = state.play != nullptr && state.play->playing();
    // (A game's UI is never hidden: its menus are the only way in and out.)
    return m_font != nullptr && (state.game_mode || show == Show::always || (show == Show::playing && playing));
}

void GameUi::update(const EditorState& state, double seconds, float width, float height) {
    const auto from = std::chrono::steady_clock::now();
    const bool playing = state.play != nullptr && state.play->playing();
    if (!std::isfinite(seconds) || seconds < 0.0) seconds = 0.0;
    // A save done (by hand or the autosave): said so.
    if (state.saves != nullptr) {
        const GameSaves::Status& s = state.saves->status();
        if (m_saves_known && s.saves > m_saves_seen) toast("{#menu.saved}", 2.0);
        if (m_saves_known && s.autosaves > m_autosaves_seen) toast("{#menu.autosaved}", 2.0);
        // One that failed on its job (after the menu that began it closed): said so.
        if (m_saves_known && s.failures > m_failures_seen) toast(s.error, 5.0);
        m_failures_seen = s.failures;
        m_saves_seen = s.saves;
        m_autosaves_seen = s.autosaves;
        m_saves_known = true;
    }
    // The fade, eased towards where it is going.
    if (m_fade_alpha < m_fade_target) m_fade_alpha = std::min(m_fade_alpha + m_fade_rate * static_cast<float>(seconds), m_fade_target);
    if (m_fade_alpha > m_fade_target) m_fade_alpha = std::max(m_fade_alpha - m_fade_rate * static_cast<float>(seconds), m_fade_target);
    // The values the editor gives the screens (rounded, so a screen lays out again only when they show a change).
    const render::View rv = to_view(state.camera);
    const ui::View view{rv.position, rv.orientation, rv.vertical_fov_degrees};
    values.set("heading", static_cast<double>(ui::heading_degrees(view.orientation))); // (smooth for compasses: show it as {heading:0})
    values.set("playing", playing);
    const std::optional<sim::CharacterState> player = playing ? state.play->player() : std::nullopt;
    if (player) {
        const double speed = std::hypot(player->velocity.x, player->velocity.z);
        values.set("player.speed", std::round(speed * 10.0) / 10.0);
        values.set("player.on_ground", player->on_ground);
        values.set("player.climbing", player->climbing);
    } else {
        values.erase("player.speed");
        values.erase("player.on_ground");
        values.erase("player.climbing");
    }
    each_face([](Typeface& face) {
        if (face.glyphs != nullptr) face.glyphs->update(*face.font);
    });
    for (Toast& t : m_toasts) t.left -= seconds;
    std::erase_if(m_toasts, [](const Toast& t) { return t.left <= 0.0; });
    for (Spoken& sp : m_spoken) sp.seconds += seconds * static_cast<double>(sp.rate);
    std::erase_if(m_spoken, [](const Spoken& sp) { return sp.sync->lines.empty() || sp.seconds >= sp.sync->lines.back().end; });

    const float setting = std::isfinite(ui_scale) ? std::clamp(ui_scale, 0.5f, 2.0f) : 1.0f;
    m_scale = std::isfinite(height) ? std::clamp(height / k_lines * setting, 0.25f, 8.0f) : 1.0f;
    m_shown = showing(state);
    m_width = std::isfinite(width) ? width : 0.0f;
    m_height = std::isfinite(height) ? height : 0.0f;
    // In the editor, the free view between its docked panels (a game shows all of the window).
    m_area = {0.0f, 0.0f, m_width, m_height};
    if (!state.game_mode) {
        const float* a = state.view_area;
        const float x0 = std::round(std::clamp(a[0], 0.0f, 1.0f) * m_width), y0 = std::round(std::clamp(a[1], 0.0f, 1.0f) * m_height);
        const float x1 = std::round(std::clamp(a[2], 0.0f, 1.0f) * m_width), y1 = std::round(std::clamp(a[3], 0.0f, 1.0f) * m_height);
        if (x1 - x0 >= 64.0f && y1 - y0 >= 64.0f) m_area = {x0, y0, x1 - x0, y1 - y0};
    }
    if (!m_shown) {
        markers.clear_placed();
        m_build_ms = 0.0;
        return;
    }
    const float s = m_scale;
    // A game that has just begun: its text comes in its own typeface, not first in the engine's (two seconds at most).
    // (One with none so far has shown its text: it stays while its first are read.)
    if (state.game_mode && m_reading == nullptr) m_any_yet = true;
    m_canvas.text_hidden = state.game_mode && !m_any_yet && m_reading != nullptr && m_first_wait < 2.0;
    if (m_canvas.text_hidden) m_first_wait += std::clamp(seconds, 0.001, 0.1); // (a slow frame is not all of it)
    m_canvas.begin(width, height, *m_font);
    const float cx = std::round(0.5f * width), cy = std::round(0.5f * height);

    // The crosshair while playing: a small cross, dark-edged so it shows on snow and in the dark.
    if (playing) {
        const float arm = std::round(9.0f * s), gap = std::round(4.0f * s), t = 2.0f * std::max(std::round(s), 1.0f);
        const float e = std::max(std::round(1.0f * s), 1.0f);
        const u32 dark = ui::rgba(0, 0, 0, 140), light = ui::rgba(255, 255, 255, 220);
        const float h = 0.5f * t; // (an even thickness: centred on the middle, on whole pixels)
        const ui::Rect arms[4] = {{cx - gap - arm, cy - h, arm, t},
                                  {cx + gap, cy - h, arm, t},
                                  {cx - h, cy - gap - arm, t, arm},
                                  {cx - h, cy + gap, t, arm}};
        for (const ui::Rect& r : arms) m_canvas.rect({r.x - e, r.y - e, r.w + 2.0f * e, r.h + 2.0f * e}, dark);
        for (const ui::Rect& r : arms) m_canvas.rect(r, light);
    }

    // Markers in the world, under the screens.
    markers.draw(m_canvas, *m_font, view, {width, height}, s);

    // Screens, by layer: laid out for this frame's size and values, then drawn.
    const auto image = [this](std::string_view name) -> rhi::TextureId {
        const auto it = m_images.find(name);
        return it != m_images.end() ? it->second : 0;
    };
    usize text = ui::Screen::k_max_text_bytes; // shown in all, a frame
    for (auto& [name, loaded] : m_order) {
        (void)name;
        const usize text_before = text;
        loaded->screen->lay_out(*m_font, values, {m_area.w, m_area.h}, s * loaded->shrink, &text, {m_area.x, m_area.y});
        if (loaded->fit) {
            // What it shows (all but its own box), against its area less a margin: smaller to fit, back up when it has room.
            ui::Rect box{};
            bool any = false;
            const auto grow = [&](const auto& self, const ui::Widget& w) -> void {
                for (const ui::Widget& c : w.children) {
                    if (!c.shown) continue;
                    if (c.rect.w > 0.0f && c.rect.h > 0.0f) {
                        if (!any) box = c.rect;
                        const float x0 = std::min(box.x, c.rect.x), y0 = std::min(box.y, c.rect.y);
                        const float x1 = std::max(box.x + box.w, c.rect.x + c.rect.w), y1 = std::max(box.y + box.h, c.rect.y + c.rect.h);
                        box = {x0, y0, x1 - x0, y1 - y0};
                        any = true;
                    }
                    self(self, c);
                }
            };
            grow(grow, loaded->screen->root());
            if (any && box.w > 0.0f && box.h > 0.0f) {
                const float room = 0.96f;
                const float want = std::max(std::min({1.0f, loaded->shrink * room * m_area.w / box.w, loaded->shrink * room * m_area.h / box.h}), 0.1f);
                if (std::isfinite(want) && std::fabs(want - loaded->shrink) > 0.01f * loaded->shrink) {
                    loaded->shrink = want;
                    text = text_before;
                    loaded->screen->lay_out(*m_font, values, {m_area.w, m_area.h}, s * loaded->shrink, &text, {m_area.x, m_area.y});
                }
            }
        }
        loaded->screen->advance(seconds);
        loaded->screen->draw(m_canvas, *m_font, values, s * loaded->shrink, image, markers.compass_marks());
    }

    // Subtitles: bottom centre, under the toasts, newest lowest: "Speaker: line"
    // (wrapped at 1400 units) on a dark band.
    const float area_cx = std::round(m_area.x + 0.5f * m_area.w), area_bottom = m_area.y + m_area.h;
    float bottom = area_bottom - 70.0f * s;
    if (subtitles.on) {
        const float size = std::isfinite(subtitles.size) ? std::clamp(subtitles.size, 0.5f, 2.0f) : 1.0f;
        ui::TextStyle line_style;
        line_style.size = 30.0f * s * size;
        line_style.align = ui::Align::center;
        line_style.wrap = std::max(1.0f, std::min(1400.0f * s, m_area.w - 64.0f * s)); // (never past the screen's sides)
        line_style.shadow = std::max(1.0f, 2.0f * s);
        const std::vector<ShownLine> lines = subtitle_lines();
        const float pad_x = 16.0f * s, pad_y = 6.0f * s, gap = 8.0f * s;
        const float band = std::isfinite(subtitles.background) ? std::clamp(subtitles.background, 0.0f, 1.0f) : 0.6f;
        // (0.6, the default: the 150 of 255 it always was; 1: solid.)
        const u8 band_alpha = static_cast<u8>(std::lround(band <= 0.6f ? band * 250.0f : 150.0f + (band - 0.6f) * 262.5f));
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            const std::string shown = subtitles.speaker_names && !it->speaker.empty() ? it->speaker + ": " + it->text : it->text;
            const ui::Vec2 size_px = ui::measure(*m_font, shown, line_style);
            const float y = bottom - size_px.y;
            if (band_alpha != 0)
                m_canvas.rect({area_cx - 0.5f * size_px.x - pad_x, y - pad_y, size_px.x + 2.0f * pad_x, size_px.y + 2.0f * pad_y},
                              ui::rgba(8, 10, 12, band_alpha));
            line_style.color = ui::rgba(255, 255, 255, 255);
            m_canvas.text({area_cx - 0.5f * line_style.wrap, y}, shown, line_style);
            bottom = y - 2.0f * pad_y - gap;
        }
    }
    bottom = std::min(bottom, area_bottom - 130.0f * s);

    // Toasts: bottom centre over the subtitles, newest lowest, on a dark band (wrapped at 1200 units).
    ui::TextStyle style;
    style.size = 26.0f * s;
    style.align = ui::Align::center;
    style.wrap = std::max(1.0f, std::min(1200.0f * s, m_area.w - 64.0f * s));
    const float pad_x = 18.0f * s, pad_y = 8.0f * s, gap = 16.0f * s;
    for (auto it = m_toasts.rbegin(); it != m_toasts.rend(); ++it) {
        const float fade = static_cast<float>(std::clamp(it->left / 0.5, 0.0, 1.0));
        const std::string toast_text = localized(it->text);
        const ui::Vec2 size = ui::measure(*m_font, toast_text, style);
        const auto alpha = [&](float a) { return static_cast<u8>(std::lround(a * fade)); };
        const float y = bottom - size.y;
        m_canvas.rect({area_cx - 0.5f * size.x - pad_x, y - pad_y, size.x + 2.0f * pad_x, size.y + 2.0f * pad_y},
                      ui::rgba(10, 12, 14, alpha(170.0f)));
        style.color = ui::rgba(255, 255, 255, alpha(255.0f));
        m_canvas.text({area_cx - 0.5f * style.wrap, y}, toast_text, style); // (centred within the wrap's width)
        bottom = y - 2.0f * pad_y - gap;
    }
    // The use prompt: below the middle of the view, on a dark band.
    if (!m_prompt_text.empty()) {
        ui::TextStyle prompt_style;
        prompt_style.size = 28.0f * s;
        prompt_style.align = ui::Align::center;
        prompt_style.wrap = std::max(1.0f, std::min(1000.0f * s, m_area.w - 64.0f * s));
        prompt_style.shadow = std::max(1.0f, 2.0f * s);
        prompt_style.color = ui::rgba(255, 255, 255, 255);
        const ui::Vec2 size = ui::measure(*m_font, m_prompt_text, prompt_style);
        // (Above the subtitles and toasts when they reach that high; never off the top.)
        const float y = std::max(m_area.y + pad_y, std::min(std::round(m_area.y + 0.62f * m_area.h), bottom - size.y - pad_y));
        m_canvas.rect({area_cx - 0.5f * size.x - pad_x, y - pad_y, size.x + 2.0f * pad_x, size.y + 2.0f * pad_y}, ui::rgba(10, 12, 14, 170));
        m_canvas.text({area_cx - 0.5f * prompt_style.wrap, y}, m_prompt_text, prompt_style);
    }
    // The fade, over everything.
    if (m_fade_alpha > 0.0f)
        m_canvas.rect({0.0f, 0.0f, width, height}, m_fade_color | (static_cast<u32>(std::lround(m_fade_alpha * 255.0f)) << 24));

    // A save being written: a mark at the bottom right.
    const std::string doing = state.saves != nullptr ? state.saves->status().doing : std::string();
    if (doing == "saving" || doing == "loading" || doing == "applying") {
        ui::TextStyle mark;
        mark.size = 22.0f * s;
        mark.align = ui::Align::right;
        mark.color = ui::rgba(255, 255, 255, 200);
        mark.shadow = std::max(1.0f, 2.0f * s);
        m_canvas.text({m_area.x + m_area.w - 32.0f * s, m_area.y + m_area.h - 56.0f * s}, said(&values, doing == "saving" ? "menu.saving" : "menu.loading_mark"), mark);
    }
    m_build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
}

} // namespace giant::editor
