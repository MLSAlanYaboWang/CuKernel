// CuKernel UEFI loader.
//
// The loader intentionally reproduces the BIOS stage-2 contract so that the
// kernel source is loader-neutral:
//   * a packed cu::BootInfo record with the firmware memory map
//   * the kernel image copied to physical 0x00100000
//   * identity and higher-half mappings in CR3
//   * entry at 0xFFFFFFFF80100000 with RDI pointing at BootInfo
//
// Boot services are used only to allocate the loader's private pages, obtain
// the memory map, and call ExitBootServices. Page tables and the BootInfo
// block are kept below 1 GiB so the kernel's own first-1-GiB identity map
// still reaches them after vmm::initialize() replaces CR3.

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;
using u64 = unsigned long long;
using usize = __SIZE_TYPE__;
using uptr_base = __UINTPTR_TYPE__;

// The kernel binary is embedded as a read-only data blob by the build.
extern "C" const u8 cu_kernel_blob_start[];
extern "C" const u8 cu_kernel_blob_end[];

namespace {

// ---------------------------------------------------------------------------
// Minimal UEFI definitions
// ---------------------------------------------------------------------------

constexpr u64 EFI_SUCCESS = 0;
constexpr u64 EFI_BUFFER_TOO_SMALL = 0x8000000000000005ULL;

constexpr u32 EFI_ALLOCATE_MAX_ADDRESS = 1;
constexpr u32 EFI_LOADER_DATA = 2;

constexpr u32 EFI_MEMORY_RESERVED = 0;
constexpr u32 EFI_MEMORY_LOADER_CODE = 1;
constexpr u32 EFI_MEMORY_LOADER_DATA = 2;
constexpr u32 EFI_MEMORY_BOOT_SERVICES_CODE = 3;
constexpr u32 EFI_MEMORY_BOOT_SERVICES_DATA = 4;
constexpr u32 EFI_MEMORY_RUNTIME_SERVICES_CODE = 5;
constexpr u32 EFI_MEMORY_RUNTIME_SERVICES_DATA = 6;
constexpr u32 EFI_MEMORY_CONVENTIONAL = 7;
constexpr u32 EFI_MEMORY_UNUSABLE = 8;
constexpr u32 EFI_MEMORY_ACPI_RECLAIM = 9;
constexpr u32 EFI_MEMORY_ACPI_NVS = 10;
constexpr u32 EFI_MEMORY_MMIO = 11;
constexpr u32 EFI_MEMORY_MMIO_PORT_SPACE = 12;
constexpr u32 EFI_MEMORY_PAL_CODE = 13;
constexpr u32 EFI_MEMORY_PERSISTENT = 14;

struct TableHeader {
    u64 signature;
    u32 revision;
    u32 header_size;
    u32 crc32;
    u32 reserved;
};

struct MemoryDescriptor {
    u32 type;
    u32 padding;
    u64 physical_start;
    u64 virtual_start;
    u64 number_of_pages;
    u64 attribute;
};

static_assert(sizeof(TableHeader) == 24, "EFI table header layout changed");
static_assert(sizeof(MemoryDescriptor) == 40, "EFI memory descriptor layout changed");

// Only the entries used by the loader are named. The reserved and placeholder
// members preserve the UEFI Boot Services table layout.
struct BootServices {
    TableHeader header;
    void* raise_tpl;
    void* restore_tpl;
    u64 (*allocate_pages)(u32, u32, u64, u64*);
    u64 (*free_pages)(u64, u64);
    u64 (*get_memory_map)(u64*, MemoryDescriptor*, u64*, u64*, u32*);
    u64 (*allocate_pool)(u32, u64, void**);
    u64 (*free_pool)(void*);
    void* create_event;
    void* set_timer;
    void* wait_for_event;
    void* signal_event;
    void* close_event;
    void* check_event;
    void* install_protocol_interface;
    void* reinstall_protocol_interface;
    void* uninstall_protocol_interface;
    void* handle_protocol;
    void* reserved;
    void* register_protocol_notify;
    void* locate_handle;
    void* locate_device_path;
    void* install_configuration_table;
    void* load_image;
    void* start_image;
    void* exit;
    void* unload_image;
    u64 (*exit_boot_services)(void*, u64);
    void* get_next_monotonic_count;
    void* stall;
    void* set_watchdog_timer;
    void* connect_controller;
    void* disconnect_controller;
    void* open_protocol;
    void* close_protocol;
    void* open_protocol_information;
    void* protocols_per_handle;
    void* locate_handle_buffer;
    u64 (*locate_protocol)(const void*, void*, void**);
};

struct ConfigurationTable {
    u8 vendor_guid[16];
    void* vendor_table;
};

struct SystemTable {
    TableHeader header;
    u16* firmware_vendor;
    u32 firmware_revision;
    u32 padding;
    void* console_in_handle;
    void* con_in;
    void* console_out_handle;
    void* con_out;
    void* standard_error_handle;
    void* std_err;
    void* runtime_services;
    BootServices* boot_services;
    u64 number_of_table_entries;
    ConfigurationTable* configuration_table;
};

static_assert(__builtin_offsetof(SystemTable, boot_services) == 96,
              "EFI system table layout changed");

struct Guid {
    u32 data1;
    u16 data2;
    u16 data3;
    u8 data4[8];
};

constexpr Guid GRAPHICS_OUTPUT_PROTOCOL_GUID = {
    0x9042a9de,
    0x23dc,
    0x4a38,
    {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a},
};

struct PixelBitmask {
    u32 red;
    u32 green;
    u32 blue;
    u32 reserved;
};

struct GraphicsOutputModeInfo {
    u32 version;
    u32 horizontal_resolution;
    u32 vertical_resolution;
    u32 pixel_format;
    PixelBitmask pixel_information;
    u32 pixels_per_scan_line;
};

struct GraphicsOutputMode {
    u32 max_mode;
    u32 mode;
    GraphicsOutputModeInfo* info;
    u64 size_of_info;
    u64 frame_buffer_base;
    u64 frame_buffer_size;
};

struct GraphicsOutputProtocol {
    void* query_mode;
    void* set_mode;
    void* blt;
    GraphicsOutputMode* mode;
};

struct E820Entry {
    u64 base;
    u64 length;
    u32 type;
    u32 acpi_extended_attributes;
} __attribute__((packed));

struct BootInfo {
    u32 magic;
    u32 version;
    u64 memory_map_address;
    u32 memory_map_count;
    u32 boot_drive;
    u64 kernel_physical_address;
    u64 kernel_image_size;
    u64 higher_half_base;
    u64 framebuffer_address;
    u64 framebuffer_size;
    u32 framebuffer_width;
    u32 framebuffer_height;
    u32 framebuffer_pixels_per_scanline;
    u32 framebuffer_format;
} __attribute__((packed));

static_assert(sizeof(E820Entry) == 24, "CuKernel E820 layout changed");
static_assert(sizeof(BootInfo) == 80, "CuKernel BootInfo layout changed");

// ---------------------------------------------------------------------------
// Kernel constants, shared with the BIOS path by contract
// ---------------------------------------------------------------------------

constexpr u32 BOOTINFO_MAGIC = 0x314B7543U;
constexpr u32 BOOTINFO_VERSION = 2;
constexpr u64 HIGHER_HALF_BASE = 0xFFFFFFFF80000000ULL;
constexpr u64 KERNEL_ENTRY_VIRTUAL = 0xFFFFFFFF80100000ULL;
constexpr u64 KERNEL_PHYSICAL = 0x00100000ULL;
constexpr u64 PAGE_SIZE = 4096;

// Both the BootInfo block and the page tables must stay below the kernel's
// first-1-GiB identity map.
constexpr u64 MAX_LOW_ADDRESS = 0x3FFF0000ULL;
constexpr u64 PAGE_TABLE_PAGES = 4;
constexpr u64 BOOTINFO_PAGES = 16;
constexpr u64 BOOTINFO_MAP_OFFSET = 128;
constexpr usize MAP_BUFFER_BYTES = 64 * 1024;
constexpr usize MAX_RESERVED_RANGES = 4;

struct ReservedRange {
    u64 base;
    u64 length;
};

alignas(8) u8 g_map_buffer[MAP_BUFFER_BYTES];
ReservedRange g_reserved[MAX_RESERVED_RANGES];
u32 g_reserved_count = 0;
E820Entry* g_entries = nullptr;
u32 g_entry_count = 0;
u32 g_entry_capacity = 0;

u64 g_framebuffer_address = 0;
u64 g_framebuffer_size = 0;
u32 g_framebuffer_width = 0;
u32 g_framebuffer_height = 0;
u32 g_framebuffer_stride = 0;
u32 g_framebuffer_format = 0;

// ---------------------------------------------------------------------------
// Port I/O and serial diagnostics
// ---------------------------------------------------------------------------

inline void outb(u16 port, u8 value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

inline u8 inb(u16 port)
{
    u8 value = 0;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

void serial_initialize()
{
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x80);
    outb(0x3F8, 0x01);
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x03);
    outb(0x3FA, 0xC7);
    outb(0x3FC, 0x0B);
}

void serial_put(char value)
{
    while ((inb(0x3FD) & 0x20) == 0) {
    }
    outb(0x3F8, static_cast<u8>(value));
}

void serial_write(const char* text)
{
    while (*text != '\0') {
        serial_put(*text++);
    }
}

// QEMU debug console (port 0xE9), captured with -debugcon file:...
void debug_write(const char* text)
{
    while (*text != '\0') {
        outb(0xE9, static_cast<u8>(*text++));
    }
}

void serial_write_hex(u64 value)
{
    static const char digits[] = "0123456789abcdef";
    serial_write("0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        serial_put(digits[(value >> shift) & 0xF]);
    }
}

void serial_write_u32(u32 value)
{
    char buffer[10];
    usize length = 0;
    do {
        buffer[length++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (length != 0) {
        serial_put(buffer[--length]);
    }
}

[[noreturn]] void fail(const char* message, u64 status)
{
    debug_write("UEFI FAIL: ");
    debug_write(message);
    debug_write("\r\n");
    serial_write("CuKernel UEFI loader: ");
    serial_write(message);
    if (status != EFI_SUCCESS) {
        serial_write(" (status ");
        serial_write_hex(status);
        serial_write(")");
    }
    serial_write("\r\n");
    for (;;) {
        __asm__ __volatile__("cli; hlt");
    }
}

// ---------------------------------------------------------------------------
// Memory helpers
// ---------------------------------------------------------------------------

void zero_bytes(void* destination, usize count)
{
    volatile u8* bytes = static_cast<volatile u8*>(destination);
    for (usize index = 0; index < count; ++index) {
        bytes[index] = 0;
    }
}

void copy_bytes(void* destination, const void* source, usize count)
{
    volatile u8* target = static_cast<volatile u8*>(destination);
    const volatile u8* origin = static_cast<const volatile u8*>(source);
    for (usize index = 0; index < count; ++index) {
        target[index] = origin[index];
    }
}

bool ranges_overlap(u64 left_base, u64 left_length, u64 right_base,
                    u64 right_length)
{
    if (left_length == 0 || right_length == 0) {
        return false;
    }
    const u64 left_end = left_base + left_length;
    const u64 right_end = right_base + right_length;
    return left_base < right_end && right_base < left_end;
}

void add_reserved_range(u64 base, u64 length)
{
    if (g_reserved_count >= MAX_RESERVED_RANGES) {
        fail("reserved-range table exhausted", EFI_SUCCESS);
    }
    g_reserved[g_reserved_count].base = base;
    g_reserved[g_reserved_count].length = length;
    ++g_reserved_count;
}

u32 e820_type_for_efi(u32 type)
{
    switch (type) {
    case EFI_MEMORY_LOADER_CODE:
    case EFI_MEMORY_LOADER_DATA:
    case EFI_MEMORY_BOOT_SERVICES_CODE:
    case EFI_MEMORY_BOOT_SERVICES_DATA:
    case EFI_MEMORY_CONVENTIONAL:
    case EFI_MEMORY_PERSISTENT:
        return 1; // usable
    case EFI_MEMORY_ACPI_RECLAIM:
        return 3;
    case EFI_MEMORY_ACPI_NVS:
        return 4;
    case EFI_MEMORY_UNUSABLE:
        return 5;
    case EFI_MEMORY_RESERVED:
    case EFI_MEMORY_RUNTIME_SERVICES_CODE:
    case EFI_MEMORY_RUNTIME_SERVICES_DATA:
    case EFI_MEMORY_MMIO:
    case EFI_MEMORY_MMIO_PORT_SPACE:
    case EFI_MEMORY_PAL_CODE:
    default:
        return 2; // reserved
    }
}

bool append_entry(u64 base, u64 length, u32 type)
{
    if (length == 0) {
        return true;
    }

    if (g_entry_count != 0) {
        E820Entry& previous = g_entries[g_entry_count - 1];
        if (previous.type == type && previous.base + previous.length == base) {
            previous.length += length;
            return true;
        }
    }

    if (g_entry_count >= g_entry_capacity) {
        return false;
    }

    E820Entry& entry = g_entries[g_entry_count++];
    entry.base = base;
    entry.length = length;
    entry.type = type;
    entry.acpi_extended_attributes = 1;
    return true;
}

// Applies the loader's reserved ranges by splitting a firmware range into
// pieces and marking only the overlapping pieces reserved.
bool emit_split_range(u64 base, u64 end, u32 type)
{
    u64 cursor = base;
    while (cursor < end) {
        u64 next = end;
        u32 segment_type = type;

        for (u32 index = 0; index < g_reserved_count; ++index) {
            const u64 reserved_base = g_reserved[index].base;
            const u64 reserved_end =
                g_reserved[index].base + g_reserved[index].length;

            if (reserved_end <= cursor || reserved_base >= next) {
                continue;
            }
            if (cursor >= reserved_base && cursor < reserved_end) {
                segment_type = 2;
                if (reserved_end < next) {
                    next = reserved_end;
                }
            } else if (reserved_base > cursor && reserved_base < next) {
                next = reserved_base;
            }
        }

        if (!append_entry(cursor, next - cursor, segment_type)) {
            return false;
        }
        cursor = next;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Loader stages
// ---------------------------------------------------------------------------

struct PageTables {
    u64 physical;
    u64* pml4;
};

// Locate the GOP and remember its current linear framebuffer. Bitmask and
// blt-only modes are left to the serial console.
void query_framebuffer(BootServices* boot_services)
{
    void* interface = nullptr;
    const u64 status = boot_services->locate_protocol(
        &GRAPHICS_OUTPUT_PROTOCOL_GUID, nullptr, &interface);
    if (status != EFI_SUCCESS || interface == nullptr) {
        return;
    }

    GraphicsOutputProtocol* gop =
        static_cast<GraphicsOutputProtocol*>(interface);
    if (gop->mode == nullptr || gop->mode->info == nullptr) {
        return;
    }

    const u32 format = gop->mode->info->pixel_format;
    if (format != 0 && format != 1) {
        return;
    }

    g_framebuffer_address = gop->mode->frame_buffer_base;
    g_framebuffer_size = gop->mode->frame_buffer_size;
    g_framebuffer_width = gop->mode->info->horizontal_resolution;
    g_framebuffer_height = gop->mode->info->vertical_resolution;
    g_framebuffer_stride = gop->mode->info->pixels_per_scan_line;
    g_framebuffer_format = format;
    debug_write("UEFI framebuffer found\r\n");
}

PageTables build_page_tables(u64 physical)
{
    u64* pml4 = reinterpret_cast<u64*>(static_cast<uptr_base>(physical));
    u64* low_pdpt = pml4 + 512;
    u64* high_pdpt = low_pdpt + 512;
    u64* high_pd = high_pdpt + 512;

    zero_bytes(pml4, PAGE_TABLE_PAGES * PAGE_SIZE);

    pml4[0] = physical + 1 * PAGE_SIZE | 0x03;
    pml4[511] = physical + 2 * PAGE_SIZE | 0x03;

    // Identity-map the first 512 GiB with 1 GiB leaves. This keeps the UEFI
    // application itself mapped across the CR3 switch regardless of where the
    // firmware placed it.
    for (u64 index = 0; index < 512; ++index) {
        low_pdpt[index] = index * 0x40000000ULL | 0x83;
    }

    high_pdpt[510] = physical + 3 * PAGE_SIZE | 0x03;
    for (u64 index = 0; index < 512; ++index) {
        high_pd[index] = index * 0x200000ULL | 0x83;
    }

    PageTables tables;
    tables.physical = physical;
    tables.pml4 = pml4;
    return tables;
}

} // namespace

extern "C" [[noreturn]] void uefi_enter_kernel(u64 pml4_physical,
                                               u64 kernel_entry,
                                               u64 boot_info);

extern "C" u64 efi_main(void* image_handle, SystemTable* system_table)
{
    serial_initialize();
    debug_write("UEFI enter\r\n");
    serial_write("CuKernel UEFI loader\r\n");

    if (system_table == nullptr || system_table->boot_services == nullptr) {
        fail("firmware supplied no system table", EFI_SUCCESS);
    }

    BootServices* boot_services = system_table->boot_services;

    // Private pages: page tables and the BootInfo block with its E820 map.
    u64 page_table_physical = MAX_LOW_ADDRESS;
    u64 status = boot_services->allocate_pages(
        EFI_ALLOCATE_MAX_ADDRESS, EFI_LOADER_DATA, PAGE_TABLE_PAGES,
        &page_table_physical);
    if (status != EFI_SUCCESS) {
        fail("page-table allocation failed", status);
    }
    if (page_table_physical + PAGE_TABLE_PAGES * PAGE_SIZE > 0x40000000ULL) {
        fail("page tables were allocated above 1 GiB", EFI_SUCCESS);
    }

    u64 bootinfo_physical = MAX_LOW_ADDRESS;
    status = boot_services->allocate_pages(
        EFI_ALLOCATE_MAX_ADDRESS, EFI_LOADER_DATA, BOOTINFO_PAGES,
        &bootinfo_physical);
    if (status != EFI_SUCCESS) {
        fail("boot information allocation failed", status);
    }
    if (bootinfo_physical + BOOTINFO_PAGES * PAGE_SIZE > 0x40000000ULL) {
        fail("boot information was allocated above 1 GiB", EFI_SUCCESS);
    }

    add_reserved_range(page_table_physical, PAGE_TABLE_PAGES * PAGE_SIZE);
    add_reserved_range(bootinfo_physical, BOOTINFO_PAGES * PAGE_SIZE);
    debug_write("UEFI pages allocated\r\n");

    query_framebuffer(boot_services);
    if (g_framebuffer_address != 0) {
        serial_write("  framebuffer: ");
        serial_write_hex(g_framebuffer_address);
        serial_write(" ");
        serial_write_u32(g_framebuffer_width);
        serial_write("x");
        serial_write_u32(g_framebuffer_height);
        serial_write(g_framebuffer_format == 0 ? " RGBX\r\n" : " BGRX\r\n");
    } else {
        serial_write("  framebuffer: unavailable\r\n");
    }

    // ExitBootServices requires a map key from the most recent GetMemoryMap.
    // Retry if the firmware reports a stale key.
    u64 map_key = 0;
    u64 descriptor_size = 0;
    u32 descriptor_version = 0;
    u64 map_size = 0;
    bool exited = false;

    for (u32 attempt = 0; attempt < 4 && !exited; ++attempt) {
        map_size = MAP_BUFFER_BYTES;
        status = boot_services->get_memory_map(
            &map_size,
            reinterpret_cast<MemoryDescriptor*>(g_map_buffer),
            &map_key, &descriptor_size, &descriptor_version);
        if (status == EFI_BUFFER_TOO_SMALL) {
            fail("firmware memory map exceeds 64 KiB", status);
        }
        if (status != EFI_SUCCESS) {
            fail("GetMemoryMap failed", status);
        }
        if (descriptor_size < sizeof(MemoryDescriptor)) {
            fail("invalid memory descriptor size", descriptor_size);
        }

        status = boot_services->exit_boot_services(image_handle, map_key);
        exited = status == EFI_SUCCESS;
    }

    if (!exited) {
        fail("ExitBootServices failed", status);
    }
    (void)descriptor_version;

    debug_write("UEFI boot services released\r\n");
    serial_write("  boot services released, converting memory map...\r\n");

    // Convert UEFI descriptors into the kernel's E820-style records.
    g_entry_count = 0;
    g_entry_capacity =
        static_cast<u32>((BOOTINFO_PAGES * PAGE_SIZE - BOOTINFO_MAP_OFFSET) /
                         sizeof(E820Entry));
    g_entries = reinterpret_cast<E820Entry*>(
        static_cast<uptr_base>(bootinfo_physical + BOOTINFO_MAP_OFFSET));

    for (u64 offset = 0; offset + descriptor_size <= map_size;
         offset += descriptor_size) {
        const MemoryDescriptor& descriptor =
            *reinterpret_cast<const MemoryDescriptor*>(g_map_buffer + offset);

        const u64 pages = descriptor.number_of_pages;
        u64 length = 0;
        if (pages > ~0ULL / PAGE_SIZE) {
            length = ~0ULL - descriptor.physical_start;
        } else {
            length = pages * PAGE_SIZE;
        }
        if (length == 0) {
            continue;
        }

        u64 end = descriptor.physical_start + length;
        if (end < descriptor.physical_start) {
            end = ~0ULL;
        }

        if (!emit_split_range(descriptor.physical_start, end,
                              e820_type_for_efi(descriptor.type))) {
            fail("converted memory map is too large", EFI_SUCCESS);
        }
    }

    serial_write("  memory map entries: ");
    serial_write_u32(g_entry_count);
    serial_write("\r\n");

    const usize kernel_size =
        static_cast<usize>(cu_kernel_blob_end - cu_kernel_blob_start);
    if (kernel_size == 0) {
        fail("embedded kernel image is empty", EFI_SUCCESS);
    }
    if (ranges_overlap(KERNEL_PHYSICAL, kernel_size,
                       reinterpret_cast<uptr_base>(cu_kernel_blob_start),
                       kernel_size) ||
        ranges_overlap(KERNEL_PHYSICAL, kernel_size, page_table_physical,
                       PAGE_TABLE_PAGES * PAGE_SIZE) ||
        ranges_overlap(KERNEL_PHYSICAL, kernel_size, bootinfo_physical,
                       BOOTINFO_PAGES * PAGE_SIZE)) {
        fail("kernel destination overlaps loader data", EFI_SUCCESS);
    }

    BootInfo* boot_info =
        reinterpret_cast<BootInfo*>(static_cast<uptr_base>(bootinfo_physical));
    zero_bytes(boot_info, sizeof(BootInfo));
    boot_info->magic = BOOTINFO_MAGIC;
    boot_info->version = BOOTINFO_VERSION;
    boot_info->memory_map_address = bootinfo_physical + BOOTINFO_MAP_OFFSET;
    boot_info->memory_map_count = g_entry_count;
    boot_info->boot_drive = 0x80;
    boot_info->kernel_physical_address = KERNEL_PHYSICAL;
    boot_info->kernel_image_size = kernel_size;
    boot_info->higher_half_base = HIGHER_HALF_BASE;
    boot_info->framebuffer_address = g_framebuffer_address;
    boot_info->framebuffer_size = g_framebuffer_size;
    boot_info->framebuffer_width = g_framebuffer_width;
    boot_info->framebuffer_height = g_framebuffer_height;
    boot_info->framebuffer_pixels_per_scanline = g_framebuffer_stride;
    boot_info->framebuffer_format = g_framebuffer_format;

    serial_write("  copying kernel to ");
    serial_write_hex(KERNEL_PHYSICAL);
    serial_write("\r\n");
    copy_bytes(reinterpret_cast<void*>(static_cast<uptr_base>(KERNEL_PHYSICAL)),
               cu_kernel_blob_start, kernel_size);
    debug_write("UEFI kernel copied\r\n");

    serial_write("  building page tables...\r\n");
    const PageTables tables = build_page_tables(page_table_physical);

    serial_write("  entering kernel at ");
    serial_write_hex(KERNEL_ENTRY_VIRTUAL);
    serial_write("\r\n");
    debug_write("UEFI entering kernel\r\n");
    uefi_enter_kernel(tables.physical, KERNEL_ENTRY_VIRTUAL, bootinfo_physical);
}
