#include "giant/ui/glyph_maker.h"

#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/ui/canvas.h"

#include <filesystem>
#include <fstream>
#include <mutex>

namespace giant::ui {

// What the jobs and the frame share: of one list of files (another list has another, and the
// jobs of the one before finish into theirs, which nobody looks at).
struct GlyphMaker::Shared {
    std::shared_ptr<const FontFace> own;
    float em = 0.0f;
    int spread = 0;
    struct Other {
        FontFile file;
        std::once_flag once;
        std::shared_ptr<const FontFace> face; // (null: none, or unreadable)
    };
    std::vector<std::unique_ptr<Other>> others;
    std::mutex mutex;
    std::vector<std::vector<MadeGlyph>> done;

    static void read(Other& o) {
        const std::filesystem::path path = path_from_utf8(o.file.path);
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size == 0 || size > (u64{256} << 20)) return;
        std::vector<u8> bytes(static_cast<usize>(size));
        std::ifstream in(path, std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return;
        std::string why;
        o.face = FontFace::open(std::move(bytes), o.file.index, why);
        if (o.face == nullptr) log_warning("ui", "font " + o.file.path + ": " + why);
    }

    MadeGlyph make(char32_t c) {
        MadeGlyph made;
        if (own != nullptr && own->make(c, em, spread, 1.0f, true, made)) return made;
        for (const std::unique_ptr<Other>& o : others) {
            std::call_once(o->once, [&] { read(*o); });
            if (o->face != nullptr && o->face->make(c, em, spread, is_wide(c) ? Font::k_wide_detail : 1.0f, false, made)) return made;
        }
        made.c = c;
        return made;
    }
};

GlyphMaker::GlyphMaker(JobSystem& jobs) : m_jobs(jobs) {}

GlyphMaker::~GlyphMaker() { m_jobs.wait(m_group); }

void GlyphMaker::set_files(Font& font, std::vector<FontFile> files) {
    if (m_shared != nullptr && files == m_files) return;
    m_files = std::move(files);
    m_shared = std::make_shared<Shared>();
    m_shared->own = font.face();
    m_shared->em = font.em();
    m_shared->spread = font.reach();
    for (const FontFile& f : m_files) {
        m_shared->others.push_back(std::make_unique<Shared::Other>());
        m_shared->others.back()->file = f;
    }
    m_in_flight = 0;
    font.forget_put();
    font.grow(true);
}

void GlyphMaker::want(const Font& font, std::string_view utf8) {
    for (usize i = 0; i < utf8.size();) {
        const char32_t c = next_code_point(utf8, i);
        if (c >= 0x80) font.want(c);
    }
}

void GlyphMaker::update(Font& font) {
    if (m_shared == nullptr) return;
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
    while (m_in_flight < k_most_jobs && font.wanted() > 0) {
        m_next.clear();
        font.take_wanted(m_next, k_batch);
        ++m_in_flight;
        m_jobs.submit(m_group, [shared = m_shared, chars = m_next] {
            std::vector<MadeGlyph> batch;
            batch.reserve(chars.size());
            for (const char32_t c : chars) batch.push_back(shared->make(c));
            const std::lock_guard lock(shared->mutex);
            shared->done.push_back(std::move(batch));
        });
    }
}

bool GlyphMaker::busy(const Font& font) const { return m_in_flight > 0 || font.wanted() > 0; }

} // namespace giant::ui
