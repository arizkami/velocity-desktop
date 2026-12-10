#pragma once
#include "gfx/renderer.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

typedef struct FT_LibraryRec_* FT_Library;
typedef struct FT_FaceRec_* FT_Face;
typedef struct hb_font_t hb_font_t;
typedef struct hb_buffer_t hb_buffer_t;

namespace text {

enum Font { Regular = 0, Medium, Semibold, Bold, Display, Mono, MonoBold, FontCount };

// Text that looks like CoreText's:
//  * HarfBuzz shaping (GPOS kerning, ligatures, contextual alternates; SF Pro
//    keeps its kerning in GPOS, which plain FreeType kerning can't see);
//  * unhinted outlines (FT_LOAD_NO_HINTING), greyscale coverage, fractional
//    advances, glyphs placed at 1/4-pixel horizontal positions (four
//    rasterised variants per glyph) and the baseline snapped to the pixel
//    grid, as Core Graphics does;
//  * the system font's optical sizes: SF Pro Text below 20 pt, SF Pro Display
//    from 20 pt, each with the tracking from the font's own `trak` table
//    (what CoreText applies automatically, e.g. -0.08 pt at 13 pt);
//  * metrics straight from the font (hhea ascender/descender/line gap,
//    unrounded), like CTFontGetAscent & co.
// Sizes are in logical pixels (= points); glyphs are rasterised at
// size * scale, so text stays crisp on HiDPI outputs.
class TextSystem {
public:
    bool init(float scale);
    void setScale(float s);
    GLuint atlas() const { return atlasTex_; }

    float measure(Font f, float size, std::string_view s);
    float lineHeight(Font f, float size);
    float ascent(Font f, float size);
    // Draws one line with the top of its line box at y. Returns the advance.
    float draw(gfx::Renderer& r, Font f, float size, float x, float y, std::string_view s, Color c);
    // Draws vertically centred inside `box`; align: 0 = left, 1 = centre, 2 = right.
    void drawIn(gfx::Renderer& r, Font f, float size, const Rect& box, std::string_view s, Color c, int align = 0);
    std::string ellipsize(Font f, float size, const std::string& s, float maxW);
    std::string fontPath(Font f) const { return faces_[f].path; }

private:
    struct Glyph { float u0, v0, u1, v1; int w, h, left, top; };
    struct FaceInfo {
        FT_Face face = nullptr;
        hb_font_t* hb = nullptr;
        std::string path;
        int sizeQ = 0;                       // current FT char size, 1/64 px
        float upm = 1000;
        std::vector<float> trakSizes, trakValues;   // `trak` track 0 (font units)
        bool opsz = false;                   // variable, with an optical-size axis
        bool color = false;                  // colour glyphs (Noto Color Emoji: CBDT bitmaps, COLR)
    };
    // a colour glyph (emoji) at one size: its own premultiplied RGBA texture, physical px
    struct ColorGlyph { GLuint tex = 0; int w = 0, h = 0, left = 0, top = 0; };
    // one shaped glyph: face slot, glyph id, pen position (physical px)
    struct Placed { int face; uint32_t gi; float x, y; };
    struct Shaped { std::vector<Placed> glyphs; float advance = 0; };

    static constexpr int kFallback = FontCount;       // symbol / script fallback
    static constexpr int kDisplay0 = FontCount + 1;   // Inter at opsz 32 (or a "Display" family) Regular..Bold
    static constexpr int kSlots = FontCount + 5;

    int faceFor(Font f, float size) const;            // optical-size switch
    float tracking(int face, float size) const;       // CoreText tracking, physical px
    const Shaped& shape(Font f, float size, std::string_view s);
    const Glyph* glyph(int face, int sizeQ, int bin, uint32_t gi);
    const ColorGlyph* colorGlyph(int face, int sizeQ, uint32_t gi);
    void clearColorGlyphs();
    void setSize(FaceInfo& fi, int sizeQ);
    bool place(int w, int h, int& x, int& y);
    void resetAtlas();
    void loadTrak(FaceInfo& fi);
    // weight: fontconfig weight, opsz: optical size (variable fonts; 0 = the font's default)
    bool openFace(FaceInfo& fi, const std::string& path, int index, int weight, float opsz);
    int openCached(const char* file, int idx, int weight, const char* family, uint32_t cp);
    // a face that has `cp`, near `weight`: Google Sans, or Noto Sans CJK for Han / kana / Hangul, if they have
    // it; else fontconfig's choice for that character (the user's fonts.conf decides); -1 if no font has it
    int fallbackFace(uint32_t cp, int weight);
    // the colour emoji font (for emoji presentation: a character followed by VS16), -1 if none
    int emojiFace();
    int emojiFace_ = -3;   // -3: not looked up yet

    FT_Library lib_ = nullptr;
    std::vector<FaceInfo> faces_ = std::vector<FaceInfo>(kSlots);   // the slots, then fallbacks found on demand
    std::unordered_map<uint64_t, int> fallbackFor_;                  // (codepoint, weight) -> face
    std::unordered_map<std::string, int> faceByFile_;                // "path#index" -> face
    hb_buffer_t* buf_ = nullptr;
    std::unordered_map<uint64_t, Glyph> cache_;
    std::unordered_map<uint64_t, ColorGlyph> colorCache_;
    std::unordered_map<std::string, Shaped> shaped_;
    GLuint atlasTex_ = 0;
    int atlasSize_ = 2048;
    int shelfX_ = 1, shelfY_ = 1, shelfH_ = 0;
    float scale_ = 1;
};

uint32_t nextCodepoint(std::string_view s, size_t& i);

} // namespace text
