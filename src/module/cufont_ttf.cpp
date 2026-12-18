#include "cufont_ttf.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "types.hpp"

// Minimal TrueType loader used by CuFont.
//
// Supports sfnt/ttc files with `glyf` outlines: simple and composite glyphs,
// cmap formats 4 and 12, a 16x16 fixed-cell rasterizer (16-bit rows, bit 0 =
// leftmost pixel) for ASCII 32..126, and per-glyph advances from `hmtx`.
// CFF (`OTTO`) fonts and colour/bitmap tables are rejected.

namespace cu {
namespace cufont {

namespace {

constexpr u32 MAX_POINTS = 384;
constexpr u32 MAX_CONTOUR_POINTS = MAX_POINTS + 1;
constexpr u32 MAX_CONTOURS = 64;
constexpr u32 MAX_EDGES = 1536;
constexpr u32 MAX_CROSSINGS = 128;
constexpr u32 MAX_COMPONENT_DEPTH = 4;

struct Table {
    u32 offset;
    u32 length;
};

struct Face {
    const u8* data;
    usize size;
    Table head;
    Table hhea;
    Table maxp;
    Table hmtx;
    Table cmap;
    Table loca;
    Table glyf;
    Table name;
    u32 units_per_em;
    u16 num_glyphs;
    u16 num_hmetrics;
    i32 ascender;
    i32 descender;
    bool long_loca;
    const u8* cmap_sub;
    u32 cmap_limit;
    u32 cmap_format;
};

struct Outline {
    i32 x[MAX_POINTS];
    i32 y[MAX_POINTS];
    u8 on[MAX_POINTS];
    u16 contour_end[MAX_CONTOURS];
    u32 points;
    u32 contours;
};

struct Edge {
    i32 x0;
    i32 y0;
    i32 x1;
    i32 y1;
};

struct Crossing {
    i32 x;
    i32 dir;
};

struct RasterState {
    Outline outline;
    Edge edges[MAX_EDGES];
    Crossing crossings[MAX_CROSSINGS];
    u8 flags[MAX_POINTS];
    i32 rawx[MAX_POINTS];
    i32 rawy[MAX_POINTS];
    i32 pxs[MAX_POINTS + 1];
    i32 pys[MAX_POINTS + 1];
    i32 qx[MAX_CONTOUR_POINTS];
    i32 qy[MAX_CONTOUR_POINTS];
    u8 qon[MAX_CONTOUR_POINTS];
    u32 edge_count;
};

struct Transform {
    i32 a;
    i32 b;
    i32 c;
    i32 d;
    i32 tx;
    i32 ty;
};

bool range_ok(usize size, u32 offset, u32 length)
{
    return static_cast<usize>(offset) <= size &&
           static_cast<usize>(length) <= size - static_cast<usize>(offset);
}

u16 be16(const u8* p)
{
    return static_cast<u16>((static_cast<u16>(p[0]) << 8) |
                            static_cast<u16>(p[1]));
}

i16 be16s(const u8* p)
{
    return static_cast<i16>(be16(p));
}

u32 be32(const u8* p)
{
    return (static_cast<u32>(p[0]) << 24) |
           (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) |
           static_cast<u32>(p[3]);
}

i32 mul16(i32 a, i32 b)
{
    return static_cast<i32>((static_cast<i64>(a) * b) >> 16);
}

bool tag_at(const u8* data, usize size, u32 base, u32 index, const char* tag,
            u32& offset, u32& length)
{
    const u32 record = base + 12 + index * 16;
    if (!range_ok(size, record, 16)) {
        return false;
    }
    const u8* entry = data + record;
    if (entry[0] != static_cast<u8>(tag[0]) ||
        entry[1] != static_cast<u8>(tag[1]) ||
        entry[2] != static_cast<u8>(tag[2]) ||
        entry[3] != static_cast<u8>(tag[3])) {
        return false;
    }
    offset = be32(entry + 8);
    length = be32(entry + 12);
    return true;
}

bool select_cmap(Face& face)
{
    face.cmap_sub = nullptr;
    if (!range_ok(face.size, face.cmap.offset, face.cmap.length) ||
        face.cmap.length < 4) {
        return false;
    }
    const u8* cmap = face.data + face.cmap.offset;
    const u32 count = be16(cmap + 2);
    if (!range_ok(face.cmap.length, 4, count * 8)) {
        return false;
    }
    u32 best_score = 0;
    u32 best_offset = 0;
    u32 best_format = 0;
    for (u32 index = 0; index < count; ++index) {
        const u8* record = cmap + 4 + index * 8;
        const u16 platform = be16(record);
        const u16 encoding = be16(record + 2);
        const u32 offset = be32(record + 4);
        if (!range_ok(face.cmap.length, offset, 4)) {
            continue;
        }
        const u16 format = be16(cmap + offset);
        u32 score = 0;
        if (format == 12 &&
            ((platform == 3 && (encoding == 10 || encoding == 1)) ||
             platform == 0)) {
            score = 3;
        } else if (format == 4 &&
                   ((platform == 3 && encoding == 1) || platform == 0)) {
            score = 2;
        }
        if (score > best_score) {
            best_score = score;
            best_offset = offset;
            best_format = format;
        }
    }
    if (best_score == 0) {
        return false;
    }
    face.cmap_sub = cmap + best_offset;
    face.cmap_limit = face.cmap.length - best_offset;
    face.cmap_format = best_format;
    return true;
}

bool parse_face(const u8* blob, usize size, Face& face)
{
    face = Face{};
    face.data = blob;
    face.size = size;
    if (blob == nullptr || size < 12) {
        return false;
    }
    usize base = 0;
    if (blob[0] == 't' && blob[1] == 't' && blob[2] == 'c' && blob[3] == 'f') {
        if (size < 16) {
            return false;
        }
        const u32 fonts = be32(blob + 8);
        if (fonts == 0) {
            return false;
        }
        base = be32(blob + 12);
        if (!range_ok(size, static_cast<u32>(base), 12)) {
            return false;
        }
    }
    const u8* directory = blob + base;
    const u32 scaler = be32(directory);
    if (scaler == 0x4F54544FU) { // 'OTTO' (CFF outlines)
        return false;
    }
    if (scaler != 0x00010000U && scaler != 0x74727565U && // 'true'
        scaler != 0x74797031U) { // 'typ1'
        return false;
    }
    const u16 num_tables = be16(directory + 4);
    if (num_tables == 0 ||
        !range_ok(size, static_cast<u32>(base + 12),
                  static_cast<u32>(num_tables) * 16)) {
        return false;
    }
    for (u16 index = 0; index < num_tables; ++index) {
        const u8* record = directory + 12 + static_cast<u32>(index) * 16;
        const u32 offset = be32(record + 8);
        const u32 length = be32(record + 12);
        if (!range_ok(size, offset, length)) {
            return false;
        }
    }
    for (u16 index = 0; index < num_tables; ++index) {
        u32 offset = 0;
        u32 length = 0;
        const u32 b = static_cast<u32>(base);
        if (tag_at(blob, size, b, index, "head", offset, length)) {
            face.head = {offset, length};
        } else if (tag_at(blob, size, b, index, "hhea", offset, length)) {
            face.hhea = {offset, length};
        } else if (tag_at(blob, size, b, index, "maxp", offset, length)) {
            face.maxp = {offset, length};
        } else if (tag_at(blob, size, b, index, "hmtx", offset, length)) {
            face.hmtx = {offset, length};
        } else if (tag_at(blob, size, b, index, "cmap", offset, length)) {
            face.cmap = {offset, length};
        } else if (tag_at(blob, size, b, index, "loca", offset, length)) {
            face.loca = {offset, length};
        } else if (tag_at(blob, size, b, index, "glyf", offset, length)) {
            face.glyf = {offset, length};
        } else if (tag_at(blob, size, b, index, "name", offset, length)) {
            face.name = {offset, length};
        }
    }
    if (face.head.length < 54 || face.hhea.length < 36 ||
        face.maxp.length < 6 || face.hmtx.length < 4 ||
        face.cmap.length < 4 || face.loca.length < 2 ||
        face.glyf.length < 10) {
        return false;
    }
    face.units_per_em = be16(blob + face.head.offset + 18);
    face.long_loca = be16s(blob + face.head.offset + 50) != 0;
    face.num_glyphs = be16(blob + face.maxp.offset + 4);
    face.ascender = static_cast<i32>(be16s(blob + face.hhea.offset + 4));
    face.descender = static_cast<i32>(be16s(blob + face.hhea.offset + 6));
    face.num_hmetrics = be16(blob + face.hhea.offset + 34);
    if (face.units_per_em < 16 || face.units_per_em > 16384 ||
        face.num_glyphs == 0 || face.num_hmetrics == 0 ||
        face.num_hmetrics > face.num_glyphs ||
        static_cast<u32>(face.num_hmetrics) * 4 > face.hmtx.length) {
        return false;
    }
    const u32 loca_entries = static_cast<u32>(face.num_glyphs) + 1;
    if (face.long_loca) {
        if (loca_entries > 0x1FFFFFFFU ||
            loca_entries * 4 > face.loca.length) {
            return false;
        }
    } else if (loca_entries * 2 > face.loca.length) {
        return false;
    }
    return select_cmap(face);
}

bool loca_range(const Face& face, u16 gid, u32& start, u32& end)
{
    if (gid >= face.num_glyphs) {
        return false;
    }
    const u8* table = face.data + face.loca.offset;
    if (face.long_loca) {
        start = be32(table + static_cast<u32>(gid) * 4);
        end = be32(table + static_cast<u32>(gid) * 4 + 4);
    } else {
        start = static_cast<u32>(be16(table + static_cast<u32>(gid) * 2)) * 2;
        end = static_cast<u32>(be16(table + static_cast<u32>(gid) * 2 + 2)) * 2;
    }
    return start <= end && end <= face.glyf.length;
}

u16 cmap_lookup(const Face& face, u32 codepoint)
{
    if (face.cmap_sub == nullptr) {
        return 0;
    }
    const u8* sub = face.cmap_sub;
    const u32 limit = face.cmap_limit;
    u32 glyph = 0;
    if (face.cmap_format == 12) {
        if (limit < 16) {
            return 0;
        }
        const u32 length = be32(sub + 4);
        const u32 groups = be32(sub + 12);
        if (length > limit || length < 16 ||
            groups > (limit - 16) / 12) {
            return 0;
        }
        u32 low = 0;
        u32 high = groups;
        while (low < high) {
            const u32 mid = low + (high - low) / 2;
            const u8* group = sub + 16 + mid * 12;
            const u32 first = be32(group);
            const u32 last = be32(group + 4);
            if (codepoint < first) {
                high = mid;
            } else if (codepoint > last) {
                low = mid + 1;
            } else {
                glyph = be32(group + 8) + (codepoint - first);
                break;
            }
        }
    } else if (face.cmap_format == 4) {
        if (limit < 24) {
            return 0;
        }
        const u32 length = be16(sub + 2);
        const u32 seg_count_x2 = be16(sub + 6);
        if (length > limit || seg_count_x2 < 2 || (seg_count_x2 & 1U) != 0) {
            return 0;
        }
        const u32 seg_count = seg_count_x2 / 2;
        if (seg_count > 0x3FFF ||
            16 + seg_count * 8 > static_cast<u32>(length)) {
            return 0;
        }
        if (codepoint > 0xFFFF) {
            return 0;
        }
        const u8* end_codes = sub + 14;
        const u8* start_codes = sub + 16 + seg_count_x2;
        const u8* deltas = sub + 16 + seg_count_x2 * 2;
        const u8* range_offsets = sub + 16 + seg_count_x2 * 3;
        u32 segment = 0;
        for (; segment < seg_count; ++segment) {
            if (static_cast<u32>(be16(end_codes + segment * 2)) >= codepoint) {
                break;
            }
        }
        if (segment >= seg_count) {
            return 0;
        }
        const u32 start = be16(start_codes + segment * 2);
        if (codepoint < start || codepoint == 0xFFFF) {
            return 0;
        }
        const u32 delta = be16(deltas + segment * 2);
        const u32 range_offset = be16(range_offsets + segment * 2);
        if (range_offset == 0) {
            glyph = (codepoint + delta) & 0xFFFFU;
        } else {
            const u32 entry = 16 + seg_count_x2 * 3 + segment * 2;
            const u32 address = entry + range_offset +
                                (codepoint - start) * 2;
            if (address + 2 > static_cast<u32>(length)) {
                return 0;
            }
            glyph = be16(sub + address);
            if (glyph != 0) {
                glyph = (glyph + delta) & 0xFFFFU;
            }
        }
    } else {
        return 0;
    }
    return glyph < face.num_glyphs ? static_cast<u16>(glyph) : 0;
}

bool append_glyph(const Face& face, u16 gid, u32 depth, const Transform& t,
                  RasterState& state)
{
    Outline& out = state.outline;
    if (depth > MAX_COMPONENT_DEPTH) {
        return false;
    }
    u32 start = 0;
    u32 end = 0;
    if (!loca_range(face, gid, start, end)) {
        return false;
    }
    if (start == end) {
        return true;
    }
    const u8* glyph = face.data + face.glyf.offset + start;
    const u32 length = end - start;
    if (length < 10) {
        return false;
    }
    const i16 num_contours = be16s(glyph);
    if (num_contours >= 0) {
        const u32 contours = static_cast<u32>(num_contours);
        if (!range_ok(length, 10, contours * 2 + 2)) {
            return false;
        }
        u32 last_point = 0;
        for (u32 index = 0; index < contours; ++index) {
            const u16 point = be16(glyph + 10 + index * 2);
            if (index == 0) {
                last_point = point;
            } else {
                if (point < last_point) {
                    return false;
                }
                last_point = point;
            }
        }
        const u32 total_points = contours == 0 ? 0 : last_point + 1;
        if (total_points == 0) {
            return true;
        }
        if (total_points > MAX_POINTS || contours > MAX_CONTOURS ||
            total_points > MAX_POINTS - out.points ||
            contours > MAX_CONTOURS - out.contours) {
            return false;
        }
        u32 position = 10 + contours * 2;
        const u32 instructions = be16(glyph + position);
        position += 2;
        if (instructions > length - position) {
            return false;
        }
        position += instructions;

        u8* flags = state.flags;
        i32* x_values = state.rawx;
        i32* y_values = state.rawy;
        u32 count = 0;
        while (count < total_points) {
            if (position >= length) {
                return false;
            }
            const u8 flag = glyph[position++];
            flags[count++] = flag;
            if ((flag & 0x08U) != 0) {
                if (position >= length) {
                    return false;
                }
                u32 repeat = glyph[position++];
                while (repeat != 0 && count < total_points) {
                    flags[count++] = flag;
                    --repeat;
                }
                if (repeat != 0) {
                    return false;
                }
            }
        }
        i32 x = 0;
        for (u32 index = 0; index < total_points; ++index) {
            const u8 flag = flags[index];
            i32 delta = 0;
            if ((flag & 0x02U) != 0) {
                if (position >= length) {
                    return false;
                }
                delta = static_cast<i32>(glyph[position++]);
                if ((flag & 0x10U) == 0) {
                    delta = -delta;
                }
            } else if ((flag & 0x10U) == 0) {
                if (!range_ok(length, position, 2)) {
                    return false;
                }
                delta = static_cast<i32>(be16s(glyph + position));
                position += 2;
            }
            x += delta;
            x_values[index] = x;
        }
        i32 y = 0;
        for (u32 index = 0; index < total_points; ++index) {
            const u8 flag = flags[index];
            i32 delta = 0;
            if ((flag & 0x04U) != 0) {
                if (position >= length) {
                    return false;
                }
                delta = static_cast<i32>(glyph[position++]);
                if ((flag & 0x20U) == 0) {
                    delta = -delta;
                }
            } else if ((flag & 0x20U) == 0) {
                if (!range_ok(length, position, 2)) {
                    return false;
                }
                delta = static_cast<i32>(be16s(glyph + position));
                position += 2;
            }
            y += delta;
            y_values[index] = y;
        }
        const u32 base = out.points;
        for (u32 index = 0; index < total_points; ++index) {
            const i64 fx = static_cast<i64>(x_values[index]) * 65536;
            const i64 fy = static_cast<i64>(y_values[index]) * 65536;
            const i64 tx = (static_cast<i64>(t.a) * fx +
                            static_cast<i64>(t.c) * fy) >> 16;
            const i64 ty = (static_cast<i64>(t.b) * fx +
                            static_cast<i64>(t.d) * fy) >> 16;
            out.x[base + index] = static_cast<i32>(tx) + t.tx;
            out.y[base + index] = static_cast<i32>(ty) + t.ty;
            out.on[base + index] = (flags[index] & 0x01U) != 0 ? 1 : 0;
        }
        for (u32 index = 0; index < contours; ++index) {
            out.contour_end[out.contours + index] =
                static_cast<u16>(base + be16(glyph + 10 + index * 2));
        }
        out.points = base + total_points;
        out.contours += contours;
        return true;
    }
    if (num_contours != -1) {
        return false;
    }

    u32 position = 10;
    u32 components = 0;
    for (;;) {
        if (++components > 64 || !range_ok(length, position, 4)) {
            return false;
        }
        const u16 flags = be16(glyph + position);
        const u16 component = be16(glyph + position + 2);
        position += 4;
        i32 arg1 = 0;
        i32 arg2 = 0;
        if ((flags & 0x0001U) != 0) {
            if (!range_ok(length, position, 4)) {
                return false;
            }
            arg1 = static_cast<i32>(be16s(glyph + position));
            arg2 = static_cast<i32>(be16s(glyph + position + 2));
            position += 4;
        } else {
            if (!range_ok(length, position, 2)) {
                return false;
            }
            arg1 = static_cast<i8>(glyph[position]);
            arg2 = static_cast<i8>(glyph[position + 1]);
            position += 2;
        }
        i32 a = 65536;
        i32 b = 0;
        i32 c = 0;
        i32 d = 65536;
        if ((flags & 0x0008U) != 0) {
            if (!range_ok(length, position, 2)) {
                return false;
            }
            const i32 value = static_cast<i32>(be16s(glyph + position)) * 4;
            a = value;
            d = value;
            position += 2;
        } else if ((flags & 0x0040U) != 0) {
            if (!range_ok(length, position, 4)) {
                return false;
            }
            a = static_cast<i32>(be16s(glyph + position)) * 4;
            d = static_cast<i32>(be16s(glyph + position + 2)) * 4;
            position += 4;
        } else if ((flags & 0x0080U) != 0) {
            if (!range_ok(length, position, 8)) {
                return false;
            }
            a = static_cast<i32>(be16s(glyph + position)) * 4;
            b = static_cast<i32>(be16s(glyph + position + 2)) * 4;
            c = static_cast<i32>(be16s(glyph + position + 4)) * 4;
            d = static_cast<i32>(be16s(glyph + position + 6)) * 4;
            position += 8;
        }
        i32 ltx = 0;
        i32 lty = 0;
        if ((flags & 0x0002U) != 0) {
            ltx = static_cast<i32>(static_cast<i64>(arg1) * 65536);
            lty = static_cast<i32>(static_cast<i64>(arg2) * 65536);
        }
        Transform child;
        child.a = mul16(t.a, a) + mul16(t.c, b);
        child.b = mul16(t.b, a) + mul16(t.d, b);
        child.c = mul16(t.a, c) + mul16(t.c, d);
        child.d = mul16(t.b, c) + mul16(t.d, d);
        child.tx = mul16(t.a, ltx) + mul16(t.c, lty) + t.tx;
        child.ty = mul16(t.b, ltx) + mul16(t.d, lty) + t.ty;
        if (!append_glyph(face, component, depth + 1, child, state)) {
            return false;
        }
        if ((flags & 0x0020U) == 0) {
            return true;
        }
    }
}

void add_edge(RasterState& state, i32 x0, i32 y0, i32 x1, i32 y1)
{
    if (y0 == y1 || state.edge_count >= MAX_EDGES) {
        return;
    }
    Edge& edge = state.edges[state.edge_count++];
    edge.x0 = x0;
    edge.y0 = y0;
    edge.x1 = x1;
    edge.y1 = y1;
}

void add_quad(RasterState& state, i32 x0, i32 y0, i32 x1, i32 y1,
              i32 x2, i32 y2)
{
    i64 dx0 = static_cast<i64>(x1) - x0;
    i64 dy0 = static_cast<i64>(y1) - y0;
    i64 dx1 = static_cast<i64>(x2) - x1;
    i64 dy1 = static_cast<i64>(y2) - y1;
    if (dx0 < 0) dx0 = -dx0;
    if (dy0 < 0) dy0 = -dy0;
    if (dx1 < 0) dx1 = -dx1;
    if (dy1 < 0) dy1 = -dy1;
    i64 length = (dx0 + dy0 + dx1 + dy1) >> 16;
    u32 steps = static_cast<u32>(length / 2) + 2;
    if (steps > 12) {
        steps = 12;
    }
    i32 prev_x = x0;
    i32 prev_y = y0;
    for (u32 step = 1; step <= steps; ++step) {
        const i64 t = (static_cast<i64>(step) << 16) / steps;
        const i32 ax = x0 + static_cast<i32>(
            (static_cast<i64>(x1 - x0) * t) >> 16);
        const i32 ay = y0 + static_cast<i32>(
            (static_cast<i64>(y1 - y0) * t) >> 16);
        const i32 bx = x1 + static_cast<i32>(
            (static_cast<i64>(x2 - x1) * t) >> 16);
        const i32 by = y1 + static_cast<i32>(
            (static_cast<i64>(y2 - y1) * t) >> 16);
        const i32 rx = ax + static_cast<i32>(
            (static_cast<i64>(bx - ax) * t) >> 16);
        const i32 ry = ay + static_cast<i32>(
            (static_cast<i64>(by - ay) * t) >> 16);
        add_edge(state, prev_x, prev_y, rx, ry);
        prev_x = rx;
        prev_y = ry;
    }
}

void rasterize_glyph(const Face& face, u16 gid, u32 pixel_height, u32 ascent,
                     RasterState& state, u8* output)
{
    for (u32 index = 0; index < pixel_height * 2; ++index) {
        output[index] = 0;
    }
    state.outline.points = 0;
    state.outline.contours = 0;
    state.edge_count = 0;
    const Transform identity{65536, 0, 0, 65536, 0, 0};
    if (!append_glyph(face, gid, 0, identity, state)) {
        return;
    }
    Outline& outline = state.outline;
    if (outline.points == 0 || outline.contours == 0) {
        return;
    }
    const i64 scale =
        ((static_cast<i64>(pixel_height) << 16) / face.units_per_em);
    const i64 baseline = static_cast<i64>(ascent) << 16;
    for (u32 index = 0; index < outline.points; ++index) {
        state.pxs[index] = static_cast<i32>(
            (static_cast<i64>(outline.x[index]) * scale) >> 16);
        state.pys[index] = static_cast<i32>(
            baseline - ((static_cast<i64>(outline.y[index]) * scale) >> 16));
    }

    for (u32 contour = 0; contour < outline.contours; ++contour) {
        const u32 start = contour == 0 ? 0
                                       : outline.contour_end[contour - 1] + 1;
        const u32 end = outline.contour_end[contour];
        if (end < start || end >= outline.points) {
            continue;
        }
        const u32 count = end - start + 1;
        if (count > MAX_CONTOUR_POINTS) {
            continue;
        }
        u32 first_on = count;
        for (u32 index = 0; index < count; ++index) {
            if (outline.on[start + index] != 0) {
                first_on = index;
                break;
            }
        }
        u32 n = 0;
        if (first_on < count) {
            n = count;
            for (u32 index = 0; index < count; ++index) {
                const u32 source = start + (first_on + index) % count;
                state.qx[index] = state.pxs[source];
                state.qy[index] = state.pys[source];
                state.qon[index] = outline.on[source];
            }
        } else {
            n = count + 1;
            const u32 last = start + count - 1;
            state.qx[0] = (state.pxs[last] + state.pxs[start]) / 2;
            state.qy[0] = (state.pys[last] + state.pys[start]) / 2;
            state.qon[0] = 1;
            for (u32 index = 0; index < count; ++index) {
                state.qx[index + 1] = state.pxs[start + index];
                state.qy[index + 1] = state.pys[start + index];
                state.qon[index + 1] = 0;
            }
        }
        i32 cur_x = state.qx[0];
        i32 cur_y = state.qy[0];
        u32 index = 1;
        u32 remaining = n - 1;
        while (remaining > 0) {
            const i32 px = state.qx[index];
            const i32 py = state.qy[index];
            if (state.qon[index] != 0) {
                add_edge(state, cur_x, cur_y, px, py);
                cur_x = px;
                cur_y = py;
                ++index;
                --remaining;
            } else {
                const u32 next = (index + 1 < n) ? index + 1 : 0;
                const i32 qx = state.qx[next];
                const i32 qy = state.qy[next];
                if (next == 0 || state.qon[next] != 0) {
                    add_quad(state, cur_x, cur_y, px, py, qx, qy);
                    cur_x = qx;
                    cur_y = qy;
                    if (next == 0) {
                        remaining = 0;
                    } else {
                        remaining = remaining >= 2 ? remaining - 2 : 0;
                        index += 2;
                    }
                } else {
                    const i32 mx = (px + qx) / 2;
                    const i32 my = (py + qy) / 2;
                    add_quad(state, cur_x, cur_y, px, py, mx, my);
                    cur_x = mx;
                    cur_y = my;
                    ++index;
                    --remaining;
                }
            }
        }
        if (cur_x != state.qx[0] || cur_y != state.qy[0]) {
            add_edge(state, cur_x, cur_y, state.qx[0], state.qy[0]);
        }
    }

    // 2x2 supersampling: a pixel is set when at least two of its four
    // subsamples are inside the outline.  This keeps thin diagonal strokes
    // and serif curves from disappearing at 16 px without hinting.
    for (u32 row = 0; row < pixel_height; ++row) {
        u8 coverage[TTF_CELL_WIDTH];
        for (u32 column = 0; column < TTF_CELL_WIDTH; ++column) {
            coverage[column] = 0;
        }
        for (u32 subrow = 0; subrow < 2; ++subrow) {
            const i32 yc = static_cast<i32>(
                (static_cast<i64>(row) << 16) +
                (subrow == 0 ? 0x4000 : 0xC000));
            u32 count = 0;
            for (u32 index = 0; index < state.edge_count; ++index) {
                const Edge& edge = state.edges[index];
                const bool crosses =
                    (edge.y0 <= yc && yc < edge.y1) ||
                    (edge.y1 <= yc && yc < edge.y0);
                if (!crosses || count >= MAX_CROSSINGS) {
                    continue;
                }
                const i64 dy = static_cast<i64>(edge.y1) - edge.y0;
                const i64 dx = static_cast<i64>(edge.x1) - edge.x0;
                const i64 offset = static_cast<i64>(yc - edge.y0) * dx;
                const i32 x = edge.x0 + static_cast<i32>(offset / dy);
                state.crossings[count].x = x;
                state.crossings[count].dir = edge.y1 > edge.y0 ? 1 : -1;
                ++count;
            }
            for (u32 index = 1; index < count; ++index) {
                const Crossing key = state.crossings[index];
                u32 position = index;
                while (position > 0 &&
                       state.crossings[position - 1].x > key.x) {
                    state.crossings[position] = state.crossings[position - 1];
                    --position;
                }
                state.crossings[position] = key;
            }
            for (u32 subcol = 0; subcol < 2; ++subcol) {
                i32 winding = 0;
                u32 crossing = 0;
                for (u32 column = 0; column < TTF_CELL_WIDTH; ++column) {
                    const i32 xc = static_cast<i32>(
                        (static_cast<i64>(column) << 16) +
                        (subcol == 0 ? 0x4000 : 0xC000));
                    while (crossing < count &&
                           state.crossings[crossing].x <= xc) {
                        winding += state.crossings[crossing].dir;
                        ++crossing;
                    }
                    if (winding != 0) {
                        ++coverage[column];
                    }
                }
            }
        }
        u16 bits = 0;
        for (u32 column = 0; column < TTF_CELL_WIDTH; ++column) {
            if (coverage[column] >= 2) {
                bits |= static_cast<u16>(1U << column);
            }
        }
        output[row * 2] = static_cast<u8>(bits & 0xFFU);
        output[row * 2 + 1] = static_cast<u8>(bits >> 8);
    }
}

u16 advance_width(const Face& face, u16 gid)
{
    u32 index = gid < face.num_hmetrics
                    ? static_cast<u32>(gid)
                    : static_cast<u32>(face.num_hmetrics) - 1;
    return be16(face.data + face.hmtx.offset + index * 4);
}

void copy_text(char* output, usize capacity, const char* text)
{
    if (output == nullptr || capacity == 0) {
        return;
    }
    usize position = 0;
    while (text[position] != '\0' && position + 1 < capacity) {
        output[position] = text[position];
        ++position;
    }
    output[position] = '\0';
}

void decode_name(const u8* data, u32 length, bool utf16, char* output,
                 usize capacity)
{
    if (output == nullptr || capacity == 0) {
        return;
    }
    usize position = 0;
    if (utf16) {
        for (u32 index = 0; index + 1 < length && position + 1 < capacity;
             index += 2) {
            const u16 code = be16(data + index);
            if (code == 0) {
                break;
            }
            if (code >= 0x20 && code < 0x7F) {
                output[position++] = static_cast<char>(code);
            } else if (position + 1 < capacity) {
                output[position++] = '?';
            }
        }
    } else {
        for (u32 index = 0; index < length && position + 1 < capacity;
             ++index) {
            const u8 code = data[index];
            if (code == 0) {
                break;
            }
            output[position++] =
                code >= 0x20 && code < 0x7F ? static_cast<char>(code) : '?';
        }
    }
    output[position] = '\0';
}

void parse_names(const Face& face, char* family, usize family_capacity,
                 char* style, usize style_capacity)
{
    copy_text(family, family_capacity, "TrueType");
    copy_text(style, style_capacity, "Regular");
    if (face.name.length < 6 ||
        !range_ok(face.size, face.name.offset, face.name.length)) {
        return;
    }
    const u8* table = face.data + face.name.offset;
    const u32 count = be16(table + 2);
    const u32 strings = be16(table + 4);
    if (!range_ok(face.name.length, 6, count * 12) ||
        strings > face.name.length) {
        return;
    }
    u32 best_family_score = 0;
    u32 best_family_offset = 0;
    u32 best_family_length = 0;
    u32 best_family_utf16 = 0;
    u32 best_style_score = 0;
    u32 best_style_offset = 0;
    u32 best_style_length = 0;
    u32 best_style_utf16 = 0;
    for (u32 index = 0; index < count; ++index) {
        const u8* record = table + 6 + index * 12;
        const u16 platform = be16(record);
        const u16 encoding = be16(record + 2);
        const u16 name_id = be16(record + 6);
        const u32 length = be16(record + 8);
        const u32 offset = be16(record + 10);
        if (name_id != 1 && name_id != 2) {
            continue;
        }
        if (!range_ok(face.name.length, strings + offset, length)) {
            continue;
        }
        u32 score = 0;
        bool utf16 = false;
        if (platform == 3 && (encoding == 0 || encoding == 1 ||
                              encoding == 10)) {
            score = 2;
            utf16 = true;
        } else if (platform == 1 && encoding == 0) {
            score = 1;
        } else {
            continue;
        }
        if (name_id == 1) {
            if (score > best_family_score) {
                best_family_score = score;
                best_family_offset = strings + offset;
                best_family_length = length;
                best_family_utf16 = utf16 ? 1 : 0;
            }
        } else if (score > best_style_score) {
            best_style_score = score;
            best_style_offset = strings + offset;
            best_style_length = length;
            best_style_utf16 = utf16 ? 1 : 0;
        }
    }
    if (best_family_score != 0) {
        decode_name(table + best_family_offset, best_family_length,
                    best_family_utf16 != 0, family, family_capacity);
    }
    if (best_style_score != 0) {
        decode_name(table + best_style_offset, best_style_length,
                    best_style_utf16 != 0, style, style_capacity);
    }
    if (family[0] == '\0') {
        copy_text(family, family_capacity, "TrueType");
    }
    if (style[0] == '\0') {
        copy_text(style, style_capacity, "Regular");
    }
}

} // namespace

bool ttf_rasterize_ascii(const u8* blob, usize size, u32 pixel_height,
                         u8* glyphs, usize glyph_capacity,
                         u8* advances, usize advance_capacity,
                         u16& ascent, u16& descent,
                         char* family, usize family_capacity,
                         char* style, usize style_capacity)
{
    if (blob == nullptr || glyphs == nullptr || advances == nullptr ||
        pixel_height < 6 || pixel_height > 16 ||
        glyph_capacity < TTF_GLYPH_COUNT * 2 * pixel_height ||
        advance_capacity < TTF_GLYPH_COUNT) {
        return false;
    }
    Face face;
    if (!parse_face(blob, size, face)) {
        return false;
    }
    RasterState* state =
        static_cast<RasterState*>(heap::allocate(sizeof(RasterState)));
    if (state == nullptr) {
        return false;
    }
    i32 asc = (face.ascender * static_cast<i32>(pixel_height) +
               static_cast<i32>(face.units_per_em) / 2) /
              static_cast<i32>(face.units_per_em);
    if (asc < 1) {
        asc = 1;
    }
    if (asc >= static_cast<i32>(pixel_height)) {
        asc = static_cast<i32>(pixel_height) - 1;
    }
    ascent = static_cast<u16>(asc);
    descent = static_cast<u16>(pixel_height - static_cast<u32>(asc));

    for (u32 index = 0; index < TTF_GLYPH_COUNT; ++index) {
        const u32 codepoint = TTF_FIRST_CODEPOINT + index;
        const u16 gid = cmap_lookup(face, codepoint);
        u8* output = glyphs + static_cast<usize>(index) * 2 * pixel_height;
        rasterize_glyph(face, gid, pixel_height, static_cast<u32>(asc),
                        *state, output);
        const u32 width = advance_width(face, gid);
        u32 pixels = (width * pixel_height + face.units_per_em / 2) /
                     face.units_per_em;
        if (pixels < 1) {
            pixels = 1;
        }
        if (pixels > TTF_CELL_WIDTH) {
            pixels = TTF_CELL_WIDTH;
        }
        advances[index] = static_cast<u8>(pixels);
    }
    parse_names(face, family, family_capacity, style, style_capacity);
    heap::deallocate(state);
    return true;
}

} // namespace cufont
} // namespace cu
