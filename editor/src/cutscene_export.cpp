#include "cutscene_export.h"

#include "audio_state.h"
#include "cutscene_state.h"
#include "game_package.h"

#include "giant/audio/propagation.h"
#include "giant/audio/sounds.h"
#include "giant/core/png.h"
#include "giant/core/text.h"
#include "giant/platform/process.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <thread>
#include <utility>

namespace giant::editor {

namespace fs = std::filesystem;

u64 export_frame_count(double from, double to, u32 fps) {
    if (fps == 0 || !std::isfinite(from) || !std::isfinite(to) || !(to > from)) return 1;
    // (A frame that starts within a microsecond of `to` is past it: 2 s at 30 is 60 frames, not 61.)
    const double frames = std::ceil((to - from) * static_cast<double>(fps) - 1e-6);
    return std::max<u64>(1, static_cast<u64>(std::min(frames, 1e9)));
}

double export_frame_time(double from, u32 fps, u64 i) {
    return from + static_cast<double>(i) / static_cast<double>(std::max<u32>(fps, 1));
}

std::string export_frame_name(u64 i) {
    char name[40];
    std::snprintf(name, sizeof(name), "frame_%06llu.png", static_cast<unsigned long long>(i));
    return name;
}

std::string export_file_stem(std::string_view cutscene) {
    std::string out;
    out.reserve(std::min<usize>(cutscene.size(), 64));
    for (const char c : cutscene) {
        if (out.size() >= 64) break;
        const bool kept = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        out += kept ? c : '_';
    }
    return out.empty() ? std::string("cutscene") : out;
}

std::string check_export_folder(std::string_view folder) {
    if (folder.empty()) return "the folder is empty";
    if (folder.size() > 1024) return "the folder's path is too long (1024 bytes at most)";
    if (folder.find('%') != std::string_view::npos) return "the folder must not have % in it (ffmpeg reads it as the frames' pattern)";
    if (!path_inside(folder)) {
        return "the folder must be a path inside the working folder: parts between '/', none \".\" or \"..\", no drive, "
               "no '\\', no part ending in a dot or space";
    }
    const std::string top = ascii_lower(folder.substr(0, std::min(folder.find('/'), folder.size())));
    if (top == "giant_cache") return "giant_cache is the editor's own";
    return {};
}

std::string check_export_size(u32 width, u32 height) {
    if (width < k_export_least_side || height < k_export_least_side || width > k_export_widest || height > k_export_tallest) {
        return "the frame size must be from 16 x 16 to 7680 x 4320 (8K UHD)";
    }
    if (width % 2 != 0 || height % 2 != 0) return "the width and height must be even (H.264's yuv420p halves both)";
    return {};
}

bool is_export_frame_name(std::string_view name) {
    constexpr std::string_view head = "frame_", tail = ".png";
    if (name.size() < head.size() + 6 + tail.size() || !name.starts_with(head) || !name.ends_with(tail)) return false;
    const std::string_view digits = name.substr(head.size(), name.size() - head.size() - tail.size());
    return std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string link_at(const fs::path& path) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (!ec && fs::is_symlink(status)) return path_to_utf8(path) + " is a link: nothing is written through it";
    return {};
}

std::string claim_export_folder(const fs::path& folder) {
    const fs::path marker = folder / k_export_marker;
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(marker, ec);
    if (fs::is_symlink(status)) return link_at(marker);
    if (fs::is_regular_file(status)) return {}; // (an export's: written over)
    fs::directory_iterator it(folder, ec);
    if (ec) return "the folder " + path_to_utf8(folder) + " cannot be read";
    if (it != fs::directory_iterator()) {
        return "the folder " + path_to_utf8(folder) + " holds other files: give a new or empty folder (or one an export made, "
               "which holds " + k_export_marker + ")";
    }
    std::ofstream file(marker, std::ios::binary);
    file << "Made by the Giant editor's export_cutscene: the next export into this folder writes over its frames, "
            "sound.wav and video.\n";
    file.close();
    if (!file) return "could not write " + path_to_utf8(marker);
    return {};
}

u64 clear_export_frames(const fs::path& folder) {
    u64 removed = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code status_ec;
        if (!it->is_regular_file(status_ec) || it->is_symlink(status_ec)) continue; // (a link: left, refused when written)
        if (!is_export_frame_name(path_to_utf8(it->path().filename()))) continue;
        std::error_code remove_ec;
        if (fs::remove(it->path(), remove_ec)) ++removed;
    }
    return removed;
}

u64 export_bytes_needed(u32 width, u32 height, u64 frames, u32 fps, bool png, bool video) {
    const double pixels = static_cast<double>(width) * static_cast<double>(height);
    const double n = static_cast<double>(frames);
    double bytes = n * static_cast<double>(audio::k_sample_rate / std::max<u32>(fps, 1)) * 4.0 + 44.0; // sound.wav
    if (png) bytes += n * pixels * 3.0 * 0.5;
    if (video) bytes += n * pixels * 0.1;
    return static_cast<u64>(std::min(bytes, 1e18));
}

