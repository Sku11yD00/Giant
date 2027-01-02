#include "audio_state.h"

#include "editor_commands.h"
#include "physics_state.h"

#include "giant/audio/sounds.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/core/text_files.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace giant::editor {

namespace {

constexpr u32 k_march_steps = 1536;
constexpr double k_lift = 0.05; // a terrain sample this far under the ray still counts as under it

DVec3 along(const DVec3& from, const Vec3& d, double t) { return from + DVec3{d.x, d.y, d.z} * t; }

// Drop-in lip sync (AudioState::load). The lip cache's files are named "<path hash>-<file hash>.lipsync":
// the sound file's whole path (UTF-8), then its bytes (and k_lip_cache_version, so a bake that
// changes makes the old ones stale). A file edited is baked again, and its older entries go.
constexpr u64 k_fnv_basis = 1469598103934665603ull;
constexpr u64 k_fnv_prime = 1099511628211ull;
constexpr u64 k_lip_cache_version = 2;
constexpr std::uintmax_t k_most_wav_bytes = 256u * 1024u * 1024u; // (120 s of 8-channel float at 96 kHz is under 370 MB: such a sound is not baked)
constexpr auto k_stale_temp = std::chrono::hours(1); // a temp file this old was left by an editor that stopped mid-write
constexpr std::uintmax_t k_most_lipsync_bytes = 16u * 1024u * 1024u; // 600 s of lip sync is under 9 MB

u64 hash_bytes(u64 h, std::string_view bytes) {
    for (const char c : bytes) h = (h ^ static_cast<u8>(c)) * k_fnv_prime;
    return h;
}

u64 hash_u64(u64 h, u64 v) {
    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (i * 8)) & 0xFF)) * k_fnv_prime;
    return h;
}

std::string hex(u64 v) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
    return text;
}

// A .lipsync file's lip sync (null: none there, too large, or not one; `warn`: say why when it is there).
std::shared_ptr<const audio::LipSync> read_lipsync(const std::filesystem::path& path, bool warn) {
    std::error_code size_error;
    const auto bytes = std::filesystem::file_size(path, size_error);
    if (size_error) return nullptr;
    if (bytes > k_most_lipsync_bytes) {
        if (warn) log_warning("audio", path_to_utf8(path) + ": over 16 MB, not read (600 s of lip sync is under 9 MB)");
        return nullptr;
    }
    const std::optional<std::string> text = read_text_file(path, k_most_lipsync_bytes);
    if (!text) return nullptr;
    std::string error;
    auto sync = audio::load_lipsync(*text, error);
    if (!sync) {
        if (warn) log_warning("audio", path_to_utf8(path) + ": " + error);
        return nullptr;
    }
    return std::make_shared<const audio::LipSync>(std::move(*sync));
}

// What a lip sync bake found for a sound file (a worker's whole work): from the cache when it
// holds the file as it is now, else baked and kept there (when there is a cache).
struct LipFound {
    std::shared_ptr<const audio::LipSync> sync;
    bool cached = false;
};
LipFound find_or_bake_lips(const std::string& sound_path, const std::filesystem::path& cache, const std::atomic<bool>& stopping) {
    // The file's bytes: the cache key is made from them (a size and time written can match an
    // edited take), and the bake decodes them (the file read once here).
    std::vector<u8> bytes;
    {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path_from_utf8(sound_path), ec);
        if (ec) return {};
        if (size > k_most_wav_bytes) {
            log_warning("audio", "lip sync not worked out: over 256 MB (" + std::to_string(size / (1024u * 1024u)) + " MB)");
            return {};
        }
        std::ifstream in(path_from_utf8(sound_path), std::ios::binary);
        if (!in) return {};
        bytes.resize(static_cast<usize>(size));
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        bytes.resize(static_cast<usize>(in.gcount()));
    }
    if (stopping.load(std::memory_order_relaxed)) return {};
    // The cache's file for the sound as it is now (none when its path cannot be made whole).
    std::filesystem::path cached;
    std::string prefix;
    if (!cache.empty()) {
        std::error_code ec;
        std::filesystem::path whole = std::filesystem::weakly_canonical(path_from_utf8(sound_path), ec);
        if (ec || whole.empty()) {
            ec.clear();
            whole = std::filesystem::absolute(path_from_utf8(sound_path), ec);
        }
        if (!ec) {
            // (UTF-8: a path the ANSI code page cannot hold does not throw on Windows.)
            const std::u8string text = whole.generic_u8string();
            prefix = hex(hash_bytes(k_fnv_basis, std::string_view(reinterpret_cast<const char*>(text.data()), text.size()))) + "-";
            const u64 version = hash_u64(hash_bytes(k_fnv_basis, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())),
                                         k_lip_cache_version);
            cached = cache / (prefix + hex(version) + ".lipsync");
        }
    }
    if (!cached.empty()) {
        if (auto sync = read_lipsync(cached, false)) return {std::move(sync), true};
    }
    if (stopping.load(std::memory_order_relaxed)) return {};
    const std::optional<audio::Sound> sound = audio::decode_wav(bytes);
    bytes = {};
    if (!sound || sound->samples.empty() || sound->seconds() > AudioState::k_auto_lips_seconds) return {};
    if (stopping.load(std::memory_order_relaxed)) return {};
    auto sync = std::make_shared<const audio::LipSync>(audio::bake_lipsync(*sound));
    if (!cached.empty() && !stopping.load(std::memory_order_relaxed)) {
        // Written beside under a name no other thread or editor uses, then renamed: a reader
        // never sees half a file.
        const std::string text = audio::save_lipsync(*sync);
        std::error_code ec;
        std::filesystem::create_directories(cache, ec);
        const u64 unique = hash_u64(hash_u64(k_fnv_basis, std::hash<std::thread::id>{}(std::this_thread::get_id())),
                                    static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::path temp = cached;
        temp += "." + hex(unique) + ".tmp";
        bool written = false;
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            written = static_cast<bool>(out);
        }
        if (written) std::filesystem::rename(temp, cached, ec);
        if (!written || ec) {
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
        } else {
            // The same sound file's older entries (since edited) go, and any temp file an
            // editor that stopped mid-write left (an hour old: not one being written now).
            const std::u8string name = cached.filename().u8string();
            std::u8string start; // (hex: ASCII)
            for (const char c : prefix) start.push_back(static_cast<char8_t>(c));
            const auto now = std::filesystem::file_time_type::clock::now();
            std::filesystem::directory_iterator it(cache, ec), end;
            for (; !ec && it != end; it.increment(ec)) {
                const std::u8string other = it->path().filename().u8string(); // (any name another tool left there: no throw)
                std::error_code ignored;
                if (other.size() == name.size() && other.starts_with(start) && other.ends_with(u8".lipsync") && other != name) {
                    std::filesystem::remove(it->path(), ignored);
                } else if (other.ends_with(u8".tmp")) {
                    const auto when = std::filesystem::last_write_time(it->path(), ignored);
                    if (!ignored && now - when > k_stale_temp) std::filesystem::remove(it->path(), ignored);
                }
            }
        }
    }
    return {std::move(sync), false};
}

// Ground steeper is harder (bare rock on a cliff, soil on the flat).
float slope_hardness(float base, const Vec3& normal) {
    const float steep = std::clamp(1.0f - std::fabs(normal.y), 0.0f, 1.0f);
    return std::clamp(base + 0.7f * steep, 0.0f, 0.85f);
}

Vec3 terrain_normal(const world::Terrain& terrain, double x, double z) {
    const double e = std::max(terrain.spacing(), 0.25);
    // A slope from the sides there are (one-sided at the terrain's edge; flat with neither).
    const auto slope = [&](double ax, double az, double bx, double bz) {
        const std::optional<double> a = terrain.height_at(ax, az), b = terrain.height_at(bx, bz);
        const std::optional<double> c = terrain.height_at(x, z);
        if (a && b) return (*b - *a) / (2.0 * e);
        if (b && c) return (*b - *c) / e;
        if (a && c) return (*c - *a) / e;
        return 0.0;
    };
    const double dx = slope(x - e, z, x + e, z), dz = slope(x, z - e, x, z + e);
    DVec3 n{-dx, 1.0, -dz};
    n = n / std::sqrt(dot(n, n));
    return {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)};
}

audio::RayHit ground_hit(const world::Terrain& terrain, const DVec3& from, const Vec3& direction, double t) {
    const DVec3 p = along(from, direction, t);
    audio::RayHit hit;
    hit.hit = true;
    hit.distance = t;
    hit.normal = terrain_normal(terrain, p.x, p.z);
    if (dot(hit.normal, direction) > 0.0f && t > 0.0) hit.normal = -hit.normal;
    hit.hardness = slope_hardness(hardness_of(world::Surface::dirt), hit.normal);
    return hit;
}

} // namespace

void hear_rush(WaterHeard& heard, const DVec3& listener, const DVec3& at, float loud) {
    if (!(loud > 0.0f) || !std::isfinite(loud)) {
        return;
    }
    const DVec3 d = at - listener;
    const double far = std::sqrt(dot(d, d));
    if (!std::isfinite(far)) {
        return;
    }
    const double c = static_cast<double>(loud) / std::max(far, 2.0);
    // The rivers heard so far as one sum again (as WaterHearing::update makes it), and this with them.
    const double before = static_cast<double>(heard.river);
    const double along = before * (1.0 - static_cast<double>(heard.river_spread));
    DVec3 toward{heard.river_dir.x * along, 0.0, heard.river_dir.z * along};
    const DVec3 flat{d.x, 0.0, d.z};
    const double across = std::sqrt(dot(flat, flat));
    if (across > 1e-6) {
        toward = toward + flat / across * c;
    }
    const double total = before + c;
    const double len = std::sqrt(dot(toward, toward));
    heard.river = static_cast<float>(std::clamp(total, 0.0, 1.5));
    if (len > 1e-9) {
        heard.river_dir = {static_cast<float>(toward.x / len), 0.0f, static_cast<float>(toward.z / len)};
    }
    heard.river_spread = total > 1e-9 ? static_cast<float>(std::clamp(1.0 - len / total, 0.0, 1.0)) : 1.0f;
}

