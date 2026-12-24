#include "ground_scan.h"

#include "giant/ai/json.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>

namespace giant::editor {

namespace {

enum class Channel { none, colour, normal, normal_green_down, roughness, occlusion, height };

// A file name's words, lower case, cut at everything that is not a letter or a digit.
std::vector<std::string> words_of(std::string_view stem) {
    std::vector<std::string> out;
    std::string word;
    for (const char c : ascii_lower(stem)) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            word += c;
        } else if (!word.empty()) {
            out.push_back(std::move(word));
            word.clear();
        }
    }
    if (!word.empty()) out.push_back(std::move(word));
    return out;
}

// "4k": 4, "8k": 8; 0 for a word that is no such size.
int thousands(const std::string& word) {
    if (word.size() < 2 || word.size() > 3 || word.back() != 'k') return 0;
    int n = 0;
    const auto [end, bad] = std::from_chars(word.data(), word.data() + word.size() - 1, n);
    return bad == std::errc() && end == word.data() + word.size() - 1 ? n : 0;
}

bool is_lod(const std::string& word) { return word.size() > 3 && word.compare(0, 3, "lod") == 0; }

Channel channel_of(const std::string& word) {
    static constexpr std::pair<std::string_view, Channel> k_names[] = {
        {"basecolor", Channel::colour},     {"basecolour", Channel::colour}, {"albedo", Channel::colour},
        {"diffuse", Channel::colour},       {"color", Channel::colour},      {"colour", Channel::colour},
        {"diff", Channel::colour},          {"col", Channel::colour},        {"normal", Channel::normal},
        {"nor", Channel::normal},           {"nrm", Channel::normal},        {"normalgl", Channel::normal},
        {"normaldx", Channel::normal_green_down},                            {"roughness", Channel::roughness},
        {"rough", Channel::roughness},      {"ao", Channel::occlusion},      {"occlusion", Channel::occlusion},
        {"ambientocclusion", Channel::occlusion},                            {"displacement", Channel::height},
        {"disp", Channel::height},          {"height", Channel::height},
    };
    for (const auto& [name, channel] : k_names) {
        if (word == name) return channel;
    }
    return Channel::none;
}

struct Named {
    Channel channel = Channel::none;
    int size = 0;    // thousands of texels a side its name says (0: not said)
    bool lod = false; // a coarser copy ("..._LOD2")
};

// A scan's images end in their channel ("..._4K_Basecolor.jpg", "..._Normal_LOD0.jpg"): the last
// word that is not a size or a level names it (so "Rough_Rock_Normal" is a normal map).
Named named(std::string_view stem) {
    Named out;
    const std::vector<std::string> words = words_of(stem);
    bool found = false;
    for (auto it = words.rbegin(); it != words.rend(); ++it) {
        if (const int k = thousands(*it)) {
            out.size = std::max(out.size, k);
        } else if (is_lod(*it)) {
            out.lod = out.lod || *it != "lod0";
        } else if (!found) {
            // ("normal" or "nor" before "gl" or "dx": two words in some sets.)
            if ((*it == "gl" || *it == "dx") && std::next(it) != words.rend() && channel_of(*std::next(it)) == Channel::normal) {
                out.channel = *it == "dx" ? Channel::normal_green_down : Channel::normal;
            } else {
                out.channel = channel_of(*it);
            }
            found = true;
        }
    }
    return out;
}

bool is_image(std::string_view extension) {
    const std::string e = ascii_lower(extension);
    return e == ".png" || e == ".jpg" || e == ".jpeg";
}

std::string_view stem_of(std::string_view path, std::string_view* extension = nullptr) {
    const usize slash = path.find_last_of("/\\");
    std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const usize dot = name.rfind('.');
    if (extension) *extension = dot == std::string_view::npos ? std::string_view{} : name.substr(dot);
    return dot == std::string_view::npos ? name : name.substr(0, dot);
}

// A path inside the folder as text with forward slashes.
std::string generic(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
}

} // namespace

float scan_metres(std::string_view text) {
    usize at = 0;
    while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) ++at;
    usize end = at;
    while (end < text.size() && ((text[end] >= '0' && text[end] <= '9') || text[end] == '.')) ++end;
    if (end == at) return 0.0f;
    // (Not std::from_chars for floats: not in every standard library the engine builds with.)
    double value = 0.0;
    double scale = 0.0; // 0 before the point, then the place of the next digit
    for (usize i = at; i < end; ++i) {
        if (text[i] == '.') {
            if (scale != 0.0) return 0.0f; // two points: not a number
            scale = 0.1;
        } else if (scale == 0.0) {
            value = value * 10.0 + (text[i] - '0');
        } else {
            value += (text[i] - '0') * scale;
            scale *= 0.1;
        }
    }
    const std::string rest = ascii_lower(text.substr(end));
    double unit = 1.0;
    if (rest.find("mm") != std::string::npos) {
        unit = 0.001;
    } else if (rest.find("cm") != std::string::npos) {
        unit = 0.01;
    } else if (rest.find("km") != std::string::npos) {
        unit = 1000.0;
    }
    const double metres = value * unit;
    return std::isfinite(metres) && metres > 0.0 ? static_cast<float>(metres) : 0.0f;
}