std::vector<std::string> ffmpeg_arguments(const ExportJob& job, u64 frames, bool sound, const fs::path& video) {
    std::vector<std::string> a = {"-hide_banner", "-nostdin", "-y", "-loglevel", "warning"};
    if (job.png) {
        a.insert(a.end(), {"-framerate", std::to_string(job.fps), "-start_number", "0", "-i", path_to_utf8(job.folder / "frame_%06d.png")});
    } else {
        // (Raw RGB frames, one after another, through its input.)
        a.insert(a.end(), {"-f", "rawvideo", "-pix_fmt", "rgb24", "-s", std::to_string(job.width) + "x" + std::to_string(job.height),
                           "-framerate", std::to_string(job.fps), "-i", "pipe:0"});
    }
    if (sound) a.insert(a.end(), {"-i", path_to_utf8(job.folder / k_soundtrack_file)});
    a.insert(a.end(), {"-map", "0:v:0"});
    if (sound) a.insert(a.end(), {"-map", "1:a:0"});
    // The frames are sRGB: converted with BT.709's matrix to limited range, and the file says so
    // (players otherwise guess, often BT.601: colours shifted).
    a.insert(a.end(), {"-frames:v", std::to_string(frames), "-vf", "scale=out_color_matrix=bt709:out_range=tv", "-c:v", "libx264",
                       "-preset", "medium", "-crf", "18", "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries",
                       "bt709", "-color_trc", "iec61966-2-1", "-color_range", "tv", "-r", std::to_string(job.fps)});
    if (sound) a.insert(a.end(), {"-c:a", "aac", "-b:a", "192k"});
    a.insert(a.end(), {"-movflags", "+faststart", path_to_utf8(video)});
    return a;
}

std::vector<SoundtrackVoice> soundtrack_voices(const world::Cutscene& c, const world::Scene& scene, double from, double to,
                                               const SoundtrackSource& source, u32* missing) {
    // (Where an entity a camera key looks at is at `t`: on its track, else where the scene has it.)
    const CutsceneLookTargets looks(scene, DrawnPoseMaps{}, nullptr, &c);
    std::vector<SoundtrackVoice> out;
    out.reserve(c.sounds.size());
    u32 not_here = 0;
    for (const world::SoundEvent& e : c.sounds) {
        // (One made before `from` is heard too if it still sounds then: from its middle.)
        if (!(e.t < to) || !std::isfinite(e.t)) continue;
        const bool before = e.t < from;
        std::shared_ptr<const audio::Sound> sound = source.sound ? source.sound(e.sound) : nullptr;
        if (sound == nullptr || sound->samples.empty()) {
            if (!before) ++not_here;
            continue;
        }
        DVec3 at = e.at;
        float gain = e.loudness;
        float rate = e.rate > 0.0f ? e.rate : 1.0f;
        if (e.entity != 0) {
            // Said by an entity (as speak): from its mouth, where the cutscene's track has it then.
            const world::Entity* who = scene.find(e.entity);
            if (who == nullptr) {
                if (!before) ++not_here;
                continue;
            }
            world::TrackPose pose{who->transform.position, who->transform.rotation, who->transform.scale};
            for (const world::EntityTrack& track : c.tracks) {
                if (track.entity == e.entity && !track.keys.empty()) world::sample_track(track, e.t, pose);
            }
            float grown = source.size ? source.size(e.entity) : 1.0f;
            if (!(grown > 0.0f) || !std::isfinite(grown)) grown = 1.0f;
            const float tall = std::fabs(pose.scale.y) * grown;
            const Vec3 up = rotate(pose.rotation, Vec3{0.0f, 1.55f * (std::isfinite(tall) ? tall : 1.0f), 0.0f});
            at = pose.position + DVec3{up.x, up.y, up.z};
            gain *= AudioState::voice_gain(grown);
            if (!(e.rate > 0.0f)) rate = AudioState::voice_rate(grown, source.voice_pitch);
        }
        // Heard where the cutscene's camera is when it is made (none: the view as the export started).
        DVec3 listener = source.listener;
        float yaw = source.listener_yaw;
        if (!c.camera.empty()) {
            const world::CameraPose p = world::sample_camera(c, e.t, &looks);
            listener = p.position;
            yaw = p.yaw_degrees;
        }
        const DVec3 to_source = at - listener;
        const double d = length(to_source);
        if (!std::isfinite(d)) continue;
        const double delay = d / audio::k_speed_of_sound;
        if (delay > audio::k_max_delay) continue; // (as the mixer: later is not played)
        const float played_rate = std::clamp(std::isfinite(rate) ? rate : 1.0f, audio::k_min_rate, audio::k_max_rate);
        const double start = e.t + delay - from;
        // (Made before `from` and over by then: not heard.)
        if (start + sound->seconds() / static_cast<double>(played_rate) <= 0.0) continue;
        const float g = gain * audio::distance_gain(d);
        audio::Pan pan;
        if (d > 1e-6) {
            const DVec3 dir = to_source / d;
            pan = audio::pan_of(Vec3{static_cast<float>(dir.x), static_cast<float>(dir.y), static_cast<float>(dir.z)},
                                AudioState::right_of(yaw));
        }
        SoundtrackVoice v;
        v.sound = std::move(sound);
        v.start = start;
        v.rate = played_rate;
        v.left = pan.left * g;
        v.right = pan.right * g;
        out.push_back(std::move(v));
    }
    std::stable_sort(out.begin(), out.end(), [](const SoundtrackVoice& a, const SoundtrackVoice& b) { return a.start < b.start; });
    if (missing != nullptr) *missing = not_here;
    return out;
}