WaterHeard WaterHearing::update(const WaterLookup& water, const GroundLookup& ground, const DVec3& listener, float wind,
                                const std::function<bool(double level)>& reached, u32 ways, float ice, float sea_ice) {
    WaterHeard out;
    if (!water || !std::isfinite(listener.x) || !std::isfinite(listener.y) || !std::isfinite(listener.z)) return out;
    constexpr std::array<double, k_water_steps + 1> k_steps{0.0,  1.0,  2.0,  3.0,  4.5,  6.5,  9.0,
                                                            12.0, 16.0, 20.0, 25.0, 31.0, 39.0, k_water_heard_reach};
    const float surf = std::isfinite(wind) ? std::clamp(wind / 8.0f, 0.15f, 1.0f) : 0.15f;
    struct Sample {
        bool wet = false;
        std::optional<world::WaterHere> here;
    };
    const auto sample = [&](double x, double z) {
        Sample s;
        s.here = water(x, z);
        if (!s.here || s.here->water == nullptr) return s;
        const std::optional<double> g = ground ? ground(x, z) : std::nullopt;
        s.wet = !g || *g < static_cast<double>(s.here->level); // (an island in a lake: dry)
        return s;
    };
    // The waves' strength: a lake's lap with the wind and its waves; the sea's more.
    const auto lap = [&](const world::Water& w) {
        const float waves = std::isfinite(w.waves) ? std::clamp(w.waves, 0.0f, 4.0f) : 1.0f;
        // (What is frozen over laps on no shore.)
        const bool sea = w.kind == world::WaterKind::sea;
        const float frozen = sea ? sea_ice : ice;
        const double open = 1.0 - static_cast<double>(std::isfinite(frozen) ? std::clamp(frozen, 0.0f, 1.0f) : 0.0f);
        return open * (sea ? 0.5 + 1.0 * static_cast<double>(surf * waves) : 0.25 + 0.75 * static_cast<double>(surf * waves));
    };
    const auto running = [](const world::WaterHere& h) {
        const double speed = std::hypot(static_cast<double>(h.flow_x), static_cast<double>(h.flow_z));
        return std::pow(std::min(std::isfinite(speed) ? speed : 0.0, 10.0) / 2.0, 1.5);
    };
    const Sample here = sample(listener.x, listener.z);
    // (Under its surface: the water reaches the listener there, not in a room under it.)
    bool reaches_here = true;
    if (here.wet) {
        const double level = here.here->level;
        if (listener.y < level && reached) reaches_here = reached(level);
        if (listener.y < level - 0.05 && reaches_here) {
            out.under = true;
            out.depth = static_cast<float>(level - listener.y);
        }
    }
    // A few ways looked along again; moved far since the last call (a jump: another world, a game loaded,
    // a teleport): every way, so nothing found from where it was is heard.
    const DVec3 moved = listener - m_last;
    if (!m_looked || dot(moved, moved) > k_water_jump * k_water_jump) ways = k_water_ways;
    m_looked = true;
    m_last = listener;
    for (u32 n = 0; n < std::min(ways, k_water_ways); ++n) {
        const u32 way = m_next;
        m_next = (m_next + 1) % k_water_ways;
        Way& w = m_ways[way];
        w = Way{};
        const double angle = 2.0 * 3.14159265358979323846 * static_cast<double>(way) / k_water_ways;
        const double dx = std::cos(angle), dz = std::sin(angle);
        Sample last = here;
        for (usize k = 1; k < k_steps.size(); ++k) {
            const double r = k_steps[k];
            const double x = listener.x + dx * r, z = listener.z + dz * r;
            const Sample now = sample(x, z);
            // A river, by its speed (the nearest stretch this way).
            if (!w.river.there && now.wet && now.here->water->kind == world::WaterKind::river) {
                w.river = {true, {x, now.here->level, z}, running(*now.here)};
            }
            // A shore: water meets land between the last step and this one (a lake's or the sea's;
            // a river's bank is looked past, to a lake or the sea beyond it).
            if (now.wet != last.wet) {
                const Sample& wet = now.wet ? now : last;
                const world::Water& body = *wet.here->water;
                if (body.kind != world::WaterKind::river) {
                    const double mid = 0.5 * (k_steps[k - 1] + r);
                    Found& f = body.kind == world::WaterKind::sea ? w.sea : w.shore;
                    f = {true, {listener.x + dx * mid, wet.here->level, listener.z + dz * mid}, lap(body)};
                    break; // (the nearest shore this way)
                }
            }
            last = now;
        }
    }
    struct Sum {
        DVec3 toward{};
        double total = 0.0;
    };
    Sum shore, sea, river;
    // Each heard by 1 over the distance to it now (2 m at least, the height over it counted).
    const auto heard = [&](const Found& f, Sum& sum) {
        if (!f.there) return;
        const DVec3 d = f.at - listener;
        const double c = f.weight / std::max(std::sqrt(dot(d, d)), 2.0);
        // (Which way round, level: what is below on every side is all round, not from below.)
        const DVec3 flat{d.x, 0.0, d.z};
        const double across = std::sqrt(dot(flat, flat));
        if (across > 1e-6) sum.toward = sum.toward + flat / across * c;
        sum.total += c;
    };
    for (const Way& w : m_ways) {
        heard(w.shore, shore);
        heard(w.sea, sea);
        heard(w.river, river);
    }
    // On the water (swimming, afloat): it laps all round, close; a river runs round.
    if (here.wet && reaches_here && std::fabs(listener.y - static_cast<double>(here.here->level)) < 2.0) {
        const world::Water& body = *here.here->water;
        if (body.kind == world::WaterKind::river) river.total += 0.5 * running(*here.here);
        else (body.kind == world::WaterKind::sea ? sea : shore).total += 0.5 * lap(body);
    }
    const auto finish = [](const Sum& sum, float& loud, Vec3& dir, float& spread) {
        loud = static_cast<float>(std::clamp(sum.total, 0.0, 1.5));
        const double len = std::sqrt(dot(sum.toward, sum.toward));
        if (len > 1e-9) {
            dir = {static_cast<float>(sum.toward.x / len), static_cast<float>(sum.toward.y / len),
                   static_cast<float>(sum.toward.z / len)};
        }
        spread = sum.total > 1e-9 ? static_cast<float>(std::clamp(1.0 - len / sum.total, 0.0, 1.0)) : 1.0f;
    };
    finish(shore, out.shore, out.shore_dir, out.shore_spread);
    finish(sea, out.sea, out.sea_dir, out.sea_spread);
    finish(river, out.river, out.river_dir, out.river_spread);
    return out;
}

void AudioState::set_water(const WaterHeard& heard) {
    m_water_heard = heard;
    std::array<audio::Ambience, 4> slots{};
    const auto slot = [this, &slots](u32 index, const char* name, float gain, const Vec3& dir, float spread,
                                     float lowpass) {
        audio::Ambience& a = slots[index];
        const std::optional<audio::SoundId> id = find(name);
        a.sound = id ? *id : audio::k_no_sound;
        a.gain = gain;
        a.direction = dir;
        a.spread = spread;
        a.lowpass = lowpass;
    };
    // (The air dulls them as it does every sound.)
    const float air = 12000.0f / std::max(m_air, 1.0f);
    slot(0, "lapping", 0.6f * heard.shore, heard.shore_dir, heard.shore_spread, air);
    slot(1, "sea", 0.8f * heard.sea, heard.sea_dir, heard.sea_spread, std::min(air, 4000.0f));
    slot(2, "river", 0.7f * heard.river, heard.river_dir, heard.river_spread, air);
    slot(3, "underwater", heard.under ? 0.6f : 0.0f, {0, 0, 1}, 1.0f, 20000.0f);
    m_mixer.set_ambience(0, slots, heard.under ? k_under_muffle : 20000.0f); // (one lock for all of it)
}

void AudioState::send(audio::Play play) {
    if (m_room && m_room->weight > 0.0f) {
        float loudest = 0.0f;
        for (const audio::Tap& t : play.taps) loudest = std::max(loudest, t.gain);
        const float w = m_room->weight;
        play.reverb_send = play.reverb_send * (1.0f - w) + loudest * m_room->wet * w;
        play.reverb_seconds = play.reverb_seconds * (1.0f - w) + m_room->seconds * w;
    }
    m_last_sent = {play.reverb_send, play.reverb_seconds};
    m_mixer.play(std::move(play));
}

void AudioState::set_emitter_playing(const std::string& name, bool playing) {
    // (At most one an emitter there may be: past that, those of emitters gone since are let go first.)
    if (m_emitter_overrides.size() >= world::k_max_sound_emitters && !m_emitter_overrides.contains(name)) return;
    m_emitter_overrides[name] = playing;
}

void AudioState::keep_emitter_overrides(const world::Scene& scene) {
    std::erase_if(m_emitter_overrides, [&](const auto& o) {
        return std::none_of(scene.sound_emitters.begin(), scene.sound_emitters.end(),
                            [&](const world::SoundEmitter& e) { return e.name == o.first; });
    });
}

void AudioState::clear_emitter_overrides() { m_emitter_overrides.clear(); }

