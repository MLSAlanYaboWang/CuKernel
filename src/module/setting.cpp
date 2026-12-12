#include "setting.hpp"

#include "fat32.hpp"
#include "file.hpp"
#include "lib.hpp"

namespace cu {
namespace setting {

namespace {

constexpr const char* PATH = "/disk1/system/settings.cfg";
constexpr const char* FALLBACK = "/disk1/settings.cfg";
constexpr const char* DIRECTORY = "/disk1/system";
constexpr usize MAX_FILE = 16 * 1024;

bool read_open(File& file, char* text, usize capacity, usize& size)
{
    const usize length = file.size();
    if (length + 1 > capacity) {
        file.close();
        return false;
    }
    const isize read = file.read(text, length);
    file.close();
    if (read != static_cast<isize>(length)) {
        return false;
    }
    text[length] = 0;
    size = length;
    return true;
}

bool read_all(char* text, usize capacity, usize& size)
{
    size = 0;
    File primary(File::DiskFile, PATH);
    if (primary.open()) {
        return read_open(primary, text, capacity, size);
    }
    File fallback(File::DiskFile, FALLBACK);
    if (fallback.open()) {
        return read_open(fallback, text, capacity, size);
    }
    return false;
}

} // namespace

bool get(const char* key, char* output, usize capacity)
{
    if (key == nullptr || output == nullptr || capacity == 0) {
        return false;
    }
    output[0] = '\0';
    char text[MAX_FILE];
    usize size = 0;
    if (!read_all(text, sizeof(text), size)) {
        return false;
    }
    const usize key_length = strlen(key);
    const char* cursor = text;
    while (*cursor != '\0') {
        const char* end = cursor;
        while (*end != '\0' && *end != '\n' && *end != '\r') {
            ++end;
        }
        const usize length = static_cast<usize>(end - cursor);
        if (length > key_length + 1 && strncmp(cursor, key, key_length) == 0 &&
            cursor[key_length] == '=') {
            usize value_length = length - key_length - 1;
            if (value_length + 1 > capacity) {
                value_length = capacity - 1;
            }
            memcpy(output, cursor + key_length + 1, value_length);
            output[value_length] = '\0';
            return true;
        }
        while (*end == '\r' || *end == '\n') {
            ++end;
        }
        cursor = end;
    }
    return false;
}

bool set(const char* key, const char* value)
{
    if (key == nullptr || value == nullptr || key[0] == '\0') {
        return false;
    }
    (void)fat32::make_directory(DIRECTORY);
    char text[MAX_FILE];
    usize size = 0;
    if (!read_all(text, sizeof(text), size)) {
        size = 0;
        text[0] = '\0';
    }
    (void)size;

    char output[MAX_FILE];
    usize position = 0;
    const usize key_length = strlen(key);
    const char* cursor = text;
    bool replaced = false;
    while (*cursor != '\0' && position + 1 < sizeof(output)) {
        const char* end = cursor;
        while (*end != '\0' && *end != '\n' && *end != '\r') {
            ++end;
        }
        const usize length = static_cast<usize>(end - cursor);
        if (length > key_length + 1 && strncmp(cursor, key, key_length) == 0 &&
            cursor[key_length] == '=') {
            if (!replaced) {
                const usize value_length = strlen(value);
                if (position + key_length + value_length + 2 > sizeof(output)) {
                    return false;
                }
                memcpy(output + position, key, key_length);
                position += key_length;
                output[position++] = '=';
                memcpy(output + position, value, value_length);
                position += value_length;
                output[position++] = '\n';
                replaced = true;
            }
        } else if (length != 0) {
            if (position + length + 1 > sizeof(output)) {
                return false;
            }
            memcpy(output + position, cursor, length);
            position += length;
            output[position++] = '\n';
        }
        while (*end == '\r' || *end == '\n') {
            ++end;
        }
        cursor = end;
    }
    if (!replaced) {
        const usize value_length = strlen(value);
        if (position + key_length + value_length + 2 > sizeof(output)) {
            return false;
        }
        memcpy(output + position, key, key_length);
        position += key_length;
        output[position++] = '=';
        memcpy(output + position, value, value_length);
        position += value_length;
        output[position++] = '\n';
    }
    output[position] = '\0';

    File file(File::DiskFile, PATH);
    if (!file.open()) {
        if (!fat32::create_file(PATH) || !file.open()) {
            return false;
        }
    }
    if (!file.truncate(0)) {
        file.close();
        return false;
    }
    const isize written = file.write(output, position);
    file.close();
    return written == static_cast<isize>(position);
}

} // namespace setting
} // namespace cu
