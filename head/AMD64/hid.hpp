#pragma once

#include "AMD64/types.hpp"

// Minimal HID report-descriptor parser shared by the UHCI and xHCI mouse
// drivers.  It extracts the input fields a pointer needs: button bits, X/Y
// bit offsets, signedness, relative/absolute mode, logical ranges, and an
// optional report ID.
namespace cu {
namespace hid {

struct MouseLayout {
    bool valid;
    bool uses_report_id;
    u8 report_id;
    u16 report_bytes;
    u16 button_bit_offset;
    u8 button_count;
    u16 x_bit_offset;
    u16 y_bit_offset;
    u8 x_bits;
    u8 y_bits;
    bool x_signed;
    bool y_signed;
    bool x_relative;
    bool y_relative;
    i32 x_min;
    i32 x_max;
    i32 y_min;
    i32 y_max;
};

inline u32 read_item(const u8* data, u32 size)
{
    u32 value = 0;
    for (u32 index = 0; index < size; ++index) {
        value |= static_cast<u32>(data[index]) << (8 * index);
    }
    return value;
}

inline i32 sign_extend(u32 value, u32 bits)
{
    if (bits == 0 || bits >= 32) {
        return static_cast<i32>(value);
    }
    const u32 sign = 1U << (bits - 1);
    if ((value & sign) != 0) {
        value |= ~((1U << bits) - 1U);
    }
    return static_cast<i32>(value);
}

inline bool parse_mouse_report(const u8* descriptor, u32 length,
                               MouseLayout& layout)
{
    layout = MouseLayout{};
    u32 usage_page = 0;
    i32 logical_min = 0;
    i32 logical_max = 0;
    u32 report_size = 0;
    u32 report_count = 0;
    u32 report_id = 0;
    bool uses_report_id = false;
    u32 bit_offset = 0;
    u32 usages[32];
    u32 usage_count = 0;
    u32 usage_min = 0;
    bool usage_range = false;
    bool have_x = false;
    bool have_y = false;
    u16 x_offset = 0;
    u16 y_offset = 0;
    u16 button_offset = 0;
    u8 button_count = 0;
    u8 x_bits = 0;
    u8 y_bits = 0;
    bool x_relative = false;
    bool y_relative = false;
    i32 x_min = 0;
    i32 x_max = 0;
    i32 y_min = 0;
    i32 y_max = 0;

    for (u32 index = 0; index < length;) {
        const u8 prefix = descriptor[index++];
        if (prefix == 0xFE) { // long item
            if (index + 2 > length) {
                break;
            }
            const u32 size = descriptor[index];
            index += 2 + size;
            continue;
        }
        u32 size = prefix & 0x03;
        if (size == 3) {
            size = 4;
        }
        const u32 type = (prefix >> 2) & 0x03;
        const u32 tag = prefix >> 4;
        if (index + size > length) {
            break;
        }
        const u32 value = read_item(descriptor + index, size);
        index += size;

        if (type == 1) { // global item
            if (tag == 0x0) {
                usage_page = value;
            } else if (tag == 0x1) {
                logical_min = sign_extend(value, size * 8);
            } else if (tag == 0x2) {
                logical_max = sign_extend(value, size * 8);
            } else if (tag == 0x7) {
                report_size = value;
            } else if (tag == 0x8) {
                report_id = value;
                uses_report_id = true;
            } else if (tag == 0x9) {
                report_count = value;
            }
            continue;
        }
        if (type == 2) { // local item
            if (tag == 0x0) {
                if (usage_count < 32) {
                    usages[usage_count++] = value;
                }
            } else if (tag == 0x1) {
                usage_min = value;
                usage_range = true;
            } else if (tag == 0x2) {
                usage_range = true;
            }
            continue;
        }
        if (type != 0) { // reserved item type
            continue;
        }
        if (tag == 0x8) { // Input
            const bool constant = (value & 0x01) != 0;
            const bool relative = (value & 0x04) != 0;
            const u32 fields = report_size * report_count;
            if (!constant) {
                for (u32 field = 0; field < report_count; ++field) {
                    u32 usage = 0;
                    if (usage_range) {
                        usage = usage_min + field;
                    } else if (usage_count != 0) {
                        usage = usages[field < usage_count ? field
                                                          : usage_count - 1];
                    }
                    const u32 offset = bit_offset + field * report_size;
                    if (usage_page == 0x01 && usage == 0x30 && !have_x) {
                        x_offset = static_cast<u16>(offset);
                        x_bits = static_cast<u8>(report_size);
                        x_relative = relative;
                        x_min = logical_min;
                        x_max = logical_max;
                        have_x = true;
                    } else if (usage_page == 0x01 && usage == 0x31 &&
                               !have_y) {
                        y_offset = static_cast<u16>(offset);
                        y_bits = static_cast<u8>(report_size);
                        y_relative = relative;
                        y_min = logical_min;
                        y_max = logical_max;
                        have_y = true;
                    } else if (usage_page == 0x09) {
                        if (button_count == 0) {
                            button_offset = static_cast<u16>(offset);
                        }
                        ++button_count;
                    }
                }
            }
            bit_offset += fields;
            usage_count = 0;
            usage_range = false;
            continue;
        }
        if (tag == 0xC) { // End Collection
            continue;
        }
        // Collection and other main items clear the local usage list.
        usage_count = 0;
        usage_range = false;
    }

    if (!have_x || !have_y || x_bits == 0 || y_bits == 0) {
        return false;
    }
    u32 total_bits = bit_offset;
    if (uses_report_id) {
        x_offset = static_cast<u16>(x_offset + 8);
        y_offset = static_cast<u16>(y_offset + 8);
        button_offset = static_cast<u16>(button_offset + 8);
        total_bits += 8;
    }
    const u32 report_bytes = (total_bits + 7) / 8;
    if (report_bytes == 0 || report_bytes > 16) {
        return false;
    }
    layout.valid = true;
    layout.uses_report_id = uses_report_id;
    layout.report_id = static_cast<u8>(report_id);
    layout.report_bytes = static_cast<u16>(report_bytes);
    layout.button_bit_offset = button_offset;
    layout.button_count = button_count;
    layout.x_bit_offset = x_offset;
    layout.y_bit_offset = y_offset;
    layout.x_bits = x_bits;
    layout.y_bits = y_bits;
    layout.x_signed = x_min < 0;
    layout.y_signed = y_min < 0;
    layout.x_relative = x_relative;
    layout.y_relative = y_relative;
    layout.x_min = x_min;
    layout.x_max = x_max;
    layout.y_min = y_min;
    layout.y_max = y_max;
    return true;
}

inline void make_boot_layout(MouseLayout& layout)
{
    layout = MouseLayout{};
    layout.valid = true;
    layout.report_bytes = 3;
    layout.button_bit_offset = 0;
    layout.button_count = 3;
    layout.x_bit_offset = 8;
    layout.y_bit_offset = 16;
    layout.x_bits = 8;
    layout.y_bits = 8;
    layout.x_signed = true;
    layout.y_signed = true;
    layout.x_relative = true;
    layout.y_relative = true;
    layout.x_min = -128;
    layout.x_max = 127;
    layout.y_min = -128;
    layout.y_max = 127;
}

inline u32 extract_bits(const u8* data, u16 offset, u8 count)
{
    u32 value = 0;
    for (u8 bit = 0; bit < count; ++bit) {
        const u16 position = static_cast<u16>(offset + bit);
        const u8 byte = data[position >> 3];
        if ((byte & (1U << (position & 7))) != 0) {
            value |= 1U << bit;
        }
    }
    return value;
}

inline i32 normalize_axis(i32 value, i32 minimum, i32 maximum)
{
    const i64 span = static_cast<i64>(maximum) - minimum;
    i64 relative = static_cast<i64>(value) - minimum;
    if (relative < 0) {
        relative = 0;
    }
    if (relative > span) {
        relative = span;
    }
    if (span <= 0) {
        return 0;
    }
    return static_cast<i32>((relative * 32767) / span);
}

inline u16 required_bytes(const MouseLayout& layout)
{
    u16 bits = 0;
    if (layout.button_count != 0) {
        bits = static_cast<u16>(layout.button_bit_offset +
                                layout.button_count);
    }
    const u16 x_end = static_cast<u16>(layout.x_bit_offset + layout.x_bits);
    const u16 y_end = static_cast<u16>(layout.y_bit_offset + layout.y_bits);
    if (x_end > bits) {
        bits = x_end;
    }
    if (y_end > bits) {
        bits = y_end;
    }
    return static_cast<u16>((bits + 7) / 8);
}

} // namespace hid
} // namespace cu