std::optional<bool> AudioState::emitter_playing_override(const std::string& name) const {
    const auto it = m_emitter_overrides.find(name);
    return it == m_emitter_overrides.end() ? std::nullopt : std::optional<bool>(it->second);
}

void AudioState::set_soundscape(const world::Scene& scene, const PhysicsState* physics, const DVec3& listener,
                                const EntityPlace& where) {
    // The room: the zone the listener is most in (ties: the smaller).
    const world::ReverbZone* best = nullptr;
    float best_weight = 0.0f;
    double best_volume = 0.0;
    for (const world::ReverbZone& z : scene.reverb_zones) {
        if (!z.enabled) continue;
        const float w = world::reverb_zone_weight(z, listener);
        if (w <= 0.0f) continue;
        const double volume = z.shape == world::ReverbShape::sphere
                                  ? 3.14159265358979323846 / 6.0 * static_cast<double>(z.size.x) * z.size.x * z.size.x // (x across)
                                  : static_cast<double>(z.size.x) * z.size.y * z.size.z;
        if (best == nullptr || w > best_weight || (w == best_weight && volume < best_volume)) {
            best = &z;
            best_weight = w;
            best_volume = volume;
        }
    }
    if (best == nullptr) {
        m_room.reset();
    } else {
        if (!m_room) m_room.emplace(Room{});
        if (m_room->zone != best->name) m_room->zone = best->name; // (kept: no allocation a frame)
        m_room->weight = best_weight;
        m_room->seconds = best->seconds;
        m_room->wet = best->wet;
    }
    // The tail's length: the room's once the listener is half way into it (plays blend toward it before: send).
    const float room_seconds = m_room && m_room->weight >= 0.5f ? m_room->seconds : 0.0f;
    if (room_seconds != m_room_sent) {
        m_room_sent = room_seconds;
        m_mixer.set_room(room_seconds); // (only when it changes: one lock fewer a frame)
    }

    // The emitters, each with what was found of it before (by name: another one added or taken away
    // leaves the others' slots and rays as they were).
    const std::vector<world::SoundEmitter>& emitters = scene.sound_emitters;
    bool same = m_emitters.size() == emitters.size();
    for (usize i = 0; same && i < emitters.size(); ++i) same = m_emitters[i].name == emitters[i].name;
    if (!same) {
        std::unordered_map<std::string_view, usize> was;
        was.reserve(m_emitters.size());
        for (usize i = 0; i < m_emitters.size(); ++i) was.emplace(m_emitters[i].name, i);
        std::vector<EmitterKept> now(emitters.size());
        for (usize i = 0; i < emitters.size(); ++i) {
            const auto it = was.find(emitters[i].name);
            if (it != was.end()) now[i] = m_emitters[it->second]; // (names are unique: each taken once)
            else now[i].name = emitters[i].name;
        }
        m_emitters = std::move(now);
    }
    m_candidates.clear();
    for (u32 i = 0; i < emitters.size(); ++i) {
        const world::SoundEmitter& e = emitters[i];
        EmitterKept& kept = m_emitters[i];
        bool playing = e.playing;
        if (!m_emitter_overrides.empty()) {
            if (const auto o = emitter_playing_override(e.name)) playing = *o;
        }
        std::optional<DVec3> at;
        if (playing && e.loudness > 0.0f) at = e.entity == 0 ? std::optional<DVec3>(e.position) : (where ? where(e.entity) : std::nullopt);
        double d = 0.0;
        float open = 0.0f;
        if (at) {
            if (e.entity != 0) *at += e.position;
            const DVec3 to = *at - listener;
            d = std::sqrt(dot(to, to));
            if (std::isfinite(d) && d <= static_cast<double>(e.reach)) {
                // Faded out over the last fifth of its reach.
                const double edge = 0.2 * static_cast<double>(e.reach);
                const float fade = static_cast<float>(std::clamp((static_cast<double>(e.reach) - d) / edge, 0.0, 1.0));
                open = e.loudness * audio::distance_gain(std::max(d, 1.0), 1.0, m_air) * fade;
            }
        }
        // Whether it may be heard goes by its level in the open (one behind a wall is still looked at again);
        // which are heard goes by its level as last found.
        // Its sound (none loaded by that name: it takes no slot; looked up again while missing).
        if (open > k_unheard && (kept.sound == audio::k_no_sound || kept.sound_name != e.sound)) {
            const std::optional<audio::SoundId> id = find(e.sound);
            kept.sound = id ? *id : audio::k_no_sound;
            if (kept.sound_name != e.sound) kept.sound_name = e.sound;
        }
        if (!(open > k_unheard) || kept.sound == audio::k_no_sound) {
            kept.looked = kept.occluded = false; // (out of hearing: found afresh when it comes back)
            continue;
        }
        const float level = kept.occluded && e.occlude ? open * e.through : open;
        m_candidates.push_back({i, kept.sound, level, open, d, *at});
    }
    // The loudest k_emitter_slots (m_top; m_candidates stays in the scene's order), each keeping the slot it had.
    const auto louder = [](const Candidate& a, const Candidate& b) { return a.level != b.level ? a.level > b.level : a.index < b.index; };
    m_top.clear();
    for (const Candidate& c : m_candidates) {
        if (m_top.size() == k_emitter_slots && !louder(c, m_top.back())) continue;
        if (m_top.size() == k_emitter_slots) m_top.pop_back();
        m_top.insert(std::upper_bound(m_top.begin(), m_top.end(), c, louder), c);
    }
    const usize heard = m_top.size();
    for (const Candidate& c : m_top) m_emitters[c.index].top = true;
    // Rays: those heard first (what they are muffled by is heard now), then the others: those never looked at
    // first (one come into hearing is known soon), then in turn from where the last frame stopped. Bodies of
    // the emitter's own entity are let through (a radio is not muffled by its own case).
    u64 own = 0;
    const audio::RayCast cast = m_candidates.empty() ? audio::RayCast{} : ray_cast(scene, physics, &own);
    const auto look = [&](const Candidate& c) {
        const world::SoundEmitter& e = emitters[c.index];
        EmitterKept& kept = m_emitters[c.index];
        kept.looked = true;
        kept.occluded = false;
        if (!e.occlude) return;
        const double short_of = std::max(static_cast<double>(e.size), 0.5);
        if (c.distance <= short_of) return;
        const DVec3 to = c.at - listener;
        const Vec3 dir{static_cast<float>(to.x / c.distance), static_cast<float>(to.y / c.distance),
                       static_cast<float>(to.z / c.distance)};
        ++m_emitter_casts;
        own = e.entity;
        kept.occluded = cast(listener, dir, c.distance - short_of).hit;
    };
    u32 casts = 0;
    for (const Candidate& c : m_top) {
        look(c);
        ++casts;
    }
    if (m_candidates.size() > heard && casts < k_emitter_casts) {
        for (const Candidate& c : m_candidates) {
            if (casts == k_emitter_casts) break;
            if (!m_emitters[c.index].top && !m_emitters[c.index].looked) {
                look(c);
                ++casts;
            }
        }
        const auto from = std::lower_bound(m_candidates.begin(), m_candidates.end(), m_cast_cursor,
                                           [](const Candidate& c, u32 index) { return c.index < index; });
        const usize start = static_cast<usize>(from - m_candidates.begin());
        for (usize n = 0; n < m_candidates.size() && casts < k_emitter_casts; ++n) {
            const Candidate& c = m_candidates[(start + n) % m_candidates.size()];
            if (m_emitters[c.index].top) continue;
            look(c);
            ++casts;
            m_cast_cursor = c.index + 1;
        }
    }
    // Slots: kept by those still heard, then the free ones given to the rest.
    std::array<bool, k_emitter_slots> taken{};
    for (EmitterKept& kept : m_emitters) {
        if (kept.slot == 0) continue;
        if (kept.top) taken[kept.slot - 1] = true;
        else kept.slot = 0;
    }
    for (const Candidate& c : m_top) {
        EmitterKept& kept = m_emitters[c.index];
        if (kept.slot != 0) continue;
        for (u32 slot = 0; slot < k_emitter_slots; ++slot) {
            if (!taken[slot]) {
                taken[slot] = true;
                kept.slot = slot + 1;
                break;
            }
        }
    }
    for (const Candidate& c : m_top) m_emitters[c.index].top = false;
    if (heard == 0 && !m_emitters_sounding) { // (nothing heard now or last frame: the slots are silent already)
        m_emitters_heard.clear();
        return;
    }
    std::array<audio::Ambience, k_emitter_slots> slots{};
    const float send = m_room ? m_room->wet * m_room->weight : 0.0f;
    m_emitters_heard.resize(heard); // (each kept: its name assigned into what it had)
    for (usize k = 0; k < heard; ++k) {
        const Candidate& c = m_top[k];
        const world::SoundEmitter& e = emitters[c.index];
        const EmitterKept& kept = m_emitters[c.index];
        // (Its level again, occlusion as just found.)
        float gain = c.open;
        float lowpass = audio::air_lowpass(c.distance, m_air);
        const bool occluded = kept.occluded && e.occlude;
        if (occluded) {
            gain *= e.through;
            lowpass = std::min(lowpass, k_occluded_lowpass);
        }
        audio::Ambience& a = slots[kept.slot - 1];
        a.sound = c.sound;
        a.gain = std::min(gain, 4.0f);
        a.lowpass = lowpass;
        const DVec3 to = c.at - listener;
        if (c.distance > 1e-3) {
            a.direction = Vec3{static_cast<float>(to.x / c.distance), static_cast<float>(to.y / c.distance),
                               static_cast<float>(to.z / c.distance)};
        }
        // All round within its size, and near it (from 1 m to 2 m off: no swinging side to side as one passes through).
        const double d = std::max(c.distance, 1e-3);
        const double wide = e.size > 0.0f ? std::min(static_cast<double>(e.size) / d, 1.0) : 0.0;
        a.spread = static_cast<float>(std::max(wide, std::clamp(2.0 - d, 0.0, 1.0)));
        a.reverb_send = send;
        EmitterHeard& h = m_emitters_heard[k];
        h.name = e.name;
        h.slot = kept.slot - 1 + k_first_emitter_slot;
        h.gain = a.gain;
        h.lowpass = a.lowpass;
        h.distance = c.distance;
        h.occluded = occluded;
    }
    m_mixer.set_ambience(k_first_emitter_slot, slots, m_water_heard.under ? k_under_muffle : 20000.0f);
    m_emitters_sounding = heard > 0;
}

