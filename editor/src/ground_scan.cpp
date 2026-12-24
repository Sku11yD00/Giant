#include "ground_scan.h"

#include "giant/ai/json.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

enum class Channel { none, colour, normal, normal_green_down, roughness, roughness_metal, occlusion, height, count };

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

bool digits(std::string_view word) {
    return !word.empty() && std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// A word that says how sharp the image is: "4k": 4, "8k": 8, "4096" and "2048x2048": 4 and 2. 0 for any other.
int thousands(const std::string& word) {
    int n = 0;
    if (word.size() >= 2 && word.size() <= 3 && word.back() == 'k' && digits(std::string_view(word).substr(0, word.size() - 1))) {
        std::from_chars(word.data(), word.data() + word.size() - 1, n);
        return n;
    }
    const usize by = word.find('x');
    const std::string_view side = std::string_view(word).substr(0, by);
    if (by != std::string::npos && !digits(std::string_view(word).substr(by + 1))) return 0;
    if (!digits(side) || side.size() < 3 || side.size() > 5) return 0;
    std::from_chars(side.data(), side.data() + side.size(), n);
    return n >= 256 ? std::max(n / 1000, 1) : 0;
}

// "lod0", "lod3": a level of the image (not "lodge").
bool is_lod(const std::string& word) { return word.size() > 3 && word.compare(0, 3, "lod") == 0 && digits(std::string_view(word).substr(3)); }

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
        {"orm", Channel::roughness_metal},  {"arm", Channel::roughness_metal},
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
        } else if (digits(*it)) {
            // (a number in the name: "Ground037", a version)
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

// What texture::decode_image reads.
bool is_image(std::string_view extension) {
    const std::string e = ascii_lower(extension);
    return e == ".png" || e == ".jpg" || e == ".jpeg" || e == ".tga" || e == ".bmp";
}

// The folder a file lies in ("" for one with none before its name).
std::string_view folder_of(std::string_view path) {
    const usize slash = path.find_last_of("/\\");
    return slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash);
}

// Files a scan's folder holds that are none of its images: hidden ones, and what unpacking leaves behind.
bool set_aside(std::string_view path) {
    const usize slash = path.find_last_of("/\\");
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    return name.empty() || name.front() == '.' || path.find("__MACOSX") != std::string_view::npos;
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
    const auto blank = [&](usize& i) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
    };
    // (Not std::from_chars for floats: not in every standard library the engine builds with.)
    const auto number = [&](usize& i, double& value) {
        const usize from = i;
        double scale = 0.0; // 0 before the point, then the place of the next digit
        bool any = false;
        value = 0.0;
        for (; i < text.size() && ((text[i] >= '0' && text[i] <= '9') || text[i] == '.'); ++i) {
            if (text[i] == '.') {
                if (scale != 0.0) return false; // two points: not a number
                scale = 0.1;
            } else if (scale == 0.0) {
                value = std::min(value * 10.0 + (text[i] - '0'), 1e12);
                any = true;
            } else {
                value += (text[i] - '0') * scale;
                scale *= 0.1;
                any = true;
            }
        }
        return any && i > from;
    };
    usize at = 0;
    blank(at);
    double value = 0.0;
    if (!number(at, value)) return 0.0f;
    // "2x2", "2 x 1.5": the first of the pair is the length.
    for (;;) {
        usize next = at;
        blank(next);
        if (next >= text.size() || (text[next] != 'x' && text[next] != 'X')) break;
        ++next;
        blank(next);
        double other = 0.0;
        if (!number(next, other)) return 0.0f;
        at = next;
    }
    blank(at);
    usize end = at;
    while (end < text.size() && ((text[end] >= 'a' && text[end] <= 'z') || (text[end] >= 'A' && text[end] <= 'Z'))) ++end;
    const std::string unit = ascii_lower(text.substr(at, end - at));
    blank(end);
    if (end != text.size()) return 0.0f; // more than a length: not read as one
    double metres = 0.0;
    if (unit.empty() || unit == "m" || unit == "meter" || unit == "meters" || unit == "metre" || unit == "metres") {
        metres = value;
    } else if (unit == "cm") {
        metres = value * 0.01;
    } else if (unit == "mm") {
        metres = value * 0.001;
    } else if (unit == "km") {
        metres = value * 1000.0;
    }
    return metres > 0.0 ? static_cast<float>(std::min(metres, 1e9)) : 0.0f;
}

