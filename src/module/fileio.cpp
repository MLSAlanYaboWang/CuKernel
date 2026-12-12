#include "fileio.hpp"

#include "fat32.hpp"
#include "file.hpp"

namespace cu {
namespace fileio {

bool read(const char* path, void* buffer, usize capacity, usize& size)
{
    size = 0;
    if (path == nullptr || buffer == nullptr) {
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    const usize length = file.size();
    if (length > capacity) {
        file.close();
        return false;
    }
    const isize got = file.read(buffer, length);
    file.close();
    if (got != static_cast<isize>(length)) {
        return false;
    }
    size = length;
    return true;
}

bool write(const char* path, const void* buffer, usize size, u32 flags)
{
    if (path == nullptr || (buffer == nullptr && size != 0)) {
        return false;
    }
    fat32::Entry existing;
    if (fat32::lookup(path, existing)) {
        if (existing.directory) {
            return false;
        }
    } else if (!fat32::create_file(path)) {
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    if (flags == WRITE_TRUNCATE) {
        if (!file.truncate(0)) {
            file.close();
            return false;
        }
    } else {
        if (!file.seek(file.size())) {
            file.close();
            return false;
        }
    }
    const u8* bytes = static_cast<const u8*>(buffer);
    usize written = 0;
    while (written < size) {
        usize chunk = size - written;
        if (chunk > 4096) {
            chunk = 4096;
        }
        const isize result = file.write(bytes + written, chunk);
        if (result <= 0) {
            file.close();
            return false;
        }
        written += static_cast<usize>(result);
    }
    file.close();
    return written == size;
}

} // namespace fileio
} // namespace cu