float hardness_of(world::Surface surface) {
    switch (surface) {
    case world::Surface::flesh: return 0.1f;
    case world::Surface::foliage: return 0.1f;
    case world::Surface::dirt: return 0.3f;
    case world::Surface::wood: return 0.5f;
    case world::Surface::standard: return 0.6f;
    case world::Surface::brick: return 0.8f;
    case world::Surface::concrete: return 0.9f;
    case world::Surface::stone: return 0.92f;
    case world::Surface::plaster: return 0.6f;
    case world::Surface::drywall: return 0.4f;
    case world::Surface::glass: return 0.9f;
    case world::Surface::metal: return 0.95f;
    }
    return 0.5f;
}

std::optional<audio::RayHit> march_terrain(const world::Terrain& terrain, const DVec3& from, const Vec3& direction,
                                           double max_distance) {
    if (!std::isfinite(max_distance) || max_distance <= 0.0) return std::nullopt;
    // Above the ground by how much at t (none: no tile there).
    const auto above = [&](double t) -> std::optional<double> {
        const DVec3 p = along(from, direction, t);
        const std::optional<double> h = terrain.height_at(p.x, p.z);
        if (!h) return std::nullopt;
        return p.y - *h;
    };
    const double base_step = std::max(terrain.spacing(), 0.5);
    double t = 0.0;
    std::optional<double> prev = above(0.0);
    // Starting under the ground: met at once. Just under (rounding): as on it.
    if (prev && *prev < -k_lift) return ground_hit(terrain, from, direction, 0.0);
    if (prev && *prev < 0.0) prev = 0.0;
    for (u32 k = 0; k < k_march_steps && t < max_distance; ++k) {
        // Steps grow with the distance (0.5% of it, up to 2% high over the ground) and with the
        // height over the ground (half of it: slopes to 63 degrees are not stepped over).
        const double clear = prev ? std::max(*prev, 0.0) : 0.0;
        const double step = std::clamp(std::max(clear * 0.5, t * 0.005), base_step, std::max(base_step, t * 0.02));
        const double next_t = std::min(t + step, max_distance);
        const std::optional<double> next = above(next_t);
        if (next && *next < 0.0) {
            double lo = t, hi = next_t;
            if (prev) {
                // Crossed between t and next_t: halve onto it.
                for (int i = 0; i < 16; ++i) {
                    const double mid = 0.5 * (lo + hi);
                    const std::optional<double> m = above(mid);
                    if (m && *m < 0.0) hi = mid;
                    else lo = mid;
                }
            } else {
                // Into a tile, under its ground, from where there was none: met at the tile's edge.
                for (int i = 0; i < 16; ++i) {
                    const double mid = 0.5 * (lo + hi);
                    if (above(mid)) hi = mid;
                    else lo = mid;
                }
                // Over the ground at the edge: it rises after it; halve onto it there.
                if (const std::optional<double> edge = above(hi); edge && *edge >= 0.0) {
                    lo = hi;
                    hi = next_t;
                    for (int i = 0; i < 16; ++i) {
                        const double mid = 0.5 * (lo + hi);
                        const std::optional<double> h = above(mid);
                        if (h && *h < 0.0) hi = mid;
                        else lo = mid;
                    }
                }
            }
            return ground_hit(terrain, from, direction, hi);
        }
        prev = next;
        t = next_t;
    }
    return std::nullopt;
}

AudioState::AudioState(std::filesystem::path lip_cache)
    : m_lip_cache(std::move(lip_cache)), m_lip_jobs(std::make_unique<JobSystem>(1)) {
    m_names["gunshot"] = m_mixer.add_sound(audio::synth_gunshot());
    m_names["crack"] = m_mixer.add_sound(audio::synth_crack());
    m_names["impact"] = m_mixer.add_sound(audio::synth_impact());
    m_names["click"] = m_mixer.add_sound(audio::synth_click());
    m_names["tone"] = m_mixer.add_sound(audio::synth_tone(440.0f, 1.0f));
    m_names["footfall"] = m_mixer.add_sound(audio::synth_footfall());
    m_names["growth_pulse"] = m_mixer.add_sound(audio::synth_growth_pulse());
    // The water's, played round and round (set_water).
    m_names["lapping"] = m_mixer.add_sound(audio::synth_lapping());
    m_names["sea"] = m_mixer.add_sound(audio::synth_lapping(11));
    m_names["river"] = m_mixer.add_sound(audio::synth_river());
    m_names["underwater"] = m_mixer.add_sound(audio::synth_underwater());
    m_names["fire"] = m_mixer.add_sound(audio::synth_fire()); // (set_fire)
    // The weather's, the same way (set_weather).
    m_names["rain"] = m_mixer.add_sound(audio::synth_rain());
    m_names["rain_roof"] = m_mixer.add_sound(audio::synth_rain_roof());
    m_names["wind"] = m_mixer.add_sound(audio::synth_wind());
    m_names["thunder"] = m_mixer.add_sound(audio::synth_thunder());
    // Things going into it (splash).
    m_names["splash"] = m_mixer.add_sound(audio::synth_splash());
    m_names["plop"] = m_mixer.add_sound(audio::synth_plop());
    // What breaks (breaking).
    m_names["crumble"] = m_mixer.add_sound(audio::synth_crumble());
    m_names["snap"] = m_mixer.add_sound(audio::synth_snap());
    m_names["shatter"] = m_mixer.add_sound(audio::synth_shatter());
    m_names["clang"] = m_mixer.add_sound(audio::synth_clang());
    m_names["thud"] = m_mixer.add_sound(audio::synth_thud());
    m_names["creak"] = m_mixer.add_sound(audio::synth_creak());
    m_names["swing"] = m_mixer.add_sound(audio::synth_swing());
    m_names["explosion"] = m_mixer.add_sound(audio::synth_explosion());
    m_scratch.resize(static_cast<usize>(audio::k_sample_rate / 4) * 2);
}

AudioState::~AudioState() {
    m_output.reset();
    m_stopping.store(true, std::memory_order_relaxed); // bakes not yet begun return at once
    m_lip_jobs->wait(m_lip_group);
}

bool AudioState::open_device() {
    if (m_output != nullptr) return true;
    m_output = platform::AudioOutput::open(audio::k_sample_rate,
                                           [this](float* out, u32 frames) { m_mixer.render(out, frames); });
    if (m_output != nullptr) log_info("audio", "playing on " + m_output->device());
    return m_output != nullptr;
}

std::string AudioState::device_name() const { return m_output != nullptr ? m_output->device() : std::string(); }

std::optional<audio::SoundId> AudioState::find(const std::string& name) const {
    const auto it = m_names.find(name);
    if (it == m_names.end()) return std::nullopt;
    return it->second;
}

std::vector<std::string> AudioState::names() const {
    std::vector<std::string> out;
    for (const auto& [name, id] : m_names) out.push_back(name);
    return out;
}

bool AudioState::recorded_again(audio::SoundId id, const std::string& path) const {
    const auto at = m_written.find(id);
    std::error_code error;
    const auto now = std::filesystem::last_write_time(path_from_utf8(path), error);
    return !error && at != m_written.end() && at->second != now;
}

std::string AudioState::load_in_place(const std::string& name, const std::string& path) {
    const auto was = m_paths.find(name);
    if (was == m_paths.end() || (was->second == path && !recorded_again(m_names.at(name), path))) return load(name, path);
    const std::string before = was->second;
    const audio::SoundId id = m_names.at(name);
    // (What plays of it plays on; another world's file by the name again is the one read then.)
    m_put_aside[before] = id;
    if (const auto again = m_put_aside.find(path); again != m_put_aside.end() && !recorded_again(again->second, path)) {
        m_names[name] = again->second;
        m_paths[name] = path;
        return {};
    }
    m_names.erase(name);
    m_paths.erase(name);
    std::string error = load(name, path);
    if (!error.empty()) {
        m_names[name] = id;
        m_paths[name] = before;
    }
    return error;
}