void mix_soundtrack(std::span<const SoundtrackVoice> voices, u64 first, u32 count, float* out) {
    const double hz = static_cast<double>(audio::k_sample_rate);
    const i64 from = static_cast<i64>(first), to = from + static_cast<i64>(count);
    for (const SoundtrackVoice& v : voices) {
        if (v.sound == nullptr) continue;
        const std::vector<float>& s = v.sound->samples;
        const i64 n = static_cast<i64>(s.size());
        if (n == 0 || !(v.rate > 0.0f) || !std::isfinite(v.start)) continue;
        // It starts at frame s0 + phi (phi in [0, 1)); frame F reads it at (F - s0 - phi) x rate: the
        // same for a frame whatever block it is mixed in.
        const double start = v.start * hz;
        if (start >= static_cast<double>(to)) break; // (sorted by start: the rest start later)
        const double whole = std::floor(start);
        const i64 s0 = static_cast<i64>(whole);
        const double phi = start - whole;
        const float* samples = s.data();
        if (v.rate == 1.0f) {
            // As made (most sounds): sample i, and the same share of the next for every frame.
            const i64 late = phi > 0.0 ? 1 : 0;
            const float f = phi > 0.0 ? static_cast<float>(1.0 - phi) : 0.0f;
            const i64 f0 = std::max(from, s0 + late), f1 = std::min(to, s0 + n + late);
            for (i64 F = f0; F < f1; ++F) {
                const i64 i = F - s0 - late;
                const float a = samples[i];
                const float b = i + 1 < n ? samples[i + 1] : 0.0f;
                const float x = a + (b - a) * f;
                const usize k = static_cast<usize>(F - from);
                out[2 * k] += x * v.left;
                out[2 * k + 1] += x * v.right;
            }
            continue;
        }
        const double step = static_cast<double>(v.rate);
        const double end = start + static_cast<double>(n) / step;
        if (end <= static_cast<double>(from)) continue;
        const i64 f0 = std::max(from, static_cast<i64>(std::ceil(start)));
        const i64 f1 = std::min(to, static_cast<i64>(std::ceil(end)));
        for (i64 F = f0; F < f1; ++F) {
            const double pos = (static_cast<double>(F - s0) - phi) * step;
            if (pos < 0.0) continue;
            const i64 i = static_cast<i64>(pos);
            if (i >= n) break;
            const float f = static_cast<float>(pos - static_cast<double>(i));
            const float a = samples[i];
            const float b = i + 1 < n ? samples[i + 1] : 0.0f;
            const float x = a + (b - a) * f;
            const usize k = static_cast<usize>(F - from);
            out[2 * k] += x * v.left;
            out[2 * k + 1] += x * v.right;
        }
    }
}

float soft_limit(float x) {
    constexpr float knee = k_soft_limit_knee, room = 1.0f - k_soft_limit_knee;
    const float size = std::fabs(x);
    if (!(size > knee)) return std::isfinite(x) ? x : 0.0f; // (as it is; no number: silence)
    // Above the knee: knee + room * tanh(over / room), the same slope (1) at the knee, never past 1.
    const float bent = knee + room * std::tanh((size - knee) / room);
    return x < 0.0f ? -bent : bent;
}

std::string write_soundtrack(const fs::path& path, std::span<const SoundtrackVoice> voices, u64 frames, const std::atomic<bool>* stop) {
    if (std::string link = link_at(path); !link.empty()) return link;
    std::ofstream file(path, std::ios::binary);
    if (!file) return "could not make " + path_to_utf8(path);
    frames = std::min<u64>(frames, audio::wav_most_frames(2));
    const std::vector<u8> header = audio::wav_header(static_cast<u32>(frames * 4), 2);
    file.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    constexpr u32 k_block = audio::k_sample_rate; // a second at a time
    std::vector<float> block(2 * static_cast<usize>(k_block));
    std::vector<u8> bytes;
    bytes.reserve(4 * static_cast<usize>(k_block));
    for (u64 at = 0; at < frames; at += k_block) {
        if (stop != nullptr && stop->load(std::memory_order_acquire)) return "stopped";
        const u32 n = static_cast<u32>(std::min<u64>(k_block, frames - at));
        std::fill(block.begin(), block.begin() + 2 * static_cast<std::ptrdiff_t>(n), 0.0f);
        mix_soundtrack(voices, at, n, block.data());
        for (u32 i = 0; i < 2 * n; ++i) block[i] = soft_limit(block[i]);
        bytes.clear();
        audio::append_pcm16(bytes, std::span<const float>(block.data(), 2 * static_cast<usize>(n)));
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!file) break;
    }
    file.close();
    if (!file) return "could not write " + path_to_utf8(path) + " (is the disk full?)";
    return {};
}

