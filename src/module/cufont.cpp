#include "cufont.hpp"
#include "file.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "cufont_courier.hpp"
#include "cufont_ttf.hpp"

namespace cu {
namespace cufont {

namespace {

u32 read_u16(const u8* data, usize offset)
{
    return static_cast<u32>(data[offset]) |
           (static_cast<u32>(data[offset + 1]) << 8);
}

u32 read_u32(const u8* data, usize offset)
{
    return static_cast<u32>(data[offset]) |
           (static_cast<u32>(data[offset + 1]) << 8) |
           (static_cast<u32>(data[offset + 2]) << 16) |
           (static_cast<u32>(data[offset + 3]) << 24);
}

const char* string_at(const u8* table, usize size, u32 offset)
{
    if (table == nullptr || offset >= size) {
        return nullptr;
    }
    for (usize index = offset; index < size; ++index) {
        if (table[index] == '\0') {
            return reinterpret_cast<const char*>(table + offset);
        }
    }
    return nullptr;
}

bool bytes_match(const u8* data, usize size, const char* text, usize length)
{
    if (data == nullptr || size < length) {
        return false;
    }
    for (usize index = 0; index < length; ++index) {
        if (data[index] != static_cast<u8>(text[index])) {
            return false;
        }
    }
    return true;
}

bool is_truetype(const u8* blob, usize size)
{
    if (blob == nullptr || size < 4) {
        return false;
    }
    if (blob[0] == 0x00 && blob[1] == 0x01 && blob[2] == 0x00 &&
        blob[3] == 0x00) {
        return true;
    }
    if (bytes_match(blob, size, "true", 4) ||
        bytes_match(blob, size, "ttcf", 4) ||
        bytes_match(blob, size, "OTTO", 4) ||
        bytes_match(blob, size, "typ1", 4)) {
        return true;
    }
    return false;
}

u16 reverse8(u32 value)
{
    u32 result = 0;
    for (u32 bit = 0; bit < 8; ++bit) {
        if ((value & (0x80U >> bit)) != 0) {
            result |= 1U << bit;
        }
    }
    return static_cast<u16>(result);
}

Font g_courier;
bool g_courier_ready = false;
bool g_courier_valid = false;

bool load_ttf(const u8* blob, usize size, u32 pixel_height, FontData& out)
{
    if (pixel_height < 6 || pixel_height > 16) {
        return false;
    }
    const usize glyph_bytes = TTF_GLYPH_COUNT * 2 * pixel_height;
    u8* glyphs = static_cast<u8*>(heap::allocate(glyph_bytes));
    if (glyphs == nullptr) {
        return false;
    }
    u8* advances = static_cast<u8*>(heap::allocate(TTF_GLYPH_COUNT));
    if (advances == nullptr) {
        heap::deallocate(glyphs);
        return false;
    }
    u16 ascent = 0;
    u16 descent = 0;
    if (!ttf_rasterize_ascii(blob, size, pixel_height, glyphs, glyph_bytes,
                             advances, TTF_GLYPH_COUNT, ascent, descent,
                             out.family_storage, sizeof(out.family_storage),
                             out.style_storage, sizeof(out.style_storage))) {
        heap::deallocate(glyphs);
        heap::deallocate(advances);
        return false;
    }
    out.font.family = out.family_storage;
    out.font.style = out.style_storage;
    out.font.cell_width = static_cast<u16>(TTF_CELL_WIDTH);
    out.font.cell_height = static_cast<u16>(pixel_height);
    out.font.ascent = ascent;
    out.font.descent = descent;
    out.font.first_codepoint = TTF_FIRST_CODEPOINT;
    out.font.glyph_count = TTF_GLYPH_COUNT;
    out.font.bytes_per_glyph = static_cast<u32>(2 * pixel_height);
    out.font.bitmap = glyphs;
    out.font.advances = advances;
    out.font.row_format = static_cast<u8>(RowFormat::Rows16);
    out.kind = FontKind::TrueType;
    out.owned_glyphs = glyphs;
    return true;
}

} // namespace

bool parse(const u8* blob, usize size, Font& font)
{
    if (blob == nullptr || size < HEADER_SIZE) {
        return false;
    }
    if (read_u32(blob, 0) != FONT_MAGIC ||
        read_u16(blob, 4) != 1 ||
        read_u16(blob, 6) != HEADER_SIZE ||
        read_u32(blob, 8) != 0) {
        return false;
    }
    const u32 family_offset = read_u32(blob, 12);
    const u32 style_offset = read_u32(blob, 16);
    const u32 string_size = read_u32(blob, 20);
    const u32 cell_width = read_u16(blob, 24);
    const u32 cell_height = read_u16(blob, 26);
    const u32 ascent = read_u16(blob, 28);
    const u32 descent = read_u16(blob, 30);
    const u32 first = read_u32(blob, 32);
    const u32 count = read_u32(blob, 36);
    const u32 bytes_per_glyph = read_u32(blob, 40);
    const u32 table_offset = read_u32(blob, 44);
    const u32 bitmap_offset = read_u32(blob, 48);
    const u32 bitmap_size = read_u32(blob, 52);
    const u32 reserved0 = read_u32(blob, 56);
    const u32 reserved1 = read_u32(blob, 60);

    if (cell_width == 0 || cell_width > MAX_CELL_WIDTH ||
        cell_height == 0 || cell_height > MAX_CELL_HEIGHT ||
        ascent > cell_height || descent > cell_height - ascent ||
        count == 0 || count > 4096 || first > 0x10FFFF ||
        count > 0x10FFFF - first ||
        HEADER_SIZE + string_size > size ||
        table_offset != HEADER_SIZE + string_size ||
        bitmap_offset != table_offset ||
        bytes_per_glyph != ((cell_width + 15) / 16) * 2 * cell_height ||
        bitmap_size != count * bytes_per_glyph ||
        bitmap_offset > size || bitmap_size > size - bitmap_offset ||
        reserved0 != 0 || reserved1 != 0) {
        return false;
    }

    const u8* strings = blob + HEADER_SIZE;
    const char* family = string_at(strings, string_size, family_offset);
    const char* style = string_at(strings, string_size, style_offset);
    if (family == nullptr || style == nullptr) {
        return false;
    }

    font.family = family;
    font.style = style;
    font.cell_width = static_cast<u16>(cell_width);
    font.cell_height = static_cast<u16>(cell_height);
    font.ascent = static_cast<u16>(ascent);
    font.descent = static_cast<u16>(descent);
    font.first_codepoint = first;
    font.glyph_count = count;
    font.bytes_per_glyph = bytes_per_glyph;
    font.bitmap = blob + bitmap_offset;
    font.advances = nullptr;
    font.row_format = static_cast<u8>(RowFormat::Rows16);
    font.reserved[0] = 0;
    font.reserved[1] = 0;
    font.reserved[2] = 0;
    return true;
}

bool parse_cuft(const u8* blob, usize size, Font& font)
{
    if (blob == nullptr || size != CUFT_SIZE) {
        return false;
    }
    font.family = "Courier";
    font.style = "Regular";
    font.cell_width = static_cast<u16>(CUFT_GLYPH_WIDTH);
    font.cell_height = static_cast<u16>(CUFT_GLYPH_HEIGHT);
    font.ascent = 13;
    font.descent = 3;
    font.first_codepoint = 0;
    font.glyph_count = CUFT_GLYPH_COUNT;
    font.bytes_per_glyph = CUFT_GLYPH_BYTES;
    font.bitmap = blob;
    font.advances = nullptr;
    font.row_format = static_cast<u8>(RowFormat::Rows8Msb);
    font.reserved[0] = 0;
    font.reserved[1] = 0;
    font.reserved[2] = 0;
    return true;
}

const u8* glyph(const Font& font, u32 codepoint)
{
    if (font.bitmap == nullptr || codepoint < font.first_codepoint) {
        return nullptr;
    }
    const u32 index = codepoint - font.first_codepoint;
    if (index >= font.glyph_count) {
        return nullptr;
    }
    return font.bitmap + static_cast<usize>(index) * font.bytes_per_glyph;
}

u16 row_bits(const u8* glyph_data, u32 row)
{
    if (glyph_data == nullptr) {
        return 0;
    }
    const u8* pointer = glyph_data + row * 2;
    return static_cast<u16>(pointer[0]) |
           static_cast<u16>(static_cast<u16>(pointer[1]) << 8);
}

u16 row_bits(const Font& font, const u8* glyph_data, u32 row)
{
    if (glyph_data == nullptr) {
        return 0;
    }
    if (font.row_format == static_cast<u8>(RowFormat::Rows8Msb)) {
        if (row >= font.cell_height) {
            return 0;
        }
        return reverse8(glyph_data[row]);
    }
    return row_bits(glyph_data, row);
}

u32 advance(const Font& font, u32 codepoint)
{
    if (font.advances != nullptr && codepoint >= font.first_codepoint) {
        const u32 index = codepoint - font.first_codepoint;
        if (index < font.glyph_count) {
            return font.advances[index];
        }
    }
    return font.cell_width;
}

const Font* courier()
{
    if (!g_courier_ready) {
        g_courier_ready = true;
        g_courier_valid = parse_cuft(courier_data::BYTES,
                                     courier_data::SIZE, g_courier);
    }
    return g_courier_valid ? &g_courier : nullptr;
}

const u8* courier_bytes(usize& size)
{
    size = courier_data::SIZE;
    return courier_data::BYTES;
}

bool load(const u8* blob, usize size, FontData& out, u32 pixel_height)
{
    out = FontData{};
    out.kind = FontKind::None;
    if (blob == nullptr || size == 0) {
        return false;
    }
    if (size >= 4 && read_u32(blob, 0) == FONT_MAGIC) {
        if (!parse(blob, size, out.font)) {
            return false;
        }
        out.kind = FontKind::CuFont;
        out.source = blob;
        return true;
    }
    if (is_truetype(blob, size)) {
        return load_ttf(blob, size, pixel_height, out);
    }
    if (size == CUFT_SIZE && parse_cuft(blob, size, out.font)) {
        out.kind = FontKind::CuFt;
        out.source = blob;
        return true;
    }
    return false;
}

bool load_file(const char* path, FontData& out, u32 pixel_height)
{
    out = FontData{};
    out.kind = FontKind::None;
    if (path == nullptr) {
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    const usize size = file.size();
    constexpr usize MAX_FONT_FILE = 4 * 1024 * 1024;
    if (size == 0 || size > MAX_FONT_FILE) {
        file.close();
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        file.close();
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size) ||
        !load(blob, size, out, pixel_height)) {
        heap::deallocate(blob);
        out = FontData{};
        return false;
    }
    if (out.kind == FontKind::TrueType) {
        // TrueType is fully rasterized into owned_glyphs; the file bytes are
        // no longer needed.
        heap::deallocate(blob);
    } else {
        out.owned_blob = blob;
        out.source = blob;
    }
    return true;
}

void release(FontData& out)
{
    if (out.owned_blob != nullptr) {
        heap::deallocate(out.owned_blob);
    }
    if (out.owned_glyphs != nullptr) {
        heap::deallocate(out.owned_glyphs);
    }
    out = FontData{};
    out.kind = FontKind::None;
}

} // namespace cufont
} // namespace cu