std::string AudioState::load(const std::string& name, const std::string& path, bool auto_lips) {
    if (name.empty()) return "no name";
    if (m_names.contains(name)) {
        // (The same file again: it is there, as when scripts that loaded it are started again.)
        if (const auto at = m_paths.find(name); at != m_paths.end() && at->second == path) {
            if (!recorded_again(m_names.at(name), path)) return {};
            return load_in_place(name, path); // (the file is another now: read anew)
        }
        return "a sound is already called " + name + " (another file's)";
    }
    if (m_names.size() + m_put_aside.size() >= k_max_sounds + k_most_put_aside) return "too many sounds";
    if (m_names.size() >= k_max_sounds) return "too many sounds";
    std::optional<audio::Sound> sound = audio::load_wav(path);
    if (!sound) return "not a WAV file it reads (16-bit PCM or 32-bit float): " + path;
    if (sound->samples.empty()) return "the file holds no sound: " + path;
    const double seconds = sound->seconds();
    const audio::SoundId id = m_mixer.add_sound(std::move(*sound));
    m_names[name] = id;
    m_paths[name] = path;
    std::error_code no_time;
    if (const auto at = std::filesystem::last_write_time(path_from_utf8(path), no_time); !no_time) m_written[id] = at;
    // Its lip sync beside it, if any (a bad one is said, and the sound still loads).
    if (auto sync = read_lipsync(path_from_utf8(audio::lipsync_path_for(path)), true)) {
        m_lipsync[id] = std::move(sync);
    } else if (auto_lips && seconds <= k_auto_lips_seconds) {
        // Else its own, on the worker (the WAV read again there: nothing copied here).
        m_lips_baking.insert(id);
        m_lip_jobs->submit(m_lip_group, [this, id, path, cache = m_lip_cache, hold = m_lip_hold] {
            while (hold->load(std::memory_order_acquire) && !m_stopping.load(std::memory_order_relaxed)) {
                std::this_thread::yield(); // (tests)
            }
            LipBake done;
            done.sound = id;
            if (!m_stopping.load(std::memory_order_relaxed)) {
                // (Anything thrown still hands a result back: the sound never stays "baking".)
                try {
                    LipFound found = find_or_bake_lips(path, cache, m_stopping);
                    done.sync = std::move(found.sync);
                    done.cached = found.cached;
                } catch (const std::exception& e) {
                    log_warning("audio", std::string("lip sync bake failed: ") + e.what());
                } catch (...) {
                    log_warning("audio", "lip sync bake failed");
                }
            }
            const std::lock_guard lock(m_lip_mutex);
            m_lip_done.push_back(std::move(done));
            m_lips_landed.fetch_add(1, std::memory_order_release); // (under the lock: take_lip_bakes zeroes it there)
        });
    }
    return {};
}

void AudioState::take_lip_bakes() {
    if (m_lips_landed.load(std::memory_order_acquire) == 0) return; // (no lock most frames)
    std::vector<LipBake> done;
    {
        const std::lock_guard lock(m_lip_mutex);
        done.swap(m_lip_done);
        m_lips_landed.store(0, std::memory_order_relaxed);
    }
    for (LipBake& d : done) {
        m_lips_baking.erase(d.sound);
        if (d.sync == nullptr) continue;
        // (One set meanwhile, bake_lip_sync's, stays: this one is dropped and not counted.)
        if (m_lipsync.try_emplace(d.sound, std::move(d.sync)).second) ++(d.cached ? m_lips_cached : m_lips_baked);
    }
}

void AudioState::finish_lip_bakes() {
    m_lip_jobs->wait(m_lip_group);
    take_lip_bakes();
}

AudioState::Lips AudioState::lips(const std::string& name) const {
    const auto id = find(name);
    if (!id) return Lips::none;
    if (m_lipsync.contains(*id)) return Lips::ready;
    return m_lips_baking.contains(*id) ? Lips::baking : Lips::none;
}

const char* AudioState::to_string(Lips lips) {
    switch (lips) {
    case Lips::baking: return "baking";
    case Lips::ready: return "ready";
    case Lips::none: break;
    }
    return "none";
}

std::shared_ptr<const audio::LipSync> AudioState::lipsync(const std::string& name) const {
    const auto id = find(name);
    return id ? lipsync(*id) : nullptr;
}

std::shared_ptr<const audio::LipSync> AudioState::lipsync(audio::SoundId sound) const {
    const auto it = m_lipsync.find(sound);
    return it == m_lipsync.end() ? nullptr : it->second;
}

void AudioState::set_lipsync(const std::string& name, std::shared_ptr<const audio::LipSync> sync) {
    const auto id = find(name);
    if (!id) return;
    if (sync) {
        m_lipsync[*id] = std::move(sync);
    } else {
        m_lipsync.erase(*id);
    }
}

std::string AudioState::path_of(const std::string& name) const {
    const auto it = m_paths.find(name);
    return it == m_paths.end() ? std::string{} : it->second;
}

Vec3 AudioState::right_of(float yaw_degrees) {
    const float yaw = degrees_to_radians(std::isfinite(yaw_degrees) ? yaw_degrees : 0.0f);
    return {std::cos(yaw), 0.0f, -std::sin(yaw)}; // yaw 0 looks down -Z: right is +X
}

void AudioState::update(const EditorCamera& camera, double seconds) {
    take_lip_bakes();
    m_listener = camera.position;
    m_right = right_of(camera.yaw_degrees);
    m_up = {0.0f, 1.0f, 0.0f};
    m_mixer.set_listener(m_right, m_up);
    if (seconds > 0.0) m_impacts_this_frame = m_shots_this_frame = m_splashes_this_frame = m_footfalls_this_frame = 0; // a frame on (commands pass 0)
    if (seconds > 0.0) {
        std::erase_if(m_breaking, [seconds](Breaking& b) { return !((b.left -= seconds) > 0.0); });
    }
    if (m_output != nullptr) return;
    // No speakers: the mix moves on with the frames (and is dropped).
    const double s = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 0.25) : 0.0;
    const u32 frames = static_cast<u32>(s * audio::k_sample_rate);
    if (frames > 0) m_mixer.render(m_scratch.data(), frames);
}

audio::RayCast AudioState::ray_cast(const world::Scene& scene, const PhysicsState* physics, const u64* skip_entity) const {
    const double reach = physics_reach;
    const float snow = m_snow;
    return [&scene, physics, reach, snow, skip_entity](const DVec3& from, const Vec3& dir, double max_distance) {
        audio::RayHit best;
        if (physics != nullptr) {
            // Characters are let through: the listener stands in the player's capsule, a shot is made in it.
            // (And a giant's limbs: her voice and her footfalls start inside them.)
            const sim::PhysicsWorld& w = physics->world();
            sim::PhysicsWorld::RayFilter filter;
            // (Two pointers, no more: std::function keeps that in place, so a cast allocates nothing.)
            if (skip_entity == nullptr || *skip_entity == 0) {
                filter.accept = [&w, physics](sim::BodyId id, u64) { return !w.is_character_body(id) && physics->stand_in(id) == 0; };
            } else {
                filter.accept = [physics, skip_entity](sim::BodyId id, u64 user) {
                    return user != *skip_entity && !physics->world().is_character_body(id) && physics->stand_in(id) == 0;
                };
            }
            const auto hit = w.raycast(from, dir, std::min(max_distance, reach), filter);
            if (hit) {
                best.hit = true;
                best.distance = hit->distance;
                best.normal = hit->normal;
                if (dot(best.normal, dir) > 0.0f) best.normal = -best.normal;
                const world::Surface surface = physics->surface_of(*hit);
                best.hardness = surface == world::Surface::dirt ? slope_hardness(hardness_of(surface), best.normal)
                                                                : hardness_of(surface);
            }
        }
        // The terrain, past what the physics holds (or nearer, where its ground is not made yet).
        const double terrain_reach = best.hit ? best.distance : max_distance;
        if (const auto ground = march_terrain(scene.terrain, from, dir, terrain_reach))
            if (!best.hit || ground->distance < best.distance) best = *ground;
        // Snow lying on the ground (and what stands on it, but for walls) takes the echo.
        if (best.hit && snow > 0.0f && best.normal.y > 0.5f) best.hardness *= 1.0f - 0.8f * snow;
        return best;
    };
}

audio::Heard AudioState::play(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound,
                              const DVec3& at, float loudness, const audio::EchoSettings& settings, float rate) {
    const audio::Heard heard = trace_only(scene, physics, at, settings);
    audio::Play p = audio::to_play(sound, heard, loudness);
    p.rate = rate;
    send(std::move(p));
    ++m_played;
    m_last = heard;
    return heard;
}

float AudioState::size_rate(float size) {
    if (!std::isfinite(size) || size <= 0.0f) return 1.0f;
    return std::clamp(std::pow(size, -0.2f), k_least_size_rate, audio::k_max_rate);
}

float AudioState::voice_rate(float size, float pitch) {
    if (!std::isfinite(size) || size <= 0.0f) return 1.0f;
    pitch = std::isfinite(pitch) ? std::clamp(pitch, -0.5f, 0.5f) : k_voice_pitch;
    return std::clamp(std::pow(size, pitch), k_least_voice_rate, k_most_voice_rate);
}

float AudioState::footfall_loudness(float impulse) {
    if (!std::isfinite(impulse) || impulse <= 0.0f) return 0.0f;
    return std::clamp(0.05f * std::pow(impulse, 0.4f), 0.05f, 200.0f);
}

float AudioState::voice_gain(float size) {
    if (!std::isfinite(size) || size <= 0.0f) return 1.0f;
    return std::clamp(size, 0.01f, 1000.0f);
}

audio::EchoSettings AudioState::voice_echoes(float size) {
    audio::EchoSettings echoes;
    const float big = std::isfinite(size) ? std::clamp(size, 0.01f, 1000.0f) : 1.0f;
    const float t = std::clamp(std::log(big / 3.0f) / std::log(100.0f / 3.0f), 0.0f, 1.0f); // 3x to 100x
    echoes.rays = 16 + static_cast<u32>(std::lround(80.0f * t));
    echoes.max_distance = std::clamp(300.0 * std::pow(static_cast<double>(big), 0.75), 300.0, 8000.0);
    echoes.diffract = big >= 10.0f;
    return echoes;
}