const char* CutsceneExport::to_string(Phase phase) {
    switch (phase) {
    case Phase::idle: return "idle";
    case Phase::frames: return "frames";
    case Phase::finishing: return "finishing";
    case Phase::done: return "done";
    case Phase::failed: return "failed";
    case Phase::cancelled: return "cancelled";
    }
    return "idle";
}

const char* CutsceneExport::to_string(Video video) {
    switch (video) {
    case Video::not_yet: return "not_yet";
    case Video::missing: return "no_ffmpeg";
    case Video::running: return "running";
    case Video::made: return "made";
    case Video::failed: return "failed";
    case Video::off: return "off";
    }
    return "not_yet";
}

namespace {

// A frame's RGBA pixels made RGB in place (alpha dropped: what the scene leaves there is no
// transparency). The RGB bytes are the first three quarters.
usize pack_rgb(std::vector<u8>& pixels) {
    const usize n = pixels.size() / 4;
    u8* d = pixels.data();
    for (usize p = 0; p < n; ++p) { // (forward: each pixel's three bytes land at or before where it was read)
        d[3 * p] = d[4 * p];
        d[3 * p + 1] = d[4 * p + 1];
        d[3 * p + 2] = d[4 * p + 2];
    }
    return n * 3;
}

// A frame buffer given back when the job holding it ends, however it ends.
struct SlotFreed {
    std::atomic<bool>& busy;
    explicit SlotFreed(std::atomic<bool>& b) : busy(b) {}
    SlotFreed(const SlotFreed&) = delete;
    SlotFreed& operator=(const SlotFreed&) = delete;
    ~SlotFreed() { busy.store(false, std::memory_order_release); }
};

} // namespace

CutsceneExport::CutsceneExport() : m_jobs(std::make_unique<JobSystem>(k_workers)) {}

CutsceneExport::~CutsceneExport() {
    stop_workers();
    m_jobs.reset(); // (what is queued runs, stopped: it writes nothing more; ffmpeg is killed)
}

fs::path CutsceneExport::ffmpeg() const { return find_ffmpeg ? find_ffmpeg() : platform::find_on_path("ffmpeg"); }

std::string CutsceneExport::start(ExportJob next, ExportFrames& source) {
    if (running()) return "an export is under way (cancel_export stops it)";
    if (const std::string bad = check_export_size(next.width, next.height); !bad.empty()) return bad;
    if (std::find(k_export_frame_rates.begin(), k_export_frame_rates.end(), next.fps) == k_export_frame_rates.end()) {
        return "fps must be 24, 30 or 60";
    }
    if (!next.png && (!next.video || next.ffmpeg.empty())) {
        return "frames \"none\" pipes them to ffmpeg: it needs video and ffmpeg on PATH (frames \"png\" keeps them)";
    }
    if (!std::isfinite(next.preroll) || next.preroll < 0.0 || next.preroll > k_export_most_preroll) {
        return "preroll must be from 0 to 10 seconds";
    }
    if (!source.begin(next.width, next.height)) return "the frames cannot be drawn (the image to draw them into could not be made)";
    m_job = std::move(next);
    m_source = &source;
    m_frames = export_frame_count(m_job.from, m_job.to, m_job.fps);
    m_captured = m_taken = m_waits = m_world_waits = 0;
    m_settle_waits = m_settle_gave_up = m_prerolled = 0;
    m_preroll_frames = static_cast<u64>(std::llround(m_job.preroll * static_cast<double>(m_job.fps)));
    m_world_waited = 0;
    m_settled = 0;
    m_settle_least = 0;
    m_settle_flat = m_settle_stalls = 0;
    m_settle_stuck = 0;
    m_world_arriving = true; // (the first frame waits to hear whether the world at `from` is in)
    m_held_now = m_held_last = false;
    m_preroll_frame = false;
    m_drawn_not_captured = false;
    m_stepped = true; // (the first frame is where the cutscene was played from)
    m_capturing = false;
    m_frames_ended = false;
    m_cancelled = false;
    m_video_submitted = false;
    m_written.store(0, std::memory_order_release);
    m_sound_done.store(false, std::memory_order_release);
    m_stop.store(false, std::memory_order_release);
    m_failed.store(false, std::memory_order_release);
    m_prepared.store(false, std::memory_order_release);
    m_video_result.store(static_cast<u8>(Video::failed), std::memory_order_release); // (until its job says otherwise)
    {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        m_error.clear();
    }
    m_error_shown.clear();
    for (Slot& slot : m_slots) slot.busy.store(false, std::memory_order_release); // (none of its jobs runs now)
    m_video_state = Video::not_yet;
    m_phase = Phase::frames;
    if (m_job.png) {
        // The folder readied, then the sound track, on a worker meanwhile.
        m_jobs->submit(m_work, [this] {
            guarded("the sound track", [this] {
                prepare();
                // (As long as the frames are: a whole number of samples a frame.)
                const u64 sound_frames = m_frames * (audio::k_sample_rate / m_job.fps);
                const std::string why = write_soundtrack(m_job.folder / k_soundtrack_file, m_job.voices, sound_frames, &m_stop);
                if (why.empty()) {
                    m_sound_done.store(true, std::memory_order_release);
                } else if (!m_stop.load(std::memory_order_acquire)) {
                    worker_failed("the sound track: " + why);
                }
            });
        });
    } else {
        // ffmpeg fed the frames as they come (after the sound): one job the whole way.
        m_video_submitted = true;
        m_video_state = Video::running;
        m_jobs->submit(m_video, [this] { guarded("ffmpeg", [this] { feed_ffmpeg(); }); });
    }
    return {};
}

