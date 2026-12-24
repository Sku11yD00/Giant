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

// Whether the entity still shows the clip a crossing began on it (not another a command played
// since, its saved animation set again, or animated no more).
bool LinkClips::ours(const AnimationState& animation, const Held& h) {
    const AnimationState::Animated* a = animation.find(h.id);
    return a != nullptr && a->by_command && a->player.main().clip == h.clip;
}

LinkClips::LinkClips() { m_held.reserve(64); }

LinkClips::Fit LinkClips::fit(float duration, double seconds, double done, bool loop, float tempo) {
    Fit f;
    if (!(duration > 0.0f) || !(seconds > 0.0) || !(tempo > 0.0f)) return f; // (a still pose: held)
    const double length = static_cast<double>(duration);
    const double gone = std::isfinite(done) ? std::clamp(done, 0.0, seconds) : 0.0;
    // Once: ending with the crossing, from as far in as the crossing is. Round: from its start, a
    // whole number of times over what is left of the crossing (begun part way too it ends whole).
    const double left = loop ? std::max(seconds - gone, 1e-3) : seconds;
    const double times = loop ? std::max(1.0, std::round(left / length)) : 1.0;
    // (The animation plays one grown at its tempo: the clip's own speed is over that.)
    f.speed = std::clamp(static_cast<float>(times * length / left / static_cast<double>(tempo)), k_min_speed, k_max_speed);
    f.start = loop ? 0.0f : static_cast<float>(gone / seconds * length);
    return f;
}

void LinkClips::update(const world::Scene& scene, const MeshLibrary& meshes, const WalkerState& walkers, AnimationState& animation) {
    m_stats.crossing = 0;
    for (Held& h : m_held) h.seen = false;
    u32 begun = 0;
    for (const auto& [id, w] : walkers.walkers()) {
        if (!w.crossing) continue;
        ++m_stats.crossing;
        const WalkerState::Walker::Crossing& c = *w.crossing;
        const world::EntityId entity = id;
        auto at = std::find_if(m_held.begin(), m_held.end(), [entity](const Held& h) { return h.id == entity; });
        if (at != m_held.end() && (at->from != c.from || at->to != c.to)) { // (straight onto another link)
            if (at->playing) {
                if (ours(animation, *at)) animation.end_play(scene, id);
                ++m_stats.ended;
            }
            *at = Held{.id = id, .from = c.from, .to = c.to};
        }
        if (at == m_held.end()) {
            m_held.push_back(Held{.id = id, .from = c.from, .to = c.to});
            at = m_held.end() - 1;
        }
        at->seen = true;
        if (at->playing || at->none || begun >= k_begun_a_frame) continue;
        // (Only one animated now, showing its own animation: a command's play is left alone.)
        const AnimationState::Animated* a = animation.find(id);
        if (a == nullptr || a->by_command || a->skinned == nullptr || animation.holds_pose(id)) continue;
        const world::NavLink* link = link_of(scene, c);
        const bool named = link != nullptr && !link->clip.empty();
        const std::string_view name = named ? std::string_view(link->clip) : std::string_view(world::to_string(c.kind));
        const u32 clip = a->skinned->find_clip(name);
        if (clip == anim::k_no_clip) {
            at->none = true;
            continue;
        }
        // (A link's own clip goes round on a ladder, whichever way it is taken; the kind's own
        // goes round when this crossing is a climb: a ledge dropped off one way is climbed the other.)
        const bool loop = (named ? link->kind : c.kind) == world::NavLinkKind::climb;
        const Fit f = fit(a->skinned->clips[clip].duration, c.seconds, c.done, loop, animation.tempo(id));
        ++begun; // (each play poses at once: a crowd leaping together begins over a few frames)
        if (!animation.play(scene, meshes, id, a->skinned->clips[clip].name, k_fade, loop, f.speed, f.start).empty()) continue;
        // (The clip as the play found it: the file may have been read again since the last update.)
        const AnimationState::Animated* now = animation.find(id);
        at->clip = now != nullptr ? now->player.main().clip : clip;
        at->playing = true;
        ++m_stats.begun;
    }
    // Those over: their own animation again.
    u32 playing = 0;
    for (usize i = 0; i < m_held.size();) {
        Held& h = m_held[i];
        if (h.seen) {
            if (h.playing && !ours(animation, h)) {
                // Its clip taken from it. Animated no more (hidden, its file read again): begun
                // again if it comes back while still over. Another clip by command, or its saved
                // animation set: what was asked for stays for the rest of this crossing.
                h.playing = false;
                h.none = animation.find(h.id) != nullptr;
                ++m_stats.ended;
            }
            playing += h.playing ? 1u : 0u;
            ++i;
            continue;
        }
        if (h.playing) {
            // (Unless a command played another clip since the last look: that one stays.)
            if (ours(animation, h)) animation.end_play(scene, h.id);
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
