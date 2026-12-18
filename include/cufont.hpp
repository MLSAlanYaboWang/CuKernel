#pragma once

#include "types.hpp"

// CuFont — fixed-cell bitmap fonts.  Three encodings share one renderer:
//
//  * CuFont v1 (`CUF1`, docs/formats/CUFO.md): 64-byte header, string table,
//    16-bit rows (bit 0 = leftmost pixel).  Shipped as a `.cufo` MXA archive
//    containing `font.bin`.
//  * CuFt (`docs/formats/CUFT.md`): raw 8x16 binary ASCII font, 16 bytes per
//    character for codes 0x00..0xFF (4096 bytes).  Each row is one byte with
//    the MSB as the leftmost pixel, the same layout as the classic
//    `static font[256][16]` array.  Courier.CuFt is the embedded default.
//  * TrueType (`.ttf`): rasterized on load from the `glyf` outlines.  The
//    result is a CuFont with per-glyph advances for proportional spacing.
namespace cu {
namespace cufont {

constexpr u32 FONT_MAGIC = 0x31465543; // 'CUF1'
constexpr u32 HEADER_SIZE = 64;
constexpr u32 MAX_CELL_WIDTH = 16;
constexpr u32 MAX_CELL_HEIGHT = 128;

constexpr u32 CUFT_GLYPH_COUNT = 256;
constexpr u32 CUFT_GLYPH_WIDTH = 8;
constexpr u32 CUFT_GLYPH_HEIGHT = 16;
constexpr u32 CUFT_GLYPH_BYTES = 16;
constexpr u32 CUFT_SIZE = CUFT_GLYPH_COUNT * CUFT_GLYPH_BYTES;

enum class FontKind : u8 {
    None = 0,
    CuFont = 1,   // CUF1 bitmap font
    CuFt = 2,     // raw 8x16 ASCII binary
    TrueType = 3, // rasterized from a .ttf
};

enum class RowFormat : u8 {
    Rows16 = 0,  // 2 bytes per row, little-endian, bit 0 = leftmost
    Rows8Msb = 1, // 1 byte per row, bit 7 = leftmost
};

struct Font {
    const char* family;
    const char* style;
    u16 cell_width;
    u16 cell_height;
    u16 ascent;
    u16 descent;
    u32 first_codepoint;
    u32 glyph_count;
    u32 bytes_per_glyph;
    const u8* bitmap;
    // Optional per-glyph advance in pixels.  Null means every glyph advances
    // by cell_width (monospaced).
    const u8* advances;
    u8 row_format;
    u8 reserved[3];
};

// Parses a CuFont v1 (CUF1) `font.bin` payload.  `font` points into `blob`,
// which must stay alive for as long as the font is used.
bool parse(const u8* blob, usize size, Font& font);

// Parses a raw CuFt 8x16 font (exactly 4096 bytes).  `font.bitmap` points into
// `blob`, which must stay alive for as long as the font is used.
bool parse_cuft(const u8* blob, usize size, Font& font);

// Returns the bitmap for `codepoint`, or null when the font does not cover it.
const u8* glyph(const Font& font, u32 codepoint);

// Bitmap row `row` of `glyph`, as a 16-bit mask (bit 0 = leftmost pixel).
// The two-argument form assumes RowFormat::Rows16.
u16 row_bits(const u8* glyph_data, u32 row);
u16 row_bits(const Font& font, const u8* glyph_data, u32 row);

// Horizontal advance of `codepoint` in pixels (1x scale).
u32 advance(const Font& font, u32 codepoint);

// The embedded Courier.CuFt 8x16 face (256 glyphs, codes 0x00..0xFF).
// Returns null if the embedded data is somehow malformed.
const Font* courier();
const u8* courier_bytes(usize& size);

// Owns storage for a font loaded from memory or a file.  Bitmap-view formats
// (CuFont, CuFt) point into `source`; TrueType glyphs are rasterized into a
// heap block.  Call release() when done.
struct FontData {
    Font font;
    FontKind kind;
    const u8* source;
    u8* owned_blob;
    u8* owned_glyphs;
    char family_storage[48];
    char style_storage[24];
};

// Loads a font from memory.  Detection: CUF1 magic, TrueType (`0x00010000`,
// `true`, `ttcf`), otherwise a 4096-byte CuFt image.  `pixel_height` selects
// the raster height for TrueType faces (supported range 6..16).
bool load(const u8* blob, usize size, FontData& out, u32 pixel_height = 16);

// Loads a font file from the mounted filesystem (`.CuFt`, `.cufo`/`font.bin`
// or `.ttf`).  `pixel_height` has the same meaning as in load().
bool load_file(const char* path, FontData& out, u32 pixel_height = 16);

// Releases any heap blocks owned by `out` and clears it.
void release(FontData& out);

} // namespace cufont
} // namespace cu