bool AudioState::footfall(const world::Scene& scene, const PhysicsState* physics, const DVec3& at, float size, float impulse,
                          float gain) {
    if (!std::isfinite(gain) || gain <= 0.0f) return false;
    const float loudness = footfall_loudness(impulse) * std::min(gain, 10.0f);
    if (m_footfalls_this_frame >= k_max_footfalls || !(loudness > 0.0f)) return false;
    const float big = std::isfinite(size) ? std::clamp(size, 0.01f, 1000.0f) : 1.0f;
    const DVec3 from = at + DVec3{0.0, std::min(0.25 * static_cast<double>(big), 25.0), 0.0};
    const DVec3 to = from - m_listener;
    const double far_off = std::sqrt(dot(to, to));
    if (!std::isfinite(far_off) || far_off > k_footfall_reach ||
        static_cast<double>(loudness) < static_cast<double>(k_unheard) * std::max(far_off, 1.0)) {
        return false;
    }
    const std::optional<audio::SoundId> step = find("footfall");
    if (!step) return false;
    ++m_footfalls_this_frame;
    ++m_footfalls;
    audio::EchoSettings s;
    s.rays = 16; // as a knock: few echoes, near, no bending
    s.max_distance = 300.0;
    s.diffract = false;
    audio::Play p = audio::to_play(*step, trace_only(scene, physics, from, s), loudness);
    // Near, the whole of it is held to k_footfall_most (its echoes keep their balance), less for a
    // `gain` under 1 (turned down, it is quieter near too).
    const float most = k_footfall_most * std::min(gain, 1.0f);
    float loudest = 0.0f;
    for (const audio::Tap& t : p.taps) loudest = std::max(loudest, t.gain);
    if (loudest > most) {
        const float scale = most / loudest;
        for (audio::Tap& t : p.taps) t.gain *= scale;
        p.reverb_send *= scale;
    }
    p.rate = size_rate(big);
    m_last_footfall = loudness;
    m_last_footfall_rate = p.rate;
    m_last_footfall_heard = std::min(loudest, most);
    send(std::move(p));
    return true;
}

bool AudioState::breaking(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound, const DVec3& at, float loudness,
                          float rate, float most) {
    if (!std::isfinite(loudness) || !(loudness > 0.0f) || !std::isfinite(rate) || !(most > 0.0f)) return false;
    const DVec3 to = at - m_listener;
    const double far_off = std::sqrt(dot(to, to));
    if (!std::isfinite(far_off) || static_cast<double>(loudness) < static_cast<double>(k_unheard) * std::max(far_off, 1.0)) return false;
    // A town coming down leaves voices for speech, steps and music: k_most_breaking at once, and a few
    // more only of what drowns the quietest of them.
    const audio::Sound* made = m_mixer.sound(sound);
    if (made == nullptr) return false;
    const float here = loudness / static_cast<float>(std::max(far_off, 1.0));
    if (m_breaking.size() >= k_most_breaking) {
        const auto quietest = std::min_element(m_breaking.begin(), m_breaking.end(), [](const Breaking& x, const Breaking& y) { return x.heard < y.heard; });
        if (m_breaking.size() >= k_most_breaking + k_loud_breaking || here < 2.0f * quietest->heard) return false;
    }
    audio::EchoSettings s;
    s.rays = 16; // as a knock: few echoes, near, no bending
    s.max_distance = 300.0;
    s.diffract = false;
    audio::Play p = audio::to_play(sound, trace_only(scene, physics, at, s), loudness);
    float loudest = 0.0f;
    for (const audio::Tap& t : p.taps) loudest = std::max(loudest, t.gain);
    if (loudest > most) {
        const float scale = most / loudest;
        for (audio::Tap& t : p.taps) t.gain *= scale;
        p.reverb_send *= scale;
    }
    p.rate = std::clamp(rate, audio::k_min_rate, audio::k_max_rate);
    double last = 0.0;
    for (const audio::Tap& t : p.taps) last = std::max(last, t.delay);
    m_breaking.push_back({last + made->seconds() / static_cast<double>(p.rate), here});
    send(std::move(p));
    ++m_breaks;
    return true;
}

float AudioState::pulse_rate(float size) {
    if (!std::isfinite(size) || size <= 0.0f) return 1.0f;
    return std::clamp(std::pow(size, -0.1f), k_least_pulse_rate, 1.3f);
}

float AudioState::pulse_loudness(float size) {
    if (!std::isfinite(size) || size <= 0.0f) return 0.0f;
    return 2.0f * std::pow(std::clamp(size, 0.01f, 1000.0f), 0.8f);
}

bool AudioState::growth_pulse(const world::Scene& scene, const PhysicsState* physics, const DVec3& at, float size, float gain) {
    if (!std::isfinite(gain) || gain <= 0.0f) return false;
    const float loudness = pulse_loudness(size) * std::min(gain, 4.0f);
    const DVec3 to = at - m_listener;
    const double far_off = std::sqrt(dot(to, to));
    if (!(loudness > 0.0f) || !std::isfinite(far_off) || far_off > k_footfall_reach ||
        static_cast<double>(loudness) < static_cast<double>(k_unheard) * std::max(far_off, 1.0)) {
        return false;
    }
    const std::optional<audio::SoundId> sound = find("growth_pulse");
    if (!sound) return false;
    audio::EchoSettings s;
    s.rays = 16;
    s.max_distance = 300.0;
    s.diffract = false;
    audio::Play p = audio::to_play(*sound, trace_only(scene, physics, at, s), loudness);
    const float most = k_pulse_most * std::min(gain, 1.0f);
    float loudest = 0.0f;
    for (const audio::Tap& t : p.taps) loudest = std::max(loudest, t.gain);
    if (loudest > most) {
        const float scale = most / loudest;
        for (audio::Tap& t : p.taps) t.gain *= scale;
        p.reverb_send *= scale;
    }
    p.rate = pulse_rate(size);
    ++m_pulses;
    send(std::move(p));
    return true;
}

audio::Heard AudioState::speak(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound,
                               const DVec3& at, float size, float loudness, const audio::EchoSettings& settings, float rate) {
    return play(scene, physics, sound, at, loudness * voice_gain(size), settings, rate > 0.0f ? rate : voice_rate(size, voice_pitch));
}

WeatherShelter::Found WeatherShelter::update(const Ray& ray, const DVec3& ear, double seconds, u32 ways) {
    if (!ray) return m_found;
    // (An ear nowhere, or a ray answered with no number: nothing learnt, nothing spoilt. One
    // NaN distance used to stay in the eased roof for good: the fuzz.)
    if (!std::isfinite(ear.x) || !std::isfinite(ear.y) || !std::isfinite(ear.z)) return m_found;
    Found now;
    float cover = 0.0f, near_over = 0.0f;
    const auto over = [&](double dx, double dz, float share) {
        const std::optional<double> hit = ray({ear.x + dx, ear.y + 0.05, ear.z + dz}, {0.0f, 1.0f, 0.0f}, 100.0);
        if (!hit || !std::isfinite(*hit)) return;
        cover += share;
        near_over += share * static_cast<float>(std::clamp((15.0 - *hit) / 9.0, 0.0, 1.0));
    };
    over(0.0, 0.0, 0.5f);
    over(2.0, 0.0, 0.125f);
    over(-2.0, 0.0, 0.125f);
    over(0.0, 2.0, 0.125f);
    over(0.0, -2.0, 0.125f);
    // The ways round: only looked along under cover (in the open they are not asked for).
    // Coming under cover, or after a jump, every way is owed again: until then they count as
    // shut, and k_catch_up are looked along a call (never all at once: walking an eave line
    // would cast them all each time).
    const double moved2 = (ear.x - m_last.x) * (ear.x - m_last.x) + (ear.y - m_last.y) * (ear.y - m_last.y) +
                          (ear.z - m_last.z) * (ear.z - m_last.z);
    if (cover > 0.0f) {
        if (!m_looked || moved2 > k_jump * k_jump) {
            m_open.fill(0.0f);
            m_owed = k_ways;
            m_last = ear;
            m_looked = true;
        }
        const u32 count = std::min(m_owed > 0 ? std::max(ways, k_catch_up) : ways, k_ways);
        for (u32 n = 0; n < count; ++n) {
            const u32 w = m_next;
            m_next = (m_next + 1) % k_ways;
            if (m_next == 0) ++m_sweep; // (each time round turned a little: a door between two ways is met by the next)
            const float turn = static_cast<float>(m_sweep % 4u) * 0.25f;
            const float angle = (static_cast<float>(w) + turn) * (6.2831853f / static_cast<float>(k_ways));
            const Vec3 dir{std::cos(angle), 0.0f, std::sin(angle)};
            // Open: the sky is over where this way leads, 20 m on or just short of what it meets
            // (a house across the street), when that is more than a room's wall away.
            const std::optional<double> hit = ray(ear, dir, k_side_reach);
            const double along = hit ? (std::isfinite(*hit) ? std::min(*hit, k_side_reach) - 0.3 : 0.0) : k_side_reach;
            float open = 0.0f;
            if (along > 0.5) {
                const DVec3 end{ear.x + dir.x * along, ear.y, ear.z + dir.z * along};
                if (!ray(end, {0.0f, 1.0f, 0.0f}, 100.0)) open = 1.0f;
            }
            m_open[w] = open;
        }
        m_owed -= std::min(m_owed, count);
        float sum = 0.0f;
        for (const float o : m_open) sum += o;
        now.open = sum / static_cast<float>(k_ways);
    } else {
        m_looked = false; // (owed again when next under something)
        now.open = 1.0f;
    }
    const float ease = static_cast<float>(1.0 - std::exp(-std::max(std::isfinite(seconds) ? seconds : 0.0, 0.0) / 0.5));
    m_cover_eased += (cover - m_cover_eased) * ease;
    m_near_eased += (near_over - m_near_eased) * ease;
    m_open_eased += (now.open - m_open_eased) * ease;
    m_found.cover = m_cover_eased;
    m_found.roof_near = m_cover_eased > 1e-3f ? std::clamp(m_near_eased / m_cover_eased, 0.0f, 1.0f) : 0.0f;
    m_found.open = m_open_eased;
    return m_found;
}

