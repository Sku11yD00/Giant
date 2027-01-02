#include "giant/anim/body_roles.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <initializer_list>
#include <string_view>

namespace giant::anim {

namespace {

bool one_of(std::string_view word, std::initializer_list<std::string_view> of) {
    return std::find(of.begin(), of.end(), word) != of.end();
}

// "mixamorig:LeftHandIndex1" as {"left", "hand", "index", "1"}: past any namespace, cut where
// letters turn to digits, lower case to upper and at anything else; lower case.
std::vector<std::string> tokens_of(std::string_view name) {
    if (const usize cut = name.find_last_of(":|"); cut != std::string_view::npos) name.remove_prefix(cut + 1);
    enum class Kind : u8 { other, lower, upper, digit };
    const auto kind = [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isdigit(u) != 0) return Kind::digit;
        if (std::isupper(u) != 0) return Kind::upper;
        return std::isalpha(u) != 0 ? Kind::lower : Kind::other;
    };
    std::vector<std::string> out;
    Kind before = Kind::other;
    for (usize i = 0; i < name.size(); ++i) {
        const Kind k = kind(name[i]);
        if (k != Kind::other) {
            const bool word_starts = before == Kind::other || (k == Kind::digit) != (before == Kind::digit) ||
                                     (k == Kind::upper && before == Kind::lower) ||
                                     // "LUpLeg": the U starts a word, a lower case letter being next
                                     (k == Kind::upper && before == Kind::upper && i + 1 < name.size() &&
                                      kind(name[i + 1]) == Kind::lower);
            if (word_starts) out.emplace_back();
            out.back().push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(name[i]))));
        }
        before = k;
    }
    return out;
}

struct Named {
    std::string word; // its words in one, without the side, numbers and what rigs put before every name
    BodySide side = BodySide::middle;
    std::string number;  // the digits right after "finger"
    bool helper = false; // a twist, an end, a control: never a part (a neck or spine joint may be one)
};

Named read_name(std::string_view name) {
    Named out;
    const std::vector<std::string> tokens = tokens_of(name);
    for (usize i = 0; i < tokens.size(); ++i) {
        const std::string& t = tokens[i];
        if (std::isdigit(static_cast<unsigned char>(t[0])) != 0) {
            if (i > 0 && tokens[i - 1] == "finger") out.number = t;
            continue;
        }
        // What a rig puts before every name.
        if (one_of(t, {"mixamorig", "def", "org", "bip", "biped", "valve", "cc", "character", "bn", "bone", "jnt", "joint", "j", "b", "c", "center", "centre"}) ||
            (t == "base" && i > 0 && tokens[i - 1] == "cc")) {
            continue;
        }
        if (one_of(t, {"l", "left"})) {
            out.side = BodySide::left;
            continue;
        }
        if (one_of(t, {"r", "right"})) {
            out.side = BodySide::right;
            continue;
        }
        if (one_of(t, {"twist", "roll", "share", "ik", "pole", "target", "ctrl", "control", "end", "nub", "tip", "site", "weapon",
                       "prop", "attach", "socket", "helper", "corrective", "bulge", "mch", "sec", "vb", "dummy", "effector", "metacarpal",
                       "meta"})) {
            out.helper = true;
        }
        out.word += t;
    }
    // All in one case: "leftupleg".
    if (out.side == BodySide::middle) {
        for (const auto& [word, side] : {std::pair{std::string_view("left"), BodySide::left}, {std::string_view("right"), BodySide::right}}) {
            if (out.word.size() > word.size() && out.word.starts_with(word)) {
                out.word.erase(0, word.size());
                out.side = side;
                break;
            }
        }
    }
    return out;
}

BodyRole finger_of(std::string_view word) {
    if (word.find("toe") != std::string_view::npos) return BodyRole::none;
    const auto has = [word](std::string_view part) { return word.find(part) != std::string_view::npos; };
    if (has("thumb")) return BodyRole::thumb;
    if (has("index") || has("pointer")) return BodyRole::index;
    if (has("middle") || word == "mid" || word == "fingermid" || word == "midfinger") return BodyRole::middle;
    if (word.starts_with("ring") || word.ends_with("ring")) return BodyRole::ring;
    if (has("pinky") || has("pinkie") || has("little")) return BodyRole::pinky;
    return BodyRole::none;
}

