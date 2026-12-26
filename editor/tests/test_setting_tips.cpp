// The table of what each control is for (ui/setting_tips.h).
#include "../src/ui/setting_tips.h"

#include "giant_test.h"

#include "giant/core/types.h"

#include <cstdio>
#include <set>
#include <string>

using namespace giant;
using namespace giant::editor;

GIANT_TEST("setting tips: a panel's own words before the label's, whatever its id") {
    GIANT_CHECK(!setting_tip("Details", "Roughness").empty() && setting_tip("Details", "Roughness") == setting_tip("", "Roughness##2"));
    GIANT_CHECK(setting_tip("Picture", "Temperature") != setting_tip("Weather", "Temperature"));
    GIANT_CHECK(setting_tip("Timeline", "Play###play") == setting_tip("Timeline", "Play") && !setting_tip("Timeline", "Play").empty());
    GIANT_CHECK(!setting_tip("Assets", "##asset_search").empty()); // (one with no words: by its id)
    GIANT_CHECK(setting_tip("Details", "No such thing").empty() && setting_tip("", "").empty());
}

GIANT_TEST("setting tips: each control once, in whole sentences") {
    std::set<std::string_view> seen;
    for (int i = 0; i < setting_tip_count(); ++i) {
        const std::string_view key = setting_tip_key(i);
        const usize slash = key.find('/');
        const std::string_view text = slash == std::string_view::npos || key == "Rain / snow" ? setting_tip("", key) : setting_tip(key.substr(0, slash), key.substr(slash + 1));
        const bool good = seen.insert(key).second && text.size() > 8 && text.size() < 200 && text.ends_with('.');
        if (!good) std::printf("  %.*s\n", static_cast<int>(key.size()), key.data());
        GIANT_CHECK(good);
    }
}