ScanSizes scan_sizes(std::string_view json_text) {
    ScanSizes out;
    const ai::Json json = ai::Json::parse(json_text, nullptr, false);
    if (!json.is_object()) return out;
    const auto metres = [](const ai::Json& value) {
        if (value.is_string()) return scan_metres(value.get<std::string>());
        if (value.is_number()) {
            const double v = value.get<double>();
            return std::isfinite(v) && v > 0.0 ? static_cast<float>(std::min(v, 1e9)) : 0.0f;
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
            const float said = metres(fact["value"]);
            if (said <= 0.0f) continue; // (one said twice, once empty: the one that says something)
            if (key == "scanarea") area = said;
            if (key == "physicalsize") physical = said;
            if (key == "height") out.relief = said;
        }
    }
    out.tiling = area > 0.0f ? area : physical;
    // Some say it only at the top, or with each image.
    if (out.tiling <= 0.0f) {
        if (const auto top = json.find("physicalSize"); top != json.end()) out.tiling = metres(*top);
    }
    if (out.tiling <= 0.0f) {
        if (const auto maps = json.find("maps"); maps != json.end() && maps->is_array()) {
            for (const ai::Json& map : *maps) {
                if (out.tiling <= 0.0f && map.is_object() && map.contains("physicalSize")) out.tiling = metres(map["physicalSize"]);
            }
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
    Best best[static_cast<usize>(Channel::count)];
    bool unread[static_cast<usize>(Channel::count)] = {};
    std::vector<std::string> sorted;
    for (const std::string& path : files) {
        if (!set_aside(path)) sorted.push_back(path);
    }
    std::sort(sorted.begin(), sorted.end()); // (the same pick whatever order the folder lists them in)
    // One scan is one folder of images: where the colour image lies. Colour images in several
    // folders are several scans, and no one layer is made of a mix of them.
    std::string_view home;
    bool found_home = false;
    for (const std::string& path : sorted) {
        std::string_view extension;
        if (named(stem_of(path, &extension)).channel != Channel::colour || !is_image(extension)) continue;
        if (found_home && folder_of(path) != home) {
            out.several = true;
            return out;
        }
        home = folder_of(path);
        found_home = true;
    }
    for (const std::string& path : sorted) {
        std::string_view extension;
        const Named n = named(stem_of(path, &extension));
        if (n.channel == Channel::none || (found_home && folder_of(path) != home)) continue;
        const bool green_down = n.channel == Channel::normal_green_down;
        const usize channel = static_cast<usize>(green_down ? Channel::normal : n.channel);
        if (!is_image(extension)) {
            unread[channel] = true;
            continue;
        }
        Best& b = best[channel];
        // The whole image before a coarser copy, then the sharpest the name says; of a normal map
        // kept both ways, the one with green up (what the engine reads without being told).
        const bool better = b.path.empty() || (b.lod && !n.lod) ||
                            (b.lod == n.lod && (n.size > b.size || (n.size == b.size && b.green_down && !green_down)));
        if (better) b = {path, n.size, n.lod, green_down};
    }
    const auto of = [&](Channel c) -> const std::string& { return best[static_cast<usize>(c)].path; };
    const auto missing = [&](Channel c, const char* what, const char* then) {
        if (!of(c).empty()) return;
        out.notes.push_back(unread[static_cast<usize>(c)]
                                ? std::string("the ") + what + " image is in a format the editor does not read (PNG, JPEG, TGA or BMP wanted): " + then
                                : std::string("no ") + what + " image found: " + then);
    };
    out.maps.base_color = of(Channel::colour);
    out.colour_unread = of(Channel::colour).empty() && unread[static_cast<usize>(Channel::colour)];
    out.maps.normal = of(Channel::normal);
    out.maps.normal_green_down = best[static_cast<usize>(Channel::normal)].green_down;
    // A packed image (occlusion, roughness, metal) where there is one: its roughness is read.
    out.maps.roughness_metal = of(Channel::roughness_metal);
    if (out.maps.roughness_metal.empty()) out.maps.roughness = of(Channel::roughness);
    out.maps.occlusion = of(Channel::occlusion);
    out.relief_map = of(Channel::height);
    missing(Channel::normal, "normal", "the ground is lit as flat");
    if (out.maps.roughness_metal.empty()) missing(Channel::roughness, "roughness", "the layer's plain roughness is used");
    missing(Channel::occlusion, "occlusion", "none is used");
    missing(Channel::height, "height (displacement)", "no relief");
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
    std::vector<std::string> jsons;
    constexpr usize k_most_files = 4096; // (a folder that is no scan, as a whole drive: given up on)
    constexpr int k_deepest = 2;         // folders down the images may lie
    usize seen = 0;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        if (++seen > k_most_files) {
            error = "too many files in " + folder + " for one scan";
            return {};
        }
        std::error_code file_ec;
        if (it->is_directory(file_ec)) {
            if (it.depth() >= k_deepest) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(file_ec)) continue;
        std::string path = base + "/" + generic(it->path().lexically_relative(root));
        if (set_aside(path)) continue;
        (ascii_lower(path_to_utf8(it->path().extension())) == ".json" ? jsons : images).push_back(std::move(path));
    }
    const bool cut_short = static_cast<bool>(ec);
    GroundScan out = sort_scan_files(images);
    if (out.several) {
        error = "several scans in " + folder + " (colour images in more than one folder): name one scan's own folder";
        return {};
    }
    if (out.maps.base_color.empty()) {
        error = out.colour_unread ? "the colour image in " + folder + " is in a format the editor does not read (PNG, JPEG, TGA or BMP wanted)"
                                  : "no colour image (a name ending in Basecolor, Albedo, Diffuse or Color) in " + folder;
        return {};
    }
    if (cut_short) out.notes.push_back("the folder could not be read to its end (" + ec.message() + "): some files may be missing");
    // The json: beside the images first, then in the folders above them up to the one given (never
    // in another scan's folder beside). Each size from the first that says it; a few tried at most.
    const std::string_view home = folder_of(out.maps.base_color);
    std::stable_sort(jsons.begin(), jsons.end(), [](const std::string& a, const std::string& b) {
        const usize da = folder_of(a).size();
        const usize db = folder_of(b).size();
        return da != db ? da > db : a < b; // (the deepest first: of those that lead to the images, the nearest)
    });
    constexpr usize k_most_jsons = 8;
    usize tried = 0;
    for (const std::string& path : jsons) {
        const std::string_view in = folder_of(path);
        const bool above = home == in || (home.size() > in.size() && home.substr(0, in.size()) == in && home[in.size()] == '/');
        if (!above || (out.tiling > 0.0f && out.relief > 0.0f)) continue;
        if (++tried > k_most_jsons) break;
        const std::optional<std::string> text = read_text_file(path_from_utf8(path), usize{1} << 20);
        if (!text) continue;
        const ScanSizes sizes = scan_sizes(*text);
        if (sizes.tiling <= 0.0f && sizes.relief <= 0.0f) continue;
        if (out.tiling <= 0.0f) out.tiling = sizes.tiling;
        if (out.relief <= 0.0f) out.relief = sizes.relief;
        if (out.described_by.empty()) out.described_by = path;
    }
    if (out.tiling <= 0.0f) out.notes.push_back("no json beside the images says how large the scan is: the size is not set from it");
    if (out.relief <= 0.0f && !out.relief_map.empty()) {
        out.notes.push_back("no json beside the images says how high the scan stands: no relief is set (give `relief`)");
    }
    return out;
}

} // namespace giant::editor