void CutsceneExport::worker_failed(std::string why) {
    {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        if (m_error.empty()) m_error = std::move(why);
    }
    m_failed.store(true, std::memory_order_release);
    stop_workers();
}

void CutsceneExport::stop_workers() {
    m_stop.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_feed_mutex); // (the feeder woken, not left to its next look)
    }
    m_feed.notify_all();
    // (A write ffmpeg no longer takes, while it runs on, ends when it is killed; one started after
    // this sees `m_stop` set.)
    std::lock_guard<std::mutex> lock(m_ffmpeg_mutex);
    if (m_ffmpeg != nullptr) m_ffmpeg->kill();
}

void CutsceneExport::guarded(const char* what, const std::function<void()>& body) {
    try {
        body();
    } catch (const std::exception& e) {
        worker_failed(std::string(what) + ": " + e.what());
    } catch (...) {
        worker_failed(std::string(what) + ": failed");
    }
}

void CutsceneExport::prepare() {
    (void)clear_export_frames(m_job.folder);
    std::error_code ec;
    const fs::path part = video_part_path();
    if (fs::is_regular_file(fs::symlink_status(part, ec))) fs::remove(part, ec); // (one a killed run left)
    m_prepared.store(true, std::memory_order_release);
}

void CutsceneExport::feed_ffmpeg() {
    if (m_stop.load(std::memory_order_acquire)) return; // (cancelled before it ran: nothing touched)
    prepare();
    // The sound first, whole (ffmpeg reads it as it reads the frames).
    const u64 sound_frames = m_frames * (audio::k_sample_rate / m_job.fps);
    const std::string why = write_soundtrack(m_job.folder / k_soundtrack_file, m_job.voices, sound_frames, &m_stop);
    if (!why.empty()) {
        if (!m_stop.load(std::memory_order_acquire)) worker_failed("the sound track: " + why);
        return;
    }
    m_sound_done.store(true, std::memory_order_release);
    const fs::path part = video_part_path(), log = m_job.folder / "ffmpeg.log";
    for (const fs::path& file : {part, log}) {
        if (std::string link = link_at(file); !link.empty()) {
            worker_failed(std::move(link));
            return;
        }
    }
    platform::Process ffmpeg;
    if (const std::string error = ffmpeg.start(m_job.ffmpeg, ffmpeg_arguments(m_job, m_frames, true, part), log, true); !error.empty()) {
        worker_failed("ffmpeg could not be run: " + error);
        return;
    }
    // Where stop_workers can kill it (from the main thread) until it is waited for. (`m_stop` set
    // before this: the loop below sees it.)
    struct Reachable {
        CutsceneExport& e;
        Reachable(CutsceneExport& x, platform::Process& p) : e(x) {
            std::lock_guard<std::mutex> lock(e.m_ffmpeg_mutex);
            e.m_ffmpeg = &p;
        }
        Reachable(const Reachable&) = delete;
        Reachable& operator=(const Reachable&) = delete;
        ~Reachable() {
            std::lock_guard<std::mutex> lock(e.m_ffmpeg_mutex);
            e.m_ffmpeg = nullptr;
        }
    };
    const Reachable reachable(*this, ffmpeg);
    bool complete = true;
    for (u64 frame = 0; frame < m_frames; ++frame) {
        Slot& slot = m_slots[frame % k_frames_in_flight];
        {
            std::unique_lock<std::mutex> lock(m_feed_mutex);
            while (!slot.busy.load(std::memory_order_acquire) && !m_stop.load(std::memory_order_acquire)) {
                m_feed.wait_for(lock, std::chrono::milliseconds(20));
            }
        }
        if (m_stop.load(std::memory_order_acquire)) {
            complete = false;
            break;
        }
        bool fed = false;
        {
            const SlotFreed freed{slot.busy};
            const usize bytes = pack_rgb(slot.pixels);
            fed = ffmpeg.write(std::span<const u8>(slot.pixels.data(), bytes), &m_stop);
        }
        if (!fed) {
            complete = false; // (it stopped reading: its exit code, below, says more)
            break;
        }
        m_written.fetch_add(1, std::memory_order_acq_rel);
    }
    const platform::ProcessResult r = ffmpeg.wait(&m_stop);
    m_video_result.store(static_cast<u8>(video_ended(r, complete)), std::memory_order_release);
}

