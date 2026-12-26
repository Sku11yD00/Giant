// Makes the glyphs a growing font is asked for (ui::Font::grow) on the job
// system: from the font's own outlines, else from the first of a list of
// other font files that has the character (Chinese, Japanese and Korean are
// in none a game would build in: each is several megabytes). The files are
// read there too, each when a character first gets as far as it. The frame
// only hands characters over and copies finished glyphs in, a few at a time;
// another page of the atlas is made there too, before the last one is full.
#pragma once

#include "giant/core/jobs.h"
#include "giant/ui/font.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace giant::ui {

struct FontFile {
    std::string path; // UTF-8
    int index = 0;    // which font of a collection
    bool operator==(const FontFile&) const = default;
};

class GlyphMaker {
public:
    // `jobs` outlives it. For one font: the last set_files was given.
    explicit GlyphMaker(JobSystem& jobs);
    ~GlyphMaker(); // (waits for the few being made: some milliseconds, none once `stopped`)
    // Not used again: what is being made is given up at the next glyph. True once nothing is.
    bool stopped();
    GlyphMaker(const GlyphMaker&) = delete;
    GlyphMaker& operator=(const GlyphMaker&) = delete;

    // The files tried after the font's own outlines, in order. Another list: what was made is forgotten
    // and made anew (the same character is drawn differently in Japan and in China).
    // `faces`: fonts already open (the game's others, the engine's), tried before the files.
    void set_files(Font& font, std::vector<FontFile> files, std::vector<std::shared_ptr<const FontFace>> faces = {});
    const std::vector<FontFile>& files() const { return m_files; }

    // Text that will be shown: its characters made once those shown now are.
    static void want(const Font& font, std::string_view utf8);

    // Each frame: finished glyphs into the font, those it was asked for handed over.
    void update(Font& font);
    // Any still being made, or waiting to be.
    bool busy(const Font& font) const;
    usize in_flight() const { return m_in_flight; }

    static constexpr usize k_batch = 8;  // glyphs a job makes
    static constexpr usize k_most_jobs = 4;

private:
    struct Shared;
    JobSystem& m_jobs;
    WaitGroup m_group;
    std::vector<FontFile> m_files;
    std::vector<std::shared_ptr<const FontFace>> m_faces;
    std::shared_ptr<Shared> m_shared;
    usize m_in_flight = 0; // jobs of m_shared
    bool m_page_coming = false;
    std::vector<char32_t> m_next;
    std::vector<std::vector<MadeGlyph>> m_done;
};

} // namespace giant::ui