// A limb's joint by its word. "shoulder" and "leg" mean one thing or another by what else the limb
// has (body_parts sees to it).
BodyRole limb_of(std::string_view word) {
    if (one_of(word, {"clavicle", "clav", "collar", "collarbone", "shoulder", "scapula"})) return BodyRole::clavicle;
    if (one_of(word, {"upperarm", "uparm", "arm", "armupper", "shldr", "shldrbend", "bicep"})) return BodyRole::upper_arm;
    if (one_of(word, {"forearm", "lowerarm", "lowarm", "armlower", "elbow", "forearmbend"})) return BodyRole::forearm;
    if (one_of(word, {"hand", "wrist", "palm", "fist"})) return BodyRole::hand;
    if (one_of(word, {"thigh", "upleg", "upperleg", "legupper", "thighbend", "hip"})) return BodyRole::thigh;
    if (one_of(word, {"calf", "shin", "lowerleg", "lowleg", "leglower", "knee", "leg"})) return BodyRole::calf;
    if (one_of(word, {"foot", "ankle"})) return BodyRole::foot;
    if (one_of(word, {"toe", "toes", "toebase", "ball"})) return BodyRole::toes;
    return BodyRole::none;
}

} // namespace

std::string body_part_name(const BodyPart& part) {
    constexpr std::array<std::string_view, 18> k_names = {
        "none",  "hips", "spine", "neck", "head",         "clavicle",     "upper arm",     "forearm",     "hand",
        "thigh", "calf", "foot",  "toes", "thumb",        "index finger", "middle finger", "ring finger", "little finger"};
    std::string out = part.side == BodySide::left ? "left " : part.side == BodySide::right ? "right " : "";
    out += k_names[std::min(static_cast<usize>(part.role), k_names.size() - 1)];
    if (part.role == BodyRole::spine || part.role == BodyRole::neck || part.role >= BodyRole::thumb) out += " " + std::to_string(part.step + 1);
    return out;
}

u32 find_part(std::span<const BodyPart> parts, const BodyPart& part) {
    for (usize j = 0; j < parts.size(); ++j) {
        if (parts[j] == part) return static_cast<u32>(j);
    }
    return k_no_joint;
}

