#pragma once

#include "AMD64/fat32.hpp"
#include "AMD64/types.hpp"

namespace cu {

// Kernel-side file handle. Disk files are backed by the mounted FAT32
// volume; the loader will use this class once user address spaces exist.
class File {
public:
    enum Kind : usize {
        DiskFile = 1,
        Directory = 2,
    };

    File();
    File(Kind, const char*);
    ~File();

    File(const File&) = delete;
    File& operator=(const File&) = delete;

    bool open();
    void close();
    bool is_open() const;

    isize read(void*, usize);
    isize write(const void*, usize);
    bool seek(usize);
    bool truncate(usize);

    usize size() const;
    usize tell() const;
    Kind kind() const;
    const char* name() const;

private:
    usize m_kind;
    char* m_name;
    bool m_open;
    fat32::Entry m_entry;
    fat32::Location m_location;
    usize m_offset;
};

} // namespace cu