ScanSizes scan_sizes(std::string_view json_text) {
    ScanSizes out;
    const ai::Json json = ai::Json::parse(json_text, nullptr, false);
    if (!json.is_object()) return out;
    const auto metres = [](const ai::Json& value) {
        if (value.is_string()) return scan_metres(value.get<std::string>());
        if (value.is_number()) {
            const double v = value.get<double>();
            return std::isfinite(v) && v > 0.0 ? static_cast<float>(v) : 0.0f;
        }
        return 0.0f;
    };
    // The list of facts a scan carries: {"key": "scanArea", "value": "2x2 m"}, {"key": "height", "value": "0.092 m"}.
    float area = 0.0f;
    float physical = 0.0f;
    if (const auto meta = json.find("meta"); meta != json.end() && meta->is_array()) {
        for (const ai::Json& fact : *meta) {
            if (!fact.is_object() || !fact.contains("key") || !fact["key"].is_string() || !fact.contains("value")) continue;
            const std::string key = ascii_lower(fact["key"].get<std::string>());
            if (key == "scanarea") area = metres(fact["value"]);
            if (key == "physicalsize") physical = metres(fact["value"]);
            if (key == "height") out.relief = metres(fact["value"]);
        }
    }
    out.tiling = area > 0.0f ? area : physical;
    // Some say it only at the top, or with each image.
    if (out.tiling <= 0.0f) {
        if (const auto top = json.find("physicalSize"); top != json.end()) out.tiling = metres(*top);
    }
    if (out.tiling <= 0.0f) {
        if (const auto maps = json.find("maps"); maps != json.end() && maps->is_array() && !maps->empty()) {
            const ai::Json& first = maps->front();
            if (first.is_object() && first.contains("physicalSize")) out.tiling = metres(first["physicalSize"]);
        }
    }
    if (out.tiling > 0.0f) out.tiling = std::clamp(out.tiling, world::k_min_terrain_tiling, world::k_max_terrain_tiling);
    out.relief = std::min(out.relief, world::k_max_terrain_relief);
    return out;
}

GroundScan sort_scan_files(const std::vector<std::string>& files) {
    GroundScan out;
    struct Best {
        std::string path;
        int size = -1;
        bool lod = true;
        bool green_down = false;
    };
    Best best[7]; // (by Channel)
    bool unread_height = false;
    std::vector<std::string> sorted = files;
    std::sort(sorted.begin(), sorted.end()); // (the same pick whatever order the folder lists them in)
    for (const std::string& path : sorted) {
        std::string_view extension;
        const Named n = named(stem_of(path, &extension));
        if (n.channel == Channel::none) continue;
        if (!is_image(extension)) {
            unread_height = unread_height || n.channel == Channel::height;
            continue;
        }
        const bool green_down = n.channel == Channel::normal_green_down;
        Best& b = best[static_cast<usize>(green_down ? Channel::normal : n.channel)];
        // The whole image before a coarser copy, then the sharpest the name says.
        const bool better = b.path.empty() || (b.lod && !n.lod) || (b.lod == n.lod && n.size > b.size);
        if (better) b = {path, n.size, n.lod, green_down};
    }
    out.maps.base_color = best[static_cast<usize>(Channel::colour)].path;
    out.maps.normal = best[static_cast<usize>(Channel::normal)].path;
    out.maps.normal_green_down = best[static_cast<usize>(Channel::normal)].green_down;
    out.maps.roughness = best[static_cast<usize>(Channel::roughness)].path;
    out.maps.occlusion = best[static_cast<usize>(Channel::occlusion)].path;
    out.relief_map = best[static_cast<usize>(Channel::height)].path;
    if (out.maps.normal.empty()) out.notes.push_back("no normal image found: the ground is lit as flat");
    if (out.maps.roughness.empty()) out.notes.push_back("no roughness image found: the layer's plain roughness is used");
    if (out.maps.occlusion.empty()) out.notes.push_back("no occlusion image found");
    if (out.relief_map.empty()) {
        out.notes.push_back(unread_height ? "the height image is in a format the editor does not read (PNG or JPEG wanted): no relief"
                                          : "no height (displacement) image found: no relief");
    }
    return out;
}

GroundScan read_ground_scan(const std::string& folder, std::string& error) {
    namespace fs = std::filesystem;
    error.clear();
    const fs::path root = path_from_utf8(folder);
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        error = "no such folder: " + folder;
        return {};
    }
    std::string base = folder;
    std::replace(base.begin(), base.end(), '\\', '/');
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::vector<std::string> images;
    std::vector<fs::path> jsons;
    constexpr usize k_most_files = 4096; // (a folder that is no scan, as a whole drive: given up on)
    usize seen = 0;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it.depth() > 2) {
            it.disable_recursion_pending();
            continue;
        }
        if (++seen > k_most_files) {
            error = "too many files in " + folder + " for one scan";
            return {};
        }
        std::error_code file_ec;
        if (!it->is_regular_file(file_ec)) continue;
        const fs::path relative = it->path().lexically_relative(root);
        if (ascii_lower(path_to_utf8(it->path().extension())) == ".json") {
            jsons.push_back(it->path());
        } else {
            images.push_back(base + "/" + generic(relative));
        }
    }
    GroundScan out = sort_scan_files(images);
    if (out.maps.base_color.empty()) {
        error = "no colour image (a name ending in Basecolor, Albedo or Diffuse; PNG or JPEG) in " + folder;
        return {};
    }
    std::sort(jsons.begin(), jsons.end());
    for (const fs::path& path : jsons) {
        const std::optional<std::string> text = read_text_file(path, usize{8} << 20);
        if (!text) continue;
        const ScanSizes sizes = scan_sizes(*text);
        if (sizes.tiling <= 0.0f && sizes.relief <= 0.0f) continue;
        out.tiling = sizes.tiling;
        out.relief = sizes.relief;
        out.described_by = base + "/" + generic(path.lexically_relative(root));
        break;
    }
    if (out.tiling <= 0.0f) out.notes.push_back("no json beside the images says how large the scan is: the size is not set from it");
    if (out.relief <= 0.0f && !out.relief_map.empty()) {
        out.notes.push_back("no json beside the images says how high the scan stands: the relief is not set from it");
    }
    return out;
}

} // namespace giant::editor