CutsceneExport::Video CutsceneExport::video_ended(const platform::ProcessResult& r, bool complete) {
    Video result = Video::failed;
    if (!r.started) {
        worker_failed("ffmpeg could not be run: " + r.error);
    } else if (r.stopped || m_stop.load(std::memory_order_acquire)) {
        // (Cancelled, or failed elsewhere: that is the error.)
    } else if (!r.error.empty()) {
        worker_failed("ffmpeg: " + r.error);
    } else if (r.exit_code != 0) {
        worker_failed("ffmpeg failed (exit code " + std::to_string(r.exit_code) + "): its output is in ffmpeg.log");
    } else if (!complete) {
        worker_failed("ffmpeg stopped reading the frames before the last: its output is in ffmpeg.log");
    } else {
        std::error_code ec;
        fs::rename(video_part_path(), video_path(), ec); // (a link at the name is replaced, not written through)
        if (ec) {
            worker_failed("the video could not be named " + path_to_utf8(video_path()) + ": " + ec.message());
        } else {
            result = Video::made;
        }
    }
    if (result != Video::made) {
        std::error_code ec;
        fs::remove(video_part_path(), ec); // (no half-made video left)
    }
    return result;
}

void CutsceneExport::end_frames() {
    m_capturing = false;
    if (m_phase == Phase::frames) m_phase = Phase::finishing;
    release_source(); // (now when stopped or nothing is in flight; else once the readbacks are read)
}

void CutsceneExport::release_source() {
    if (m_frames_ended || m_phase == Phase::frames) return;
    if (!m_stop.load(std::memory_order_acquire) && m_source != nullptr && m_taken < m_captured) return;
    // (Stopped with readbacks in flight: dropped; the device frees their buffers once the GPU is done.)
    if (m_source != nullptr) m_source->end();
    m_frames_ended = true;
}

void CutsceneExport::collect(bool wait) {
    if (m_source == nullptr || m_frames_ended) return;
    while (m_taken < m_captured && !m_stop.load(std::memory_order_acquire)) {
        const u32 slot = static_cast<u32>(m_taken % k_frames_in_flight);
        Slot& s = m_slots[slot];
        if (s.busy.load(std::memory_order_acquire)) return; // (the workers behind: it waits on the GPU side)
        const ExportFrames::Read read = m_source->read(s.pixels, wait);
        if (read == ExportFrames::Read::pending) return; // (the GPU not done with it: a later frame)
        const usize bytes = static_cast<usize>(m_job.width) * m_job.height * 4;
        if (read != ExportFrames::Read::ready || s.pixels.size() != bytes) {
            worker_failed("frame " + std::to_string(m_taken) + " could not be read back from the GPU");
            return;
        }
        hand_over(slot);
    }
}

void CutsceneExport::hand_over(u32 slot) {
    Slot& s = m_slots[slot];
    {
        std::lock_guard<std::mutex> lock(m_feed_mutex);
        s.busy.store(true, std::memory_order_release);
    }
    m_feed.notify_one(); // (piped: the feeder takes it)
    const u64 frame = m_taken++;
    if (!m_job.png) return;
    m_jobs->submit(m_work, [this, slot, frame] {
        Slot& buffer = m_slots[slot];
        const SlotFreed freed{buffer.busy};
        guarded("a frame", [&] {
            if (m_stop.load(std::memory_order_acquire)) return;
            const usize rgb = pack_rgb(buffer.pixels);
            const std::string png = encode_png_rgb(m_job.width, m_job.height, std::span<const u8>(buffer.pixels.data(), rgb));
            const fs::path path = m_job.folder / export_frame_name(frame);
            if (std::string link = link_at(path); !link.empty()) {
                worker_failed(std::move(link));
                return;
            }
            bool ok = !png.empty();
            if (ok) {
                std::ofstream file(path, std::ios::binary);
                file.write(png.data(), static_cast<std::streamsize>(png.size()));
                file.close();
                ok = static_cast<bool>(file);
            }
            if (ok) {
                m_written.fetch_add(1, std::memory_order_acq_rel);
            } else {
                worker_failed("could not write " + path_to_utf8(path) + (png.empty() ? " (not encoded)" : " (is the disk full?)"));
            }
        });
    });
}

