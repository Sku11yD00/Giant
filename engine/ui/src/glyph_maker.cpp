#include "giant/ui/glyph_maker.h"

#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/ui/canvas.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

namespace giant::ui {

// What the jobs and the frame share: of one list of files (another list has another, and the
// jobs of the one before finish into theirs, which nobody looks at).
struct GlyphMaker::Shared {
    std::shared_ptr<const FontFace> own;
    std::vector<std::shared_ptr<const FontFace>> faces;
    float em = 0.0f;
    int spread = 0;
    struct Bytes { // of a file (a collection's fonts and every maker share them)
        std::string path;
        std::once_flag once;
        std::shared_ptr<const std::vector<u8>> bytes;
        std::atomic<bool> failed{false}; // read, and it could not be
        // The one of `path`, as long as any maker has it.
        static std::shared_ptr<Bytes> of(const std::string& path) {
            static std::mutex s_mutex;
            static std::map<std::string, std::weak_ptr<Bytes>> s_files;
            const std::lock_guard lock(s_mutex);
            std::weak_ptr<Bytes>& held = s_files[path];
            std::shared_ptr<Bytes> b = held.lock();
            if (b == nullptr || b->failed) { // (tried again: it may have been held by another program)
                b = std::make_shared<Bytes>();
                b->path = path;
                held = b;
            }
            return b;
        }
    };
    struct Other {
        FontFile file;
        std::shared_ptr<Bytes> from;
        std::once_flag once;
        std::shared_ptr<const FontFace> face; // (null: none, or unreadable)
    };
    std::vector<std::unique_ptr<Other>> others;
    std::atomic<bool> stop{false}; // nobody waits for what is being made
    std::mutex mutex;
    std::vector<std::vector<MadeGlyph>> done;
    std::vector<u8> page; // another of the atlas, made

    static void read(Bytes& b) {
        const std::filesystem::path path = path_from_utf8(b.path);
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size == 0 || size > (u64{256} << 20)) return;
        std::vector<u8> bytes(static_cast<usize>(size));
        std::ifstream in(path, std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return;
        b.bytes = std::make_shared<const std::vector<u8>>(std::move(bytes));
    }

    static void open(Other& o) {
        std::call_once(o.from->once, [&] {
            read(*o.from);
            o.from->failed = o.from->bytes == nullptr;
        });
        if (o.from->bytes == nullptr) return;
        std::string why;
        o.face = FontFace::open(o.from->bytes, o.file.index, why);
        if (o.face == nullptr) log_warning("ui", "font " + o.file.path + ": " + why);
    }

    MadeGlyph make(char32_t c) {
        MadeGlyph made;
        const float detail = is_wide(c) ? Font::k_wide_detail : 1.0f;
        if (own != nullptr && own->make(c, em, spread, detail, true, made)) return made;
        for (const std::shared_ptr<const FontFace>& face : faces) {
            if (face->make(c, em, spread, detail, false, made)) return made;
        }
        for (const std::unique_ptr<Other>& o : others) {
            std::call_once(o->once, [&] { open(*o); });
            if (o->face != nullptr && o->face->make(c, em, spread, detail, false, made)) return made;
        }
        made.c = c;
        return made;
    }
};

GlyphMaker::GlyphMaker(JobSystem& jobs) : m_jobs(jobs) {}

GlyphMaker::~GlyphMaker() {
    (void)stopped();
    m_jobs.wait(m_group);
}

bool GlyphMaker::stopped() {
    if (m_shared != nullptr) m_shared->stop = true;
    return m_group.done();
}

void GlyphMaker::set_files(Font& font, std::vector<FontFile> files, std::vector<std::shared_ptr<const FontFace>> faces) {
    std::erase_if(faces, [&](const auto& face) { return face == nullptr || face == font.face(); });
    if (m_shared != nullptr && m_shared->own == font.face() && files == m_files && faces == m_faces) return;
    // (The fonts read before are let go of on a job: tens of megabytes given back take a millisecond.)
    if (m_shared != nullptr) m_shared->stop = true;
    if (m_shared != nullptr) m_jobs.submit(m_group, [before = std::move(m_shared)]() mutable { before.reset(); });
    m_files = std::move(files);
    m_faces = std::move(faces);
    m_shared = std::make_shared<Shared>();
    m_shared->own = font.face();
    m_shared->faces = m_faces;
    m_shared->em = font.em();
    m_shared->spread = font.reach();
    for (const FontFile& f : m_files) {
        if (std::any_of(m_shared->others.begin(), m_shared->others.end(), [&](const auto& o) { return o->file == f; })) continue;
        m_shared->others.push_back(std::make_unique<Shared::Other>());
        m_shared->others.back()->file = f;
        m_shared->others.back()->from = Shared::Bytes::of(f.path);
    }
    m_in_flight = 0;
    m_page_coming = false;
    font.forget_put();
    font.grow(true);
}

void GlyphMaker::want(const Font& font, std::string_view utf8) {
    for (usize i = 0; i < utf8.size();) {
        const char32_t c = next_code_point(utf8, i);
        font.want(c);
    }
}

void GlyphMaker::update(Font& font) {
    if (m_shared == nullptr || m_shared->own != font.face()) return;
    if (m_page_coming) {
        std::vector<u8> page;
        {
            const std::lock_guard lock(m_shared->mutex);
            page.swap(m_shared->page);
        }
        if (!page.empty()) {
            font.add_page(std::move(page));
            m_page_coming = false;
        }
    }
    if (m_in_flight > 0) {
        {
            const std::lock_guard lock(m_shared->mutex);
            m_done.swap(m_shared->done);
        }
        m_in_flight -= m_done.size();
        for (const std::vector<MadeGlyph>& batch : m_done) {
            for (const MadeGlyph& g : batch) (void)font.put(g);
        }
        m_done.clear();
    }
    if (!m_page_coming && font.wants_page()) {
        m_page_coming = true;
        m_jobs.submit(m_group, [shared = m_shared, size = static_cast<usize>(font.atlas_width()) * font.atlas_height()] {
            std::vector<u8> page(size, 0);
            const std::lock_guard lock(shared->mutex);
            shared->page = std::move(page);
        });
    }
    while (m_in_flight < k_most_jobs && font.wanted() > 0) {
        m_next.clear();
        font.take_wanted(m_next, k_batch);
        ++m_in_flight;
        m_jobs.submit(m_group, [shared = m_shared, chars = m_next] {
            std::vector<MadeGlyph> batch;
            batch.reserve(chars.size());
            for (const char32_t c : chars) {
                if (shared->stop) return;
                MadeGlyph made;
                try {
                    made = shared->make(c);
                } catch (const std::exception& e) { // (no memory for a font file: known not to come, not waited for)
                    log_warning("ui", std::string("a character could not be made: ") + e.what());
                    made = MadeGlyph{};
                    made.c = c;
                }
                batch.push_back(std::move(made));
            }
            const std::lock_guard lock(shared->mutex);
            shared->done.push_back(std::move(batch));
        });
    }
}

bool GlyphMaker::busy(const Font& font) const { return m_in_flight > 0 || font.wanted() > 0; }

} // namespace giant::ui