std::vector<BodyPart> body_parts(const Skeleton& skeleton) {
    const usize n = std::min(skeleton.size(), skeleton.names.size());
    std::vector<BodyPart> parts(skeleton.size());
    std::vector<Named> named(n);
    for (usize j = 0; j < n; ++j) named[j] = read_name(skeleton.names[j]);
    const auto under = [&](u32 j, u32 above) { // `j` hangs somewhere below `above`
        for (i32 p = skeleton.parents[j]; p >= 0; p = skeleton.parents[static_cast<usize>(p)]) {
            if (static_cast<u32>(p) == above) return true;
        }
        return false;
    };

    // The limbs: the first (shallowest: parents come first) joint of each name on each side.
    for (usize j = 0; j < n; ++j) {
        if (named[j].helper || named[j].side == BodySide::middle) continue;
        const BodyPart part{limb_of(named[j].word), named[j].side, 0};
        if (part.role != BodyRole::none && find_part(parts, part) == k_no_joint) parts[j] = part;
    }
    for (const BodySide side : {BodySide::left, BodySide::right}) {
        // No upper arm: it is the "shoulder", under a "clavicle" if there is one. No thigh: it is
        // the "leg" a "knee" is under.
        const auto renamed = [&](BodyRole had, u32 first) { // another name of `had`'s, below it
            for (usize j = first + 1; j < n; ++j) {
                if (!named[j].helper && named[j].side == side && limb_of(named[j].word) == had && named[j].word != named[first].word &&
                    under(static_cast<u32>(j), first)) {
                    return static_cast<u32>(j);
                }
            }
            return k_no_joint;
        };
        const u32 clavicle = find_part(parts, {BodyRole::clavicle, side, 0});
        if (clavicle != k_no_joint && find_part(parts, {BodyRole::upper_arm, side, 0}) == k_no_joint) {
            const u32 below = renamed(BodyRole::clavicle, clavicle);
            parts[below != k_no_joint ? below : clavicle] = {BodyRole::upper_arm, side, 0};
        }
        const u32 calf = find_part(parts, {BodyRole::calf, side, 0});
        if (calf != k_no_joint && find_part(parts, {BodyRole::thigh, side, 0}) == k_no_joint) {
            if (const u32 below = renamed(BodyRole::calf, calf); below != k_no_joint) {
                parts[calf].role = BodyRole::thigh;
                parts[below] = {BodyRole::calf, side, 0};
            }
        }
        // The fingers: under the hand, each from the hand out.
        const u32 hand = find_part(parts, {BodyRole::hand, side, 0});
        std::array<u8, 5> steps{};
        // (3ds Max's Biped numbers them: "Finger0" the thumb, "Finger01" its next joint, "Finger1" the first finger.)
        const bool numbered = hand != k_no_joint && std::any_of(named.begin(), named.end(), [side](const Named& k) {
            return k.side == side && k.word == "finger" && k.number == "0";
        });
        for (usize j = 0; j < n && hand != k_no_joint; ++j) {
            if (named[j].helper || named[j].side != side || !under(static_cast<u32>(j), hand)) continue;
            BodyRole finger = finger_of(named[j].word);
            if (numbered && named[j].word == "finger" && !named[j].number.empty() && named[j].number[0] <= '4') {
                finger = static_cast<BodyRole>(static_cast<int>(BodyRole::thumb) + (named[j].number[0] - '0'));
            }
            if (finger == BodyRole::none) continue;
            u8& step = steps[static_cast<usize>(finger) - static_cast<usize>(BodyRole::thumb)];
            if (step < 3) parts[j] = {finger, side, step++};
        }
    }

    // The hips: the first joint so named, or where the legs meet.
    const u32 left = find_part(parts, {BodyRole::thigh, BodySide::left, 0});
    const u32 right = find_part(parts, {BodyRole::thigh, BodySide::right, 0});
    u32 hips = k_no_joint;
    for (usize j = 0; j < n && hips == k_no_joint; ++j) {
        if (!named[j].helper && named[j].side == BodySide::middle && one_of(named[j].word, {"hips", "hip", "pelvis"})) hips = static_cast<u32>(j);
    }
    if (hips == k_no_joint && left != k_no_joint && right != k_no_joint) {
        for (i32 p = skeleton.parents[left]; p >= 0; p = skeleton.parents[static_cast<usize>(p)]) {
            if (under(right, static_cast<u32>(p))) {
                hips = static_cast<u32>(p);
                break;
            }
        }
    }
    if (hips == k_no_joint) return parts;
    parts[hips] = {BodyRole::hips, BodySide::middle, 0};

    // The spine and neck: what lies between the hips and the head. (A rig of Blender's Rigify names
    // them all "spine": the last is its head, the two before it its neck.)
    u32 head = k_no_joint;
    for (usize j = 0; j < n && head == k_no_joint; ++j) {
        if (!named[j].helper && named[j].side == BodySide::middle && named[j].word == "head") head = static_cast<u32>(j);
    }
    bool rigify = false;
    if (head == k_no_joint) {
        u32 deepest = k_no_joint;
        usize count = 0;
        for (usize j = 0; j < n; ++j) {
            if (named[j].word != "spine" || named[j].helper || !under(static_cast<u32>(j), hips)) continue;
            deepest = static_cast<u32>(j);
            ++count;
        }
        if (count >= 6) {
            head = deepest;
            rigify = true;
        }
    }
    std::vector<u32> chain; // from the head down
    if (head != k_no_joint) {
        parts[head] = {BodyRole::head, BodySide::middle, 0};
        for (i32 p = skeleton.parents[head]; p >= 0 && static_cast<u32>(p) != hips; p = skeleton.parents[static_cast<usize>(p)]) {
            chain.push_back(static_cast<u32>(p));
        }
        // (A head not under the hips: a spine beside them, under the same root. Only what is named so then.)
        if (!under(head, hips)) std::erase_if(chain, [&](u32 j) { return !named[j].word.starts_with("spine") && !named[j].word.starts_with("neck") && !named[j].word.starts_with("chest") && !named[j].word.starts_with("torso"); });
    }
    std::reverse(chain.begin(), chain.end());
    u8 spines = 0;
    u8 necks = 0;
    for (usize i = 0; i < chain.size() && i < 64; ++i) {
        const bool neck = necks > 0 || named[chain[i]].word.starts_with("neck") || (rigify && i + 2 >= chain.size());
        parts[chain[i]] = neck ? BodyPart{BodyRole::neck, BodySide::middle, necks++} : BodyPart{BodyRole::spine, BodySide::middle, spines++};
    }
    return parts;
}

} // namespace giant::anim