std::optional<double> CutsceneExport::begin_frame(CutsceneState& cutscenes) {
    poll();
    m_capturing = false;
    m_preroll_frame = false;
    m_drawn_not_captured = false;
    m_held_last = m_held_now;
    m_held_now = false;
    if (m_phase != Phase::frames) return std::nullopt;
    const bool ours = cutscenes.playing() && cutscenes.serial() == m_job.serial;
    if (m_stop.load(std::memory_order_acquire) || m_captured >= m_frames || !ours) {
        if (!ours && m_captured < m_frames && !m_stop.load(std::memory_order_acquire)) {
            worker_failed("the cutscene stopped before every frame was taken (stop_cutscene, play_cutscene or another scene)");
        }
        if (ours) cutscenes.cancel(); // (its frames all captured: the view handed back by the caller's apply_camera)
        end_frames();
        poll();
        return std::nullopt;
    }
    if (m_prerolled < m_preroll_frames) {
        if (m_world_arriving && m_world_waited < k_export_most_world_waits) {
            // The world at `from` still coming in (the camera cut there): nothing steps until it is,
            // drawn (what the renderer streams goes on), not captured.
            ++m_world_waited;
            ++m_world_waits;
            m_drawn_not_captured = true;
            m_held_now = true;
            return 0.0;
        }
        // Before frame 0: the game a frame on, the cutscene held at `from` (preroll_frame: nothing
        // fired, its camera and tracks where `from` has them), drawn but not captured.
        if (++m_prerolled == m_preroll_frames) m_world_waited = 0; // (frame 0 waits by its own count)
        m_preroll_frame = true;
        m_drawn_not_captured = true;
        return 1.0 / static_cast<double>(m_job.fps);
    }
    if (!m_stepped) {
        // Time moves on to this frame's (exactly: from the frame before's), the game's with it. It is
        // drawn on a frame after, once the world round a camera cut is in.
        m_stepped = true;
        m_world_waited = 0;
        m_settled = 0;
        m_settle_flat = 0;
        // (Its time less the cutscene's, which is the frame before's exactly: the difference of two
        // doubles within a factor of two is exact, so the sum lands on this frame's time exactly, with
        // nothing gathered over thousands of frames.)
        return std::max(0.0, export_frame_time(m_job.from, m_job.fps, m_captured) - cutscenes.time());
    }
    if (!m_prepared.load(std::memory_order_acquire) || m_captured - m_taken >= k_readbacks_in_flight) {
        // (The folder being readied, or every readback in flight (the GPU or the workers behind): held
        // still until one is read.)
        ++m_waits;
        return 0.0;
    }
    // The events its step passed all run first (32 a frame): what they start shows in it.
    if (!cutscenes.fired().empty()) return 0.0;
    // Drawn only at its time exactly: moved by anything but the export (a frame's real seconds, a
    // command), it would be another frame than the one named, its events fired live.
    const double due = export_frame_time(m_job.from, m_job.fps, m_captured);
    if (cutscenes.time() != due) {
        char why[200];
        std::snprintf(why, sizeof(why), "the cutscene's time was moved by something other than the export (frame %llu is at %.6f s; it was at %.6f s)",
                      static_cast<unsigned long long>(m_captured), due, cutscenes.time());
        worker_failed(why);
        cutscenes.cancel();
        end_frames();
        poll();
        return std::nullopt;
    }
    m_capturing = true;
    return 0.0;
}

void CutsceneExport::hold_for_world(bool world_arriving) {
    m_world_arriving = world_arriving; // (every frame: the pre-roll waits on it at the next begin_frame)
    if (world_arriving) { // (a cut: what was stuck before says nothing here)
        m_settle_stuck = 0;
        m_settle_stalls = 0;
    }
    if (!m_capturing || !world_arriving || m_world_waited >= k_export_most_world_waits) return;
    m_capturing = false;
    ++m_world_waited;
    ++m_world_waits;
}

void CutsceneExport::settle(u64 busy) {
    if (!settling()) return;
    const auto hold = [&] {
        m_capturing = false;
        m_drawn_not_captured = true; // (drawn: what the renderer streams goes on)
        m_held_now = true;
        ++m_settled;
        ++m_settle_waits;
    };
    m_settle_stuck = std::min(m_settle_stuck, busy); // (some of what was stuck came in after all)
    const u64 above = busy - m_settle_stuck;
    if (m_settled == 0) {
        // Its first look since its step: drawn once first, as the renderer's counts (voxel light,
        // textures changing) are of the frame drawn before, another view.
        m_settle_least = std::numeric_limits<u64>::max(); // (the counts after it are this view's)
        m_settle_flat = 0;
        hold();
        return;
    }
    if (above == 0) {
        m_settle_stalls = 0; // (settled: taken)
        return;
    }
    if (above < m_settle_least) {
        m_settle_least = above;
        m_settle_flat = 0;
    } else {
        ++m_settle_flat;
    }
    if (m_settled >= k_export_most_settle_waits || m_settle_flat >= k_export_settle_stall_frames) {
        // Not coming in (stalled, or too long): taken as it is. A few frames in a row so, and what is
        // left counts as stuck: the frames after settle only on what is more than it.
        ++m_settle_gave_up;
        if (++m_settle_stalls >= k_export_settle_stuck_frames) {
            m_settle_stuck = busy;
            m_settle_stalls = 0;
        }
        return;
    }
    hold();
}

void CutsceneExport::frame_drawn() {
    if (!m_capturing || m_phase != Phase::frames || m_source == nullptr) return;
    m_capturing = false;
    if (!m_source->capture()) {
        worker_failed("frame " + std::to_string(m_captured) + " could not be copied to be read back from the GPU");
        return;
    }
    ++m_captured;
    m_stepped = false;
}

void CutsceneExport::cancel(CutsceneState* cutscenes) {
    if (!running()) return;
    m_cancelled = true;
    stop_workers();
    stop_frames(cutscenes);
}

