#include "theme.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::editor {

namespace {

constexpr Rgb hex(u32 v) { return {static_cast<u8>(v >> 16), static_cast<u8>(v >> 8), static_cast<u8>(v)}; }

// Each step up is a little lighter (darker in Light), so a card on a panel
// and a field on a card read without heavy borders. The hints (text3) are
// the lightest grey that still passes 4.5:1 on the lightest of them (field).
constexpr std::array<ThemeColors, 3> k_themes{{
    {"Dark", false, hex(0x111214), hex(0x17181b), hex(0x1d1f23), hex(0x25272c), hex(0x30333a), hex(0x2a2f3a), hex(0x2a2c31),
     hex(0x3c3f46), hex(0xe8e9ec), hex(0xb0b4bc), hex(0x969ba4), hex(0x26282d)},
    {"Midnight", false, hex(0x08090b), hex(0x0e0f12), hex(0x141519), hex(0x1b1d22), hex(0x272a31), hex(0x1f2530), hex(0x1e2024),
     hex(0x33363d), hex(0xeceef1), hex(0xadb2bb), hex(0x8e939c), hex(0x1d1f24)},
    {"Light", true, hex(0xe6e8ec), hex(0xf6f7f9), hex(0xffffff), hex(0xebedf1), hex(0xdcdfe5), hex(0xdbe6fb), hex(0xd6d9df),
     hex(0xbfc3cb), hex(0x16181c), hex(0x474c55), hex(0x5c626c), hex(0xffffff)},
}};

constexpr std::array<AccentChoice, 6> k_accents{{
    {"Blue", hex(0x4d8dff)},
    {"Violet", hex(0x8b6cff)},
    {"Teal", hex(0x2fb38a)},
    {"Orange", hex(0xf08a3c)},
    {"Rose", hex(0xe8578a)},
    {"Gold", hex(0xd9a520)},
}};

float channel(u8 v) {
    const float c = static_cast<float>(v) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float luminance(Rgb c) { return 0.2126f * channel(c.r) + 0.7152f * channel(c.g) + 0.0722f * channel(c.b); }

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool is_key_name(std::string_view word) {
    // One character: a capital letter or a symbol key ("Height (m)" and "Copy (2)" are not shortcuts;
    // a digit is a key only after a modifier, "Ctrl+1").
    if (word.size() == 1) {
        const char c = word[0];
        return (c >= 'A' && c <= 'Z') || (c > ' ' && c < '0' && c != '(' && c != ')') || (c > '9' && c < 'A') ||
               (c > 'Z' && c < 'a') || (c > 'z' && c < 127);
    }
    if (word.size() >= 2 && word.size() <= 3 && word[0] == 'F') {
        int n = 0;
        for (usize i = 1; i < word.size(); ++i) {
            if (word[i] < '0' || word[i] > '9') return false;
            n = n * 10 + (word[i] - '0');
        }
        return n >= 1 && n <= 12;
    }
    static constexpr std::string_view k_names[] = {"Ctrl", "Shift", "Alt", "Esc", "Enter", "Space", "Tab", "Delete", "Del",
                                                   "Backspace", "Home", "End", "PageUp", "PageDown", "Up", "Down", "Left",
                                                   "Right", "Insert", "Wheel", "Click", "Drag", "Middle", "Right-click"};
    for (const std::string_view k : k_names) {
        if (word == k) return true;
    }
    return false;
}

// "Ctrl+Shift+S", "W, E or R", "Esc": every part a key.
bool is_shortcut(std::string_view keys) {
    if (keys.empty() || keys.size() > 40) return false;
    usize at = 0;
    while (at <= keys.size()) {
        usize end = keys.size();
        usize next = keys.size() + 1;
        for (usize i = at; i < keys.size(); ++i) {
            if (keys[i] == '+') { end = i; next = i + 1; break; }
            if (keys.compare(i, 2, ", ") == 0) { end = i; next = i + 2; break; }
            if (keys.compare(i, 4, " or ") == 0) { end = i; next = i + 4; break; }
        }
        const std::string_view word = keys.substr(at, end - at);
        // A digit after a modifier: "Ctrl+1".
        if (word.size() == 1 && word[0] >= '0' && word[0] <= '9' && at > 0 && keys[at - 1] == '+') {
            at = next;
            continue;
        }
        // ("Ctrl++": the key is '+')
        if (word.empty() && !(end < keys.size() && keys[end] == '+' && end + 1 == keys.size())) return false;
        if (!word.empty() && !is_key_name(word)) return false;
        if (word.empty()) return true;
        at = next;
    }
    return true;
}

} // namespace

HelpText split_help(std::string_view text) {
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    // "... (Space)." ends in its shortcut too.
    std::string_view shown = text;
    if (!text.empty() && text.back() == '.') text.remove_suffix(1);
    if (text.size() < 3 || text.back() != ')') return {shown, {}};
    const usize open = text.rfind('(');
    if (open == std::string_view::npos) return {shown, {}};
    const std::string_view keys = text.substr(open + 1, text.size() - open - 2);
    if (!is_shortcut(keys)) return {shown, {}};
    std::string_view body = text.substr(0, open);
    while (!body.empty() && body.back() == ' ') body.remove_suffix(1);
    return {body, keys};
}

std::span<const ThemeColors> themes() { return k_themes; }

const ThemeColors* find_theme(std::string_view name) {
    for (const ThemeColors& t : k_themes) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

const ThemeColors& theme_colors(std::string_view name) {
    const ThemeColors* t = find_theme(name);
    return t != nullptr ? *t : k_themes[0];
}

std::span<const AccentChoice> accent_choices() { return k_accents; }

std::string_view density_name(Density density) { return density == Density::compact ? "compact" : "comfortable"; }

std::optional<Density> density_from(std::string_view name) {
    if (name == "comfortable") return Density::comfortable;
    if (name == "compact") return Density::compact;
    return std::nullopt;
}

std::optional<Rgb> parse_hex(std::string_view text) {
    if (!text.empty() && text.front() == '#') text.remove_prefix(1);
    if (text.size() != 6) return std::nullopt;
    u8 v[3] = {};
    for (usize i = 0; i < 3; ++i) {
        const int hi = hex_digit(text[i * 2]);
        const int lo = hex_digit(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        v[i] = static_cast<u8>(hi * 16 + lo);
    }
    return Rgb{v[0], v[1], v[2]};
}

std::string to_hex(Rgb rgb) {
    static constexpr char k_digits[] = "0123456789abcdef";
    std::string out = "#";
    for (const u8 v : {rgb.r, rgb.g, rgb.b}) {
        out += k_digits[v >> 4];
        out += k_digits[v & 15];
    }
    return out;
}

float contrast(Rgb a, Rgb b) {
    const float la = luminance(a);
    const float lb = luminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}

Rgb text_on(Rgb fill) {
    constexpr Rgb white{0xff, 0xff, 0xff};
    constexpr Rgb ink{0x10, 0x12, 0x16};
    return contrast(white, fill) >= contrast(ink, fill) ? white : ink;
}

Rgb solid_fill(Rgb accent) {
    constexpr Rgb white{0xff, 0xff, 0xff};
    constexpr Rgb black{0, 0, 0};
    Rgb fill = accent;
    for (int step = 1; step <= 8 && contrast(white, fill) < 4.5f; ++step) fill = mix(accent, black, 0.05f * static_cast<float>(step));
    return fill;
}

Rgb control_accent(const ThemeColors& theme, Rgb accent) {
    Rgb c = accent;
    for (int step = 1; step <= 10 && std::min({contrast(c, theme.field), contrast(c, theme.panel), contrast(c, theme.raised)}) < 3.0f; ++step) {
        c = mix(accent, theme.text, 0.08f * static_cast<float>(step));
    }
    return c;
}

Rgb pressed_fill(const ThemeColors& theme, Rgb accent) {
    Rgb c = mix(theme.chip, accent, 0.35f);
    for (int step = 1; step <= 6 && contrast(theme.text, c) < 4.5f; ++step) {
        c = mix(theme.chip, accent, 0.35f - 0.05f * static_cast<float>(step));
    }
    return c;
}

Rgb mix(Rgb a, Rgb b, float t) {
    t = std::isfinite(t) ? std::clamp(t, 0.0f, 1.0f) : 0.0f;
    const auto lerp = [t](u8 x, u8 y) {
        return static_cast<u8>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * t));
    };
    return {lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b)};
}

} // namespace giant::editor
