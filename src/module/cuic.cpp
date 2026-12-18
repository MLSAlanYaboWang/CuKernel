#include "cuic.hpp"
#include "cuformat.hpp"
#include "lib.hpp"

namespace cu {
namespace cuic {

namespace {

u16 read_u16(const u8* data, usize offset)
{
    return static_cast<u16>(data[offset]) |
           static_cast<u16>(static_cast<u16>(data[offset + 1]) << 8);
}

u32 read_u32(const u8* data, usize offset)
{
    return static_cast<u32>(data[offset]) |
           (static_cast<u32>(data[offset + 1]) << 8) |
           (static_cast<u32>(data[offset + 2]) << 16) |
           (static_cast<u32>(data[offset + 3]) << 24);
}

void member_name(char* output, usize capacity, u32 size)
{
    usize position = 0;
    u32 value = size;
    char digits[8];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0 && count < sizeof(digits));
    while (count != 0 && position + 1 < capacity) {
        output[position++] = digits[--count];
    }
    const char suffix[] = "x";
    for (usize index = 0; suffix[index] != '\0' && position + 1 < capacity;
         ++index) {
        output[position++] = suffix[index];
    }
    value = size;
    count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0 && count < sizeof(digits));
    while (count != 0 && position + 1 < capacity) {
        output[position++] = digits[--count];
    }
    const char extension[] = ".rgba";
    for (usize index = 0; extension[index] != '\0' &&
                          position + 1 < capacity; ++index) {
        output[position++] = extension[index];
    }
    output[position] = '\0';
}

bool try_size(const u8* container, usize container_size, u32 size,
              u8* storage, usize storage_capacity, Icon& icon)
{
    char name[24];
    member_name(name, sizeof(name), size);
    usize written = 0;
    if (!cuformat::extract_member(container, container_size, name, storage,
                                  storage_capacity, written)) {
        return false;
    }
    if (written < RGBA_HEADER_SIZE || read_u32(storage, 0) != RGBA_MAGIC ||
        read_u16(storage, 4) != 1 || read_u16(storage, 6) != RGBA_HEADER_SIZE) {
        return false;
    }
    const u32 width = read_u32(storage, 8);
    const u32 height = read_u32(storage, 12);
    if (width != size || height != size ||
        written != RGBA_HEADER_SIZE +
                       static_cast<usize>(width) * height * 4) {
        return false;
    }
    icon.width = width;
    icon.height = height;
    icon.pixels = storage + RGBA_HEADER_SIZE;
    return true;
}

} // namespace

bool load_rgba(const u8* container, usize container_size, u32 requested_size,
               u8* storage, usize storage_capacity, Icon& icon)
{
    icon.width = 0;
    icon.height = 0;
    icon.pixels = nullptr;
    if (container == nullptr || container_size == 0 || storage == nullptr) {
        return false;
    }

    // Prefer the requested size, then larger sizes, then smaller ones.
    u32 order[3];
    u32 count = 0;
    for (u32 index = 0; index < 3; ++index) {
        if (SIZES[index] >= requested_size) {
            order[count++] = SIZES[index];
        }
    }
    for (u32 index = 3; index != 0; --index) {
        if (SIZES[index - 1] < requested_size) {
            order[count++] = SIZES[index - 1];
        }
    }
    for (u32 index = 0; index < count; ++index) {
        if (try_size(container, container_size, order[index], storage,
                     storage_capacity, icon)) {
            return true;
        }
    }
    return false;
}

} // namespace cuic
} // namespace cu