void CutsceneExport::fail(std::string why, CutsceneState* cutscenes) {
    if (!taking_frames()) return;
    worker_failed(std::move(why));
    stop_frames(cutscenes);
}

void CutsceneExport::stop_frames(CutsceneState* cutscenes) {
    if (m_phase == Phase::frames && cutscenes != nullptr && cutscenes->playing() && cutscenes->serial() == m_job.serial) {
        cutscenes->cancel();
    }
    end_frames();
    poll();
}

void CutsceneExport::poll() {
    collect(false);
    release_source();
    if (m_failed.load(std::memory_order_acquire) && m_error_shown.empty()) {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        m_error_shown = m_error;
    }
    // (The frames still read back after the last was captured are handed over first.)
    if (m_phase != Phase::finishing || !m_frames_ended || !m_work.done()) return;
    const bool stopped = m_stop.load(std::memory_order_acquire);
    if (!m_video_submitted) {
        m_video_submitted = true;
        if (!m_job.video) {
            m_video_state = Video::off;
        } else if (!stopped) {
            // The PNGs and the sound all written: ffmpeg makes the video of them.
            m_video_state = Video::running;
            m_jobs->submit(m_video, [this] {
                guarded("ffmpeg", [this] {
                    if (m_job.ffmpeg.empty()) {
                        m_video_result.store(static_cast<u8>(Video::missing), std::memory_order_release);
                        return;
                    }
                    const fs::path part = video_part_path(), log = m_job.folder / "ffmpeg.log";
                    for (const fs::path& file : {part, log}) {
                        if (std::string link = link_at(file); !link.empty()) {
                            worker_failed(std::move(link));
                            return;
                        }
                    }
                    const std::vector<std::string> args =
                        ffmpeg_arguments(m_job, m_frames, m_sound_done.load(std::memory_order_acquire), part);
                    const platform::ProcessResult r = platform::run_process(m_job.ffmpeg, args, log, &m_stop);
                    m_video_result.store(static_cast<u8>(video_ended(r, true)), std::memory_order_release);
                });
            });
            return;
        }
    }
    if (!m_video.done()) return;
    if (m_video_state == Video::running) m_video_state = static_cast<Video>(m_video_result.load(std::memory_order_acquire));
    if (m_failed.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        m_error_shown = m_error;
    }
    m_phase = m_cancelled ? Phase::cancelled : stopped || m_failed.load(std::memory_order_acquire) ? Phase::failed : Phase::done;
    // (Its frame buffers let go: an 8K export's would hold 400 MB for nothing. The workers are done with them.)
    // (Piped frames not fed when it stopped are given back too.)
    for (Slot& slot : m_slots) {
        std::vector<u8>().swap(slot.pixels);
        slot.busy.store(false, std::memory_order_release);
    }
}

void CutsceneExport::finish() {
    // The readbacks in flight waited for and read as the workers free buffers.
    while (m_phase == Phase::finishing && !m_frames_ended && !m_stop.load(std::memory_order_acquire)) {
        collect(true);
        release_source();
        if (!m_frames_ended) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    m_jobs->wait(m_work);
    poll();
    m_jobs->wait(m_video);
    poll();
}

u32 CutsceneExport::held() const {
    u32 n = 0;
    for (const Slot& s : m_slots) n += s.busy.load(std::memory_order_acquire) ? 1u : 0u;
    return n;
}

usize CutsceneExport::held_bytes() const {
    usize n = 0;
    for (const Slot& s : m_slots) n += s.pixels.capacity();
    return n;
}

bool GpuExportFrames::begin(u32 width, u32 height) {
    end();
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = rhi::Format::rgba8_srgb;
    desc.usage = rhi::TextureUsage::render_target;
    desc.name = "cutscene export";
    m_target = m_device.create_texture(desc);
    if (!m_target.valid() || !m_readbacks.create(m_device, desc.format, width, height, k_export_readbacks)) {
        end();
        return false;
    }
    return true;
}

bool GpuExportFrames::capture() {
    if (list == nullptr || !m_target.valid()) return false;
    return m_readbacks.begin(*list, m_target) != 0;
}

ExportFrames::Read GpuExportFrames::read(std::vector<u8>& pixels, bool wait) {
    const u64 oldest = m_readbacks.oldest();
    if (oldest == 0) return Read::failed;
    using Status = rhi::TextureReadbacks::Status;
    const Status status = wait ? m_readbacks.finish(oldest, pixels) : m_readbacks.try_finish(oldest, pixels);
    return status == Status::ready ? Read::ready : status == Status::pending ? Read::pending : Read::failed;
}

void GpuExportFrames::end() {
    m_readbacks.release(); // (the device frees them once the GPU is done: safe with copies in flight)
    if (m_target.valid()) m_device.destroy(m_target);
    m_target = {};
}

fs::path CutsceneExport::video_path() const { return m_job.folder / (export_file_stem(m_job.cutscene) + ".mp4"); }

fs::path CutsceneExport::video_part_path() const { return m_job.folder / (export_file_stem(m_job.cutscene) + ".part.mp4"); }

} // namespace giant::editor