float AudioState::thunder_gain(double metres) {
    if (!std::isfinite(metres)) return 0.0f;
    // Full within half a kilometre (a blow), then by distance to the power 0.8 (a line of
    // sound some kilometres long falls off slower than a point): 0.52 at 1 km, 0.15 at 5,
    // 0.08 at 10, 0.05 at 20.
    return static_cast<float>(0.9 * std::pow(std::max(metres, 500.0) / 500.0, -0.8));
}

u32 AudioState::thunder(std::span<const world::StormCell> cells, double seconds, float sheltered, float open_sides) {
    const std::optional<audio::SoundId> sound = find("thunder");
    const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    u32 met = 0;
    for (const world::StormCell& c : cells) {
        if (c.strike == 0) continue;
        if (std::find(m_strikes.begin(), m_strikes.end(), c.strike) != m_strikes.end()) continue;
        if (met >= 2) break; // (the rest next call, while they are still lit; a clock set forward: a few, not a flood)
        ++met;
        // Met: heard or never (one past the reach is not asked for again).
        m_strikes[m_strike_next] = c.strike;
        m_strike_next = (m_strike_next + 1) % static_cast<u32>(m_strikes.size());
        DVec3 at{c.x + static_cast<double>(c.flash_at.x), static_cast<double>(c.flash_at.y),
                 c.z + static_cast<double>(c.flash_at.z)};
        // One come down to the ground is heard from the nearest of its path (the bolt drawn, and up
        // into the cloud to where it began).
        if (c.to_ground && c.ground_strike == c.strike) at = world::nearest_of_strike(c, m_listener);
        const DVec3 to = at - m_listener;
        const double d = length(to);
        if (!std::isfinite(d) || d > k_thunder_reach) continue;
        const double metres = std::max(d, 1.0);
        ThunderWaiting w;
        w.distance = metres;
        w.left = metres / audio::k_speed_of_sound;
        w.direction = d > 1e-6 ? Vec3{static_cast<float>(to.x / d), static_cast<float>(to.y / d), static_cast<float>(to.z / d)}
                               : Vec3{0.0f, 1.0f, 0.0f};
        w.strike = c.strike;
        if (m_thunder_count < m_thunder_waiting.size()) {
            m_thunder_waiting[m_thunder_count++] = w;
        } else {
            // Full: the farthest waiting gives way to a nearer one.
            ThunderWaiting* farthest = &m_thunder_waiting[0];
            for (ThunderWaiting& o : m_thunder_waiting)
                if (o.distance > farthest->distance) farthest = &o;
            if (w.distance < farthest->distance) *farthest = w;
        }
    }
    const double step = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 1.0) : 0.0;
    const float cover = unit(sheltered) * (1.0f - std::sqrt(unit(open_sides)));
    const float under = m_water_heard.under ? 0.1f : 1.0f;
    u32 played = 0;
    m_thunder_clock += step;
    for (u32 i = 0; i < m_thunder_count;) {
        ThunderWaiting& w = m_thunder_waiting[i];
        w.left -= step;
        if (w.left > 0.5) {
            ++i;
            continue;
        }
        const ThunderWaiting n = w;
        w = m_thunder_waiting[--m_thunder_count]; // (taken out; the last in its place, looked at next)
        if (!sound) continue;
        double* free_voice = nullptr;
        for (double& until : m_thunder_until)
            if (until <= m_thunder_clock) free_voice = &until;
        if (free_voice == nullptr) continue; // (eight sounding already: this one is lost in them)
        const float gain = thunder_gain(n.distance) * (1.0f - 0.5f * cover) * under;
        // The air takes the crack (more in rain and snow), walls more of it.
        const float lowpass = std::min(audio::air_lowpass(n.distance, m_air), std::lerp(20000.0f, 900.0f, cover));
        audio::Play p;
        p.sound = *sound;
        // The roll: the channel is kilometres long, so the rest of it is heard after its
        // nearest part, weaker and duller, from much the same way (the later the farther).
        const u64 h = n.strike;
        const double first = std::max(n.left, 0.0);
        for (u32 t = 0; t < 4; ++t) {
            audio::Tap tap;
            const float u = static_cast<float>((h >> (8 + 10 * t)) & 1023u) / 1023.0f;
            const float late = t == 0 ? 0.0f
                                      : (0.5f + 1.3f * (static_cast<float>(t) - 1.0f + u)) *
                                            static_cast<float>(std::clamp(n.distance / 3000.0, 0.3, 1.5));
            tap.delay = first + static_cast<double>(late);
            tap.gain = gain * (t == 0 ? 1.0f : 0.55f / static_cast<float>(t));
            tap.lowpass = t == 0 ? lowpass : std::min(lowpass, 1200.0f / static_cast<float>(t));
            tap.direction = n.direction;
            p.taps.push_back(tap);
        }
        // Each a little lower or higher than the last (0.8 to 1.15 of the made one).
        p.rate = 0.8f + 0.35f * static_cast<float>((h >> 48) & 1023u) / 1023.0f;
        // (Its last tap's start and the made thunder's 9 s at this rate.)
        *free_voice = m_thunder_clock + p.taps.back().delay + 9.0 / static_cast<double>(p.rate);
        // Its tail in the open: the land round answers a little.
        p.reverb_send = 0.15f * gain;
        p.reverb_seconds = 3.0f;
        m_last_thunder = {n.distance, n.distance / audio::k_speed_of_sound, gain, lowpass};
        m_mixer.play(std::move(p));
        ++m_thunders;
        ++played;
    }
    return played;
}

void AudioState::set_weather(const world::Weather* shown, const world::Ground& ground, const Vec3& wind,
                             float sheltered, float roof_near, float open_sides) {
    float air = 1.0f;
    const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    float rain = 0.0f;
    float thin = 1.0f;
    if (shown != nullptr) {
        const world::Falling f = world::falling(*shown);
        // Wet air and what falls through it take the highs: rain a little, snow more, thick fog and dust too.
        air += 1.0f * unit(f.rain) + 2.0f * unit(f.snow) + 1.0f * unit(shown->fog_density) + 1.0f * unit(shown->dust);
        rain = unit(f.rain);
        // Rain falls from the clouds' base down: none heard in the deck or over it (a flight up
        // through a storm kept the downpour's hiss to space; the stress probe's heights).
        const double level = std::isfinite(shown->ground_level) ? static_cast<double>(shown->ground_level) : 0.0;
        const double base = std::isfinite(shown->cloud_base) ? static_cast<double>(shown->cloud_base) : 1500.0;
        const double height = std::isfinite(m_listener.y) ? m_listener.y - level : 0.0;
        rain *= static_cast<float>(std::clamp((base - height) / 150.0, 0.0, 1.0));
        // The wind's rush thins with the air (half by 5.5 km, nothing left to hear in space).
        thin = static_cast<float>(std::exp(-std::max(height, 0.0) / 8000.0));
    }
    m_air = air;
    m_snow = std::isfinite(ground.snow_cover) ? std::clamp(ground.snow_cover, 0.0f, 1.0f) : 0.0f;
    // The weather's own sounds. Loudness by the square root of how hard it rains (a drizzle is
    // already heard; a downpour is not ten times it); under cover the open rain comes through
    // the walls and the doorway (a quarter of it, its highs gone) and the roof drums.
    const float cover = unit(sheltered);
    // What stands between the listener and the open: the cover, less what its open sides let in.
    const float walled = cover * (1.0f - std::sqrt(unit(open_sides)));
    const float speed = std::sqrt(wind.x * wind.x + wind.z * wind.z);
    float blowing = shown != nullptr && std::isfinite(speed) ? unit((speed - k_wind_heard) / (k_wind_gale - k_wind_heard)) : 0.0f;
    blowing = std::pow(blowing, 0.7f);
    const float under = m_water_heard.under ? 0.1f : 1.0f;
    // (The rain's own hiss is not dulled by the wet air it makes: it is all round and near.)
    const float clear = 12000.0f;
    WeatherHeard heard;
    heard.rain = 0.5f * std::sqrt(rain) * (1.0f - 0.75f * walled) * under;
    heard.roof = 0.42f * std::sqrt(rain) * cover * unit(roof_near) * under;
    heard.wind = 0.45f * blowing * (1.0f - 0.85f * walled) * under * thin;
    m_weather_heard = heard;
    std::array<audio::Ambience, 3> slots{};
    const auto slot = [this, &slots](u32 index, const char* name, float gain, float lowpass) {
        audio::Ambience& a = slots[index];
        const std::optional<audio::SoundId> id = find(name);
        a.sound = id ? *id : audio::k_no_sound;
        a.gain = gain;
        a.lowpass = lowpass;
    };
    slot(0, "rain", heard.rain, std::lerp(clear, 1500.0f, walled));
    slot(1, "rain_roof", heard.roof, clear);
    slot(2, "wind", heard.wind, std::lerp(clear / std::max(m_air, 1.0f), 250.0f, walled));
    if (speed > 1e-3f && std::isfinite(speed)) {
        // Heard from where it blows (mostly all round: the air moves past both ears).
        slots[2].direction = Vec3{-wind.x / speed, 0.0f, -wind.z / speed};
        slots[2].spread = 0.8f;
    }
    m_mixer.set_ambience(k_weather_slot, slots); // (one lock for the three)
}

