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
#include <cmath>
#include <cstdio>
#include <fstream>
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

std::vector<std::string> ffmpeg_arguments(const fs::path& folder, u32 fps, u64 frames, bool sound, const fs::path& video) {
    std::vector<std::string> a = {"-hide_banner", "-nostdin", "-y", "-loglevel", "warning",
                                  "-framerate", std::to_string(fps), "-start_number", "0",
                                  "-i", path_to_utf8(folder / "frame_%06d.png")};
    if (sound) {
        a.insert(a.end(), {"-i", path_to_utf8(folder / k_soundtrack_file)});
    }
    a.insert(a.end(), {"-map", "0:v:0"});
    if (sound) a.insert(a.end(), {"-map", "1:a:0"});
    a.insert(a.end(), {"-frames:v", std::to_string(frames), "-c:v", "libx264", "-preset", "medium", "-crf", "18",
                       "-pix_fmt", "yuv420p", "-r", std::to_string(fps)});
    if (sound) a.insert(a.end(), {"-c:a", "aac", "-b:a", "192k"});
    a.insert(a.end(), {"-movflags", "+faststart", path_to_utf8(video)});
    return a;
}

std::vector<SoundtrackVoice> soundtrack_voices(const world::Cutscene& c, const world::Scene& scene, double from, double to,
                                               const SoundtrackSource& source, u32* missing) {
    std::vector<SoundtrackVoice> out;
    out.reserve(c.sounds.size());
    u32 not_here = 0;
    for (const world::SoundEvent& e : c.sounds) {
        if (!(e.t >= from && e.t < to)) continue;
        std::shared_ptr<const audio::Sound> sound = source.sound ? source.sound(e.sound) : nullptr;
        if (sound == nullptr || sound->samples.empty()) {
            ++not_here;
            continue;
        }
        DVec3 at = e.at;
        float gain = e.loudness;
        float rate = e.rate > 0.0f ? e.rate : 1.0f;
        if (e.entity != 0) {
            // Said by an entity (as speak): from its mouth, where the cutscene's track has it then.
            const world::Entity* who = scene.find(e.entity);
            if (who == nullptr) {
                ++not_here;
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
            const world::CameraPose p = world::sample_camera(c.camera, e.t);
            listener = p.position;
            yaw = p.yaw_degrees;
        }
        const DVec3 to_source = at - listener;
        const double d = length(to_source);
        if (!std::isfinite(d)) continue;
        const double delay = d / audio::k_speed_of_sound;
        if (delay > audio::k_max_delay) continue; // (as the mixer: later is not played)
        const float g = gain * audio::distance_gain(d);
        audio::Pan pan;
        if (d > 1e-6) {
            const DVec3 dir = to_source / d;
            pan = audio::pan_of(Vec3{static_cast<float>(dir.x), static_cast<float>(dir.y), static_cast<float>(dir.z)},
                                AudioState::right_of(yaw));
        }
        SoundtrackVoice v;
        v.sound = std::move(sound);
        v.start = e.t + delay - from;
        v.rate = std::clamp(std::isfinite(rate) ? rate : 1.0f, audio::k_min_rate, audio::k_max_rate);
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

std::string write_soundtrack(const fs::path& path, std::span<const SoundtrackVoice> voices, u64 frames, const std::atomic<bool>* stop) {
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

CutsceneExport::CutsceneExport() : m_jobs(std::make_unique<JobSystem>(k_workers)) {}

CutsceneExport::~CutsceneExport() {
    m_stop.store(true, std::memory_order_release);
    m_jobs.reset(); // (what is queued runs, stopped: it writes nothing more; ffmpeg is killed)
}

std::string CutsceneExport::start(ExportJob next, ExportFrames& source) {
    if (running()) return "an export is under way (cancel_export stops it)";
    if (const std::string bad = check_export_size(next.width, next.height); !bad.empty()) return bad;
    if (std::find(k_export_frame_rates.begin(), k_export_frame_rates.end(), next.fps) == k_export_frame_rates.end()) {
        return "fps must be 24, 30 or 60";
    }
    if (!source.begin(next.width, next.height)) return "the frames cannot be drawn (the image to draw them into could not be made)";
    m_job = std::move(next);
    m_source = &source;
    m_frames = export_frame_count(m_job.from, m_job.to, m_job.fps);
    m_taken = m_waits = m_world_waits = 0;
    m_world_waited = 0;
    m_stepped = true; // (the first frame is where the cutscene was played from)
    m_capturing = false;
    m_frames_ended = false;
    m_cancelled = false;
    m_video_submitted = false;
    m_written.store(0, std::memory_order_release);
    m_sound_done.store(false, std::memory_order_release);
    m_stop.store(false, std::memory_order_release);
    m_failed.store(false, std::memory_order_release);
    m_video_result.store(static_cast<u8>(Video::not_yet), std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        m_error.clear();
    }
    m_error_shown.clear();
    m_video_state = Video::not_yet;
    m_phase = Phase::frames;
    // The sound track, on a worker meanwhile: as long as the frames are (a whole number of samples a frame).
    const u64 sound_frames = m_frames * (audio::k_sample_rate / m_job.fps);
    m_jobs->submit(m_work, [this, sound_frames] {
        const std::string why = write_soundtrack(m_job.folder / k_soundtrack_file, m_job.voices, sound_frames, &m_stop);
        if (why.empty()) {
            m_sound_done.store(true, std::memory_order_release);
        } else if (!m_stop.load(std::memory_order_acquire)) {
            worker_failed("the sound track: " + why);
        }
    });
    return {};
}

void CutsceneExport::worker_failed(std::string why) {
    {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        if (m_error.empty()) m_error = std::move(why);
    }
    m_failed.store(true, std::memory_order_release);
    m_stop.store(true, std::memory_order_release);
}

void CutsceneExport::end_frames() {
    m_capturing = false;
    if (!m_frames_ended && m_source != nullptr) m_source->end();
    m_frames_ended = true;
    if (m_phase == Phase::frames) m_phase = Phase::finishing;
}

std::optional<double> CutsceneExport::begin_frame(CutsceneState& cutscenes) {
    poll();
    m_capturing = false;
    if (m_phase != Phase::frames) return std::nullopt;
    const bool ours = cutscenes.playing() && cutscenes.serial() == m_job.serial;
    if (m_stop.load(std::memory_order_acquire) || m_taken >= m_frames || !ours) {
        if (!ours && m_taken < m_frames && !m_stop.load(std::memory_order_acquire)) {
            worker_failed("the cutscene stopped before every frame was taken (stop_cutscene, play_cutscene or another scene)");
        }
        if (ours) cutscenes.cancel(); // (its frames all taken: the view handed back by the caller's apply_camera)
        end_frames();
        poll();
        return std::nullopt;
    }
    if (!m_stepped) {
        // Time moves on to this frame's (exactly: from the frame before's), the game's with it. It is
        // drawn on a frame after, once the world round a camera cut is in.
        m_stepped = true;
        m_world_waited = 0;
        // (Its time less the cutscene's, which is the frame before's exactly: the difference of two
        // doubles within a factor of two is exact, so the sum lands on this frame's time exactly, with
        // nothing gathered over thousands of frames.)
        return std::max(0.0, export_frame_time(m_job.from, m_job.fps, m_taken) - cutscenes.time());
    }
    if (m_slots[m_taken % k_frames_in_flight].busy.load(std::memory_order_acquire)) {
        ++m_waits; // (the workers behind: held still until one frees a buffer)
        return 0.0;
    }
    m_capturing = true;
    return 0.0;
}

void CutsceneExport::hold_for_world(bool world_arriving) {
    if (!m_capturing || !world_arriving || m_world_waited >= k_export_most_world_waits) return;
    m_capturing = false;
    ++m_world_waited;
    ++m_world_waits;
}

void CutsceneExport::frame_drawn() {
    if (!m_capturing || m_phase != Phase::frames || m_source == nullptr) return;
    m_capturing = false;
    const u32 slot = static_cast<u32>(m_taken % k_frames_in_flight);
    Slot& s = m_slots[slot];
    const usize bytes = static_cast<usize>(m_job.width) * m_job.height * 4;
    if (!m_source->read(s.pixels) || s.pixels.size() != bytes) {
        worker_failed("frame " + std::to_string(m_taken) + " could not be read back from the GPU");
        return;
    }
    s.busy.store(true, std::memory_order_release);
    const u64 frame = m_taken++;
    m_stepped = false;
    m_jobs->submit(m_work, [this, slot, frame] {
        Slot& buffer = m_slots[slot];
        if (!m_stop.load(std::memory_order_acquire)) {
            // (Opaque: what the scene leaves in alpha is no transparency.)
            for (usize i = 3; i < buffer.pixels.size(); i += 4) buffer.pixels[i] = 255;
            const std::string png = encode_png_rgba(m_job.width, m_job.height, buffer.pixels);
            const fs::path path = m_job.folder / export_frame_name(frame);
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
        }
        buffer.busy.store(false, std::memory_order_release);
    });
}

void CutsceneExport::cancel(CutsceneState* cutscenes) {
    if (!running()) return;
    m_cancelled = true;
    m_stop.store(true, std::memory_order_release);
    if (m_phase == Phase::frames && cutscenes != nullptr && cutscenes->playing() && cutscenes->serial() == m_job.serial) {
        cutscenes->cancel();
    }
    end_frames();
    poll();
}

void CutsceneExport::poll() {
    if (m_failed.load(std::memory_order_acquire) && m_error_shown.empty()) {
        std::lock_guard<std::mutex> lock(m_error_mutex);
        m_error_shown = m_error;
    }
    if (m_phase != Phase::finishing || !m_work.done()) return;
    const bool stopped = m_stop.load(std::memory_order_acquire);
    if (!m_video_submitted) {
        m_video_submitted = true;
        if (!m_job.video) {
            m_video_state = Video::off;
        } else if (!stopped) {
            m_video_state = Video::running;
            m_jobs->submit(m_video, [this] {
                const fs::path ffmpeg = find_ffmpeg ? find_ffmpeg() : platform::find_on_path("ffmpeg");
                if (ffmpeg.empty()) {
                    m_video_result.store(static_cast<u8>(Video::missing), std::memory_order_release);
                    return;
                }
                const std::vector<std::string> args =
                    ffmpeg_arguments(m_job.folder, m_job.fps, m_frames, m_sound_done.load(std::memory_order_acquire), video_path());
                const platform::ProcessResult r = platform::run_process(ffmpeg, args, m_job.folder / "ffmpeg.log", &m_stop);
                Video result = Video::made;
                if (!r.started) {
                    worker_failed("ffmpeg could not be run: " + r.error);
                    result = Video::failed;
                } else if (r.stopped) {
                    result = Video::failed;
                } else if (r.exit_code != 0) {
                    worker_failed("ffmpeg failed (exit code " + std::to_string(r.exit_code) + "): its output is in ffmpeg.log");
                    result = Video::failed;
                }
                m_video_result.store(static_cast<u8>(result), std::memory_order_release);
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
    for (Slot& slot : m_slots) std::vector<u8>().swap(slot.pixels);
}

void CutsceneExport::finish() {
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

fs::path CutsceneExport::video_path() const { return m_job.folder / (export_file_stem(m_job.cutscene) + ".mp4"); }

} // namespace giant::editor
