#include "link_clips.h"

#include "animation_state.h"
#include "mesh_library.h"
#include "walker_state.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

// The link a crossing is over (its place in the list when taken, if it is still that one; else
// the one with those ends), or null: taken out since.
const world::NavLink* link_of(const world::Scene& scene, const WalkerState::Walker::Crossing& c) {
    const auto same = [&](const world::NavLink& l) { return l.from == c.link_from && l.to == c.link_to; };
    if (c.link < scene.nav_links.size() && same(scene.nav_links[c.link])) return &scene.nav_links[c.link];
    const auto at = std::find_if(scene.nav_links.begin(), scene.nav_links.end(), same);
    return at != scene.nav_links.end() ? &*at : nullptr;
}

} // namespace

LinkClips::LinkClips() { m_held.reserve(64); }

LinkClips::Fit LinkClips::fit(float duration, double seconds, double done, bool loop) {
    Fit f;
    if (!(duration > 0.0f) || !(seconds > 0.0)) return f; // (a still pose: held)
    const double left = std::clamp(done / seconds, 0.0, 1.0);
    const double times = loop ? std::max(1.0, std::round(seconds / static_cast<double>(duration))) : 1.0;
    f.speed = std::clamp(static_cast<float>(times * static_cast<double>(duration) / seconds), k_min_speed, k_max_speed);
    f.start = loop ? 0.0f : static_cast<float>(left * static_cast<double>(duration));
    return f;
}

void LinkClips::update(const world::Scene& scene, const MeshLibrary& meshes, const WalkerState& walkers, AnimationState& animation) {
    m_stats.crossing = 0;
    for (Held& h : m_held) h.seen = false;
    for (const auto& [id, w] : walkers.walkers()) {
        if (!w.crossing) continue;
        ++m_stats.crossing;
        const WalkerState::Walker::Crossing& c = *w.crossing;
        auto at = std::find_if(m_held.begin(), m_held.end(), [id = id](const Held& h) { return h.id == id; });
        if (at != m_held.end() && (at->from != c.from || at->to != c.to)) { // (straight onto another link)
            if (at->playing) {
                const AnimationState::Animated* was = animation.find(id);
                if (was != nullptr && was->by_command && was->player.main().clip == at->clip) animation.restart_saved(scene, id);
                ++m_stats.ended;
            }
            *at = Held{.id = id, .from = c.from, .to = c.to};
        }
        if (at == m_held.end()) {
            m_held.push_back(Held{.id = id, .from = c.from, .to = c.to});
            at = m_held.end() - 1;
        }
        at->seen = true;
        if (at->playing || at->none) continue;
        // (Only one animated now, showing its own animation: a command's play is left alone.)
        const AnimationState::Animated* a = animation.find(id);
        if (a == nullptr || a->by_command || a->skinned == nullptr || animation.holds_pose(id)) continue;
        const world::NavLink* link = link_of(scene, c);
        const std::string_view automatic = world::to_string(c.kind);
        const std::string_view name = link != nullptr && !link->clip.empty() ? std::string_view(link->clip) : automatic;
        const u32 clip = a->skinned->find_clip(name);
        if (clip == anim::k_no_clip) {
            at->none = true;
            continue;
        }
        const bool loop = c.kind == world::NavLinkKind::climb;
        const Fit f = fit(a->skinned->clips[clip].duration, c.seconds, c.done, loop);
        if (!animation.play(scene, meshes, id, a->skinned->clips[clip].name, k_fade, loop, f.speed, f.start).empty()) continue;
        at->clip = clip;
        at->playing = true;
        ++m_stats.begun;
    }
    // Those over: their own animation again.
    u32 playing = 0;
    for (usize i = 0; i < m_held.size();) {
        Held& h = m_held[i];
        if (h.seen) {
            // (Its clip taken from it: a command played another, its saved animation was set, its
            // entity hidden or made again. Not ours now: what shows is left as it is.)
            if (h.playing) {
                const AnimationState::Animated* a = animation.find(h.id);
                if (a == nullptr || !a->by_command || a->player.main().clip != h.clip) {
                    h.playing = false;
                    ++m_stats.ended;
                }
            }
            playing += h.playing ? 1 : 0;
            ++i;
            continue;
        }
        if (h.playing) {
            // (Unless a command played another clip since the last look: that one stays.)
            const AnimationState::Animated* a = animation.find(h.id);
            if (a != nullptr && a->by_command && a->player.main().clip == h.clip) animation.restart_saved(scene, h.id);
            ++m_stats.ended;
        }
        h = m_held.back();
        m_held.pop_back();
    }
    m_stats.playing = playing;
}

std::string LinkClips::playing(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id) const {
    const auto at = std::find_if(m_held.begin(), m_held.end(), [id](const Held& h) { return h.id == id; });
    if (at == m_held.end() || !at->playing) return "";
    const std::shared_ptr<const MeshLibrary::Skinned> skinned = AnimationState::skinned_of(scene, meshes, id);
    return skinned != nullptr && at->clip < skinned->clips.size() ? skinned->clips[at->clip].name : "";
}

} // namespace giant::editor
