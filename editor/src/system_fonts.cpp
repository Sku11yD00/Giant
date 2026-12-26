#include "system_fonts.h"

#include "giant/core/text.h"
#include "giant/core/text_files.h"

#include <algorithm>
#include <array>

namespace giant::editor {

namespace {

enum Script : u8 { japanese, simplified, traditional, korean, scripts };

// Which script's font comes first: the language's, then the others in an order of their own.
std::array<Script, scripts> order_of(std::string_view language) {
    const std::string_view base = language.substr(0, language.find_first_of("_-"));
    // (One of the parts after the first.)
    const auto part = [&](std::string_view wanted) {
        for (usize at = base.size(); at < language.size();) {
            const usize end = std::min(language.find_first_of("_-", at + 1), language.size());
            if (language.substr(at + 1, end - at - 1) == wanted) return true;
            at = end;
        }
        return false;
    };
    Script first = simplified;
    // (And what they are often taken for: the countries' codes, the longer ones.)
    if (base == "ja" || base == "jp" || base == "jpn") first = japanese;
    if (base == "ko" || base == "kr" || base == "kor") first = korean;
    if (base == "tw" || base == "hk") first = traditional;
    if (base == "zh" || base == "yue") {
        // (The script it names, before the country.)
        const bool old_forms = part("hant") || (!part("hans") && (base == "yue" || part("tw") || part("hk") || part("mo")));
        first = old_forms ? traditional : simplified;
    }
    std::array<Script, scripts> out{first};
    usize n = 1;
    for (const Script s : {simplified, japanese, traditional, korean}) {
        if (s != first) out[n++] = s;
    }
    return out;
}

void add(std::vector<ui::FontFile>& out, const std::filesystem::path& path, int index = 0) {
    std::error_code error;
    if (std::filesystem::is_regular_file(path, error)) out.push_back({path_to_utf8(path), index});
}

} // namespace

std::vector<ui::FontFile> windows_fonts(std::string_view language, const std::filesystem::path& folder) {
    std::vector<ui::FontFile> out;
    add(out, folder / "segoeui.ttf"); // (the alphabets the engine's own has not; no Chinese, Japanese or Korean in it)
    for (const Script s : order_of(language)) {
        // (The first of each that is there: the later ones are in every Windows.)
        const usize before = out.size();
        const auto any_of = [&](std::initializer_list<const char*> names) {
            for (const char* name : names) {
                if (out.size() == before) add(out, folder / name);
            }
        };
        switch (s) {
        case japanese: any_of({"YuGothM.ttc", "meiryo.ttc", "msgothic.ttc"}); break;
        case simplified: any_of({"msyh.ttc", "simsun.ttc"}); break;
        case traditional: any_of({"msjh.ttc", "mingliub.ttc"}); break;
        case korean: any_of({"malgun.ttf", "gulim.ttc"}); break;
        case scripts: break;
        }
    }
    add(out, folder / "LeelawUI.ttf"); // (Thai, Lao, Khmer)
    add(out, folder / "ebrima.ttf");   // (Ethiopic, N'Ko, Tifinagh, Vai)
    add(out, folder / "mmrtext.ttf");  // (Burmese)
    add(out, folder / "seguisym.ttf");
    return out;
}

std::vector<ui::FontFile> system_fonts(std::string_view language) {
#if defined(_WIN32)
    const std::filesystem::path windows = environment_path("SystemRoot");
    return windows_fonts(language, (windows.empty() ? std::filesystem::path("C:\\Windows") : windows) / "Fonts");
#else
    // (Where the usual distributions put them.)
    const std::filesystem::path fonts = "/usr/share/fonts";
    std::vector<ui::FontFile> out;
    add(out, fonts / "truetype/dejavu/DejaVuSans.ttf");
    for (const Script s : order_of(language)) {
        // (Noto's collection holds one of each: Japan's, Korea's, China's, Taiwan's.)
        const int index = s == japanese ? 0 : s == korean ? 1 : s == simplified ? 2 : 3;
        const usize before = out.size();
        add(out, fonts / "opentype/noto/NotoSansCJK-Regular.ttc", index);
        if (out.size() == before && s == japanese) add(out, fonts / "truetype/fonts-japanese-gothic.ttf");
        if (out.size() == before && s != japanese) add(out, fonts / "truetype/wqy/wqy-zenhei.ttc");
    }
    return out;
#endif
}

} // namespace giant::editor
