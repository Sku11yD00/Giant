#include "bars.h"

#include <algorithm>
#include <cstdio>

namespace giant::editor {

BarPlaces place_bar_groups(float centre, float end, float left_end, float middle, float right, float gap) {
    BarPlaces p;
    p.middle = std::max(centre - middle * 0.5f, left_end + gap);
    p.right = std::max(end - right, p.middle + middle + gap);
    return p;
}

std::string frame_numbers_text(const FrameNumbers& n) {
    std::string out;
    char part[64];
    const auto add = [&out](const char* text) {
        if (!out.empty()) out += "   ";
        out += text;
    };
    std::snprintf(part, sizeof part, "UI %.2f ms", static_cast<double>(n.ui_ms));
    add(part);
    if (n.gpu_ms > 0.0f) {
        std::snprintf(part, sizeof part, "GPU %.1f ms", static_cast<double>(n.gpu_ms));
        add(part);
    }
    if (n.vram_budget > 0) {
        constexpr double k_gb = 1024.0 * 1024.0 * 1024.0;
        std::snprintf(part, sizeof part, "VRAM %.1f / %.1f GB", static_cast<double>(n.vram_used) / k_gb,
                      static_cast<double>(n.vram_budget) / k_gb);
        add(part);
    }
    if (n.frame_ms > 0.0f) {
        std::snprintf(part, sizeof part, "%.2f ms  %.0f fps", static_cast<double>(n.frame_ms), 1000.0 / static_cast<double>(n.frame_ms));
    } else {
        std::snprintf(part, sizeof part, "%.2f ms", 0.0);
    }
    add(part);
    return out;
}

} // namespace giant::editor
