#include "file.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "types.hpp"

namespace cu {

namespace {

char* copy_name(const char* name)
{
    if (name == nullptr) {
        return nullptr;
    }
    const usize length = strlen(name);
    char* copy = static_cast<char*>(heap::allocate(length + 1));
    if (copy == nullptr) {
        return nullptr;
    }
    memcpy(copy, name, length + 1);
    return copy;
}

} // namespace

File::File()
    : m_kind(0), m_name(nullptr), m_open(false), m_entry{}, m_location{},
      m_offset(0)
{
}

File::File(Kind kind, const char* name)
    : m_kind(static_cast<usize>(kind)), m_name(copy_name(name)),
      m_open(false), m_entry{}, m_location{}, m_offset(0)
{
}

File::~File()
{
    close();
    if (m_name != nullptr) {
        heap::deallocate(m_name);
        m_name = nullptr;
    }
}

bool File::open()
{
    if (m_name == nullptr) {
        return false;
    }
    if (!fat32::lookup(m_name, m_entry, &m_location)) {
        return false;
    }
    if ((m_kind == static_cast<usize>(Directory)) != m_entry.directory) {
        return false;
    }
    m_offset = 0;
    m_open = true;
    return true;
}

void File::close()
{
    m_open = false;
}

bool File::is_open() const
{
    return m_open;
}

isize File::read(void* buffer, usize bytes)
{
    if (!m_open || m_name == nullptr) {
        return -1;
    }
    usize read = 0;
    if (!fat32::read_at(m_entry, m_offset, buffer, bytes, read)) {
        return -1;
    }
    m_offset += read;
    return static_cast<isize>(read);
}

isize File::write(const void* buffer, usize bytes)
{
    if (!m_open || m_name == nullptr ||
        m_kind != static_cast<usize>(DiskFile)) {
        return -1;
    }
    usize written = 0;
    if (!fat32::write_at(m_entry, m_location, m_offset, buffer, bytes,
                         written)) {
        return -1;
    }
    m_offset += written;
    return static_cast<isize>(written);
}

bool File::seek(usize offset)
{
    if (!m_open || m_kind != static_cast<usize>(DiskFile) ||
        offset > 0xFFFFFFFFULL) {
        return false;
    }
    m_offset = offset;
    return true;
}

bool File::truncate(usize size)
{
    if (!m_open || m_kind != static_cast<usize>(DiskFile)) {
        return false;
    }
    if (!fat32::truncate(m_entry, m_location, size)) {
        return false;
    }
    if (m_offset > size) {
        m_offset = size;
    }
    return true;
}

usize File::size() const
{
    return m_open ? static_cast<usize>(m_entry.size) : 0;
}

usize File::tell() const
{
    return m_offset;
}

File::Kind File::kind() const
{
    return m_kind == static_cast<usize>(Directory) ? Directory : DiskFile;
}

const char* File::name() const
{
    return m_name != nullptr ? m_name : "";
}

} // namespace cu