void AudioState::set_fire(float gain, const Vec3& direction, float spread) {
    if (gain <= 0.0f && !m_fire_heard) return;
    m_fire_heard = gain > 0.0f;
    audio::Ambience a;
    const std::optional<audio::SoundId> id = find("fire");
    a.sound = id ? *id : audio::k_no_sound;
    a.gain = std::clamp(gain, 0.0f, 1.0f) * (m_water_heard.under ? 0.1f : 1.0f);
    a.direction = direction;
    a.spread = std::clamp(spread, 0.0f, 1.0f);
    a.lowpass = 12000.0f / std::max(m_air, 1.0f);
    m_mixer.set_ambience(k_fire_slot, std::span<const audio::Ambience>(&a, 1));
}

float AudioState::shot_loudness(float mass, float speed) {
    if (!(speed > 0.0f) || !(mass > 0.0f)) return 0.0f;
    const double energy = 0.5 * static_cast<double>(mass) * static_cast<double>(speed) * speed;
    if (!std::isfinite(energy)) return 400.0f;
    return static_cast<float>(std::clamp(100.0 * std::sqrt(energy / 3100.0), 5.0, 400.0));
}

float AudioState::impact_loudness(float energy) {
    if (!std::isfinite(energy) || energy <= 0.0f) return 0.0f;
    return std::clamp(0.6f * std::sqrt(energy), 0.5f, 60.0f);
}

AudioState::ShotHeard AudioState::shot(const world::Scene& scene, const PhysicsState* physics, const DVec3& origin,
                                       const Vec3& velocity, float mass, float drag, std::optional<double> range) {
    ShotHeard out;
    const float speed = length(velocity);
    if (!std::isfinite(speed) || speed <= 0.0f || !(mass > 0.0f)) return out;
    ++m_shots;
    // The report: louder with the round's energy (a rifle's 3100 J about 100 at 1 m).
    out.report_loudness = shot_loudness(mass, speed);
    const std::optional<audio::SoundId> report = find("gunshot");
    audio::EchoSettings settings;
    if (++m_shots_this_frame > k_full_shots) {
        settings.rays = 0;
        settings.diffract = false;
    }
    if (report) out.report = play(scene, physics, *report, origin, out.report_loudness, settings);
    // The crack: the flight to where it stopped, when known; else straight along the aim to where a ray meets something.
    audio::Flight flight{origin, velocity, drag, 4000.0};
    const double supersonic = audio::supersonic_range(flight);
    if (supersonic <= 0.0) return out;
    const audio::RayCast cast = ray_cast(scene, physics);
    const Vec3 aim = velocity / speed;
    if (range && !std::isnan(*range)) { // infinite: it flew on as far as it stays fast
        flight.range = std::clamp(*range, 0.0, supersonic);
    } else {
        const audio::RayHit met = cast(origin, aim, supersonic);
        flight.range = met.hit ? met.distance : supersonic;
    }
    out.range = flight.range;
    out.crack = audio::trace_crack(flight, m_listener, m_air);
    if (!out.crack.heard) return out;
    out.crack_loudness = static_cast<float>(std::clamp(60.0 * std::sqrt(static_cast<double>(mass) / 0.008), 5.0, 200.0));
    audio::Tap tap;
    tap.delay = out.crack.delay;
    tap.gain = out.crack.gain * out.crack_loudness;
    tap.lowpass = audio::air_lowpass(out.crack.miss, m_air);
    tap.direction = out.crack.direction;
    if (out.crack.miss > 0.2) {
        const audio::RayHit seen = cast(m_listener, out.crack.direction, out.crack.miss - 0.1);
        if (seen.hit) {
            out.crack_occluded = true;
            const audio::EchoSettings wall; // through it as the report would be
            tap.gain *= wall.occluded_gain;
            tap.lowpass = std::min(tap.lowpass, wall.occluded_lowpass);
        }
    }
    const std::optional<audio::SoundId> crack = find("crack");
    if (crack) {
        audio::Play p;
        p.sound = *crack;
        p.taps = {tap};
        p.reverb_send = out.report.reverb_send * out.crack_loudness * 0.3f;
        p.reverb_seconds = out.report.reverb_seconds;
        send(std::move(p));
    }
    return out;
}

void AudioState::impact(const world::Scene& scene, const PhysicsState* physics, const DVec3& point, float energy) {
    if (m_impacts_this_frame >= k_max_impacts || !std::isfinite(energy) || energy <= 0.0f) return;
    const DVec3 to = point - m_listener;
    if (!(dot(to, to) <= 1000.0 * 1000.0)) return; // too far to hear a knock
    const std::optional<audio::SoundId> knock = find("impact");
    if (!knock) return;
    ++m_impacts_this_frame;
    ++m_impacts;
    audio::EchoSettings s;
    s.rays = 16; // a knock: few echoes, near, no bending
    s.max_distance = 300.0;
    s.diffract = false;
    const audio::Heard heard = trace_only(scene, physics, point, s);
    send(audio::to_play(*knock, heard, impact_loudness(energy)));
}

namespace {
// How hard it went in (joules): down against the surface, a quarter of the way across counted.
float splash_energy(const sim::WaterEntry& e) {
    const float v2 = e.speed * e.speed + 0.25f * e.across * e.across;
    return 0.5f * e.mass * v2;
}
bool splash_finite(const sim::WaterEntry& e) {
    return std::isfinite(e.point.x) && std::isfinite(e.point.y) && std::isfinite(e.point.z) &&
           std::isfinite(e.speed) && std::isfinite(e.across) && std::isfinite(e.mass) && std::isfinite(e.size) &&
           e.speed > 0.0f && e.across >= 0.0f && e.mass > 0.0f && e.size >= 0.0f;
}
} // namespace

float AudioState::splash_loudness(const sim::WaterEntry& entry) {
    if (!splash_finite(entry)) return 0.0f;
    return std::clamp(0.25f * std::sqrt(splash_energy(entry)), 0.2f, 60.0f);
}

bool AudioState::splash(const world::Scene& scene, const PhysicsState* physics, const sim::WaterEntry& entry) {
    if (!splash_finite(entry)) return false;
    const DVec3 to = entry.point - m_listener;
    if (!(dot(to, to) <= 1000.0 * 1000.0)) return false;
    const bool small = entry.mass < k_plop_mass || entry.size < k_plop_size;
    const std::optional<audio::SoundId> sound = find(small ? "plop" : "splash");
    if (!sound) return false;
    ++m_splashes;
    const float loudness = splash_loudness(entry);
    m_last_splash = loudness;
    m_last_splash_small = small;
    audio::EchoSettings s;
    s.rays = 16; // as a knock: few echoes, near, no bending
    s.max_distance = 300.0;
    s.diffract = false;
    // (Heard from just over the surface: a ray from on it would start in the water's own plane.)
    const audio::Heard heard = trace_only(scene, physics, entry.point + DVec3{0.0, 0.05, 0.0}, s);
    send(audio::to_play(*sound, heard, loudness));
    return true;
}

void AudioState::splashes_from(const world::Scene& scene, const PhysicsState* physics,
                               std::span<const sim::WaterEntry> entries) {
    // The loudest where the listener is first (energy over the distance squared, 1 m at least): at most
    // k_max_splashes of a call's (a physics step's: a frame's, or a command's fixed step) are heard, and
    // k_max_splashes_frame a frame (a command's many steps: counted as one frame, as impacts are).
    m_splash_order.clear();
    for (const sim::WaterEntry& e : entries) {
        if (!splash_finite(e)) continue;
        const DVec3 to = e.point - m_listener;
        m_splash_order.push_back({&e, splash_energy(e) / static_cast<float>(std::max(dot(to, to), 1.0))});
    }
    std::sort(m_splash_order.begin(), m_splash_order.end(), [](const SplashOrder& a, const SplashOrder& b) {
        return a.heard != b.heard ? a.heard > b.heard : a.entry < b.entry; // (ties: in their order)
    });
    u32 played = 0;
    for (const SplashOrder& o : m_splash_order) {
        if (played == k_max_splashes || m_splashes_this_frame >= k_max_splashes_frame) break;
        if (splash(scene, physics, *o.entry)) {
            ++played;
            ++m_splashes_this_frame;
        }
    }
}

audio::Heard AudioState::trace_only(const world::Scene& scene, const PhysicsState* physics, const DVec3& at,
                                    audio::EchoSettings settings) const {
    settings.air *= m_air;
    return audio::trace(at, m_listener, ray_cast(scene, physics), settings);
}

AudioState::Recording AudioState::record(const world::Scene& scene, const PhysicsState* physics, audio::SoundId sound,
                                         const DVec3& at, float loudness, const audio::EchoSettings& settings,
                                         double seconds, float rate) {
    Recording out;
    out.heard = trace_only(scene, physics, at, settings);
    const audio::Sound* source = m_mixer.sound(sound);
    if (source == nullptr) return out;
    audio::Mixer alone;
    alone.set_listener(m_right, m_up);
    const audio::SoundId id = alone.add_sound(*source);
    audio::Play p = audio::to_play(id, out.heard, loudness);
    p.rate = rate;
    alone.play(std::move(p));
    const double s = std::isfinite(seconds) ? std::clamp(seconds, 0.0, 60.0) : 0.0;
    out.frames.assign(static_cast<usize>(s * audio::k_sample_rate) * 2, 0.0f);
    const usize frames = out.frames.size() / 2;
    for (usize done = 0; done < frames;) {
        const u32 n = static_cast<u32>(std::min<usize>(4096, frames - done));
        alone.render(out.frames.data() + done * 2, n);
        done += n;
    }
    for (usize k = 0; k < out.frames.size(); ++k) {
        const float a = std::fabs(out.frames[k]);
        out.peak = std::max(out.peak, a);
        if (out.first_heard < 0.0 && a > 1e-4f)
            out.first_heard = static_cast<double>(k / 2) / static_cast<double>(audio::k_sample_rate);
    }
    return out;
}

} // namespace giant::editor
