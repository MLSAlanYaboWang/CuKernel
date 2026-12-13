#include "AMD64/block.hpp"
#include "AMD64/bootinfo.hpp"
#include "AMD64/console.hpp"
#include "fs.hpp"
#include "AMD64/cpu.hpp"
#include "AMD64/gdt.hpp"
#include "AMD64/heap.hpp"
#include "AMD64/idt.hpp"
#include "AMD64/interrupts.hpp"
#include "AMD64/keyboard.hpp"
#include "AMD64/kernel.hpp"
#include "AMD64/lib.hpp"
#include "AMD64/memory.hpp"
#include "AMD64/mouse.hpp"
#include "module.hpp"
#include "process.hpp"
#include "snapshot.hpp"
#include "net.hpp"
#include "AMD64/panic.hpp"
#include "AMD64/pic.hpp"
#include "AMD64/pit.hpp"
#include "AMD64/serial.hpp"
#include "AMD64/shell.hpp"
#include "AMD64/types.hpp"
#include "AMD64/usb.hpp"
#include "AMD64/vmm.hpp"
#include "thread.hpp"
#include "version.hpp"

namespace {

using namespace cu;

void print_banner()
{
    console::set_color(console::Color::Yellow, console::Color::Black);
    console::write(CUKERNEL_NAME " " CUKERNEL_RELEASE_STRING " ("
                   CUKERNEL_CODENAME ")\n");
    console::set_color(console::Color::LightCyan, console::Color::Black);
    console::write("64-bit " CUKERNEL_ARCH_STRING " kernel - "
                   CUKERNEL_STAGE_STRING "\n");
    console::reset_color();
    console::put('\n');
}

} // namespace

extern "C" [[noreturn]] void kernel_main(cu::BootInfo* boot_info)
{
    cu::serial::initialize();
    cu::console::initialize(boot_info);
    print_banner();

    if (boot_info == nullptr) {
        cu::panic("boot loader supplied a null BootInfo pointer");
    }
    if (boot_info->magic != cu::BOOTINFO_MAGIC) {
        cu::panic("invalid BootInfo signature: 0x%x", boot_info->magic);
    }
    if (boot_info->version != cu::BOOTINFO_VERSION) {
        cu::panic("unsupported BootInfo version: %u", boot_info->version);
    }
    if (boot_info->higher_half_base != cu::HIGHER_HALF_BASE) {
        cu::panic("unexpected higher-half base: 0x%llx",
                  static_cast<unsigned long long>(boot_info->higher_half_base));
    }

    cu::console::printf("boot drive : 0x%x\n", boot_info->boot_drive);
    cu::console::printf("kernel image: 0x%llx (%llu bytes, load address 0x%llx)\n",
                        static_cast<unsigned long long>(cu::KERNEL_ENTRY_VIRTUAL),
                        static_cast<unsigned long long>(boot_info->kernel_image_size),
                        static_cast<unsigned long long>(boot_info->kernel_physical_address));
    cu::console::printf("firmware map: %u entries at 0x%llx\n\n",
                        boot_info->memory_map_count,
                        static_cast<unsigned long long>(boot_info->memory_map_address));

    cu::gdt::initialize();
    cu::console::write("[ok] GDT, TSS, and interrupt stacks\n");

    cu::idt::initialize();
    cu::console::write("[ok] IDT: 256 entries, 32 exception + 16 IRQ gates\n");

    cu::pic::initialize();
    cu::console::write("[ok] 8259 PIC remapped to 0x20/0x28\n");

    cu::keyboard::initialize();
    cu::console::write("[ok] PS/2 keyboard controller\n");

    cu::mouse::initialize();
    cu::console::write(cu::mouse::available()
                           ? "[ok] PS/2 mouse on IRQ12\n"
                           : "[warn] PS/2 mouse not detected\n");

    cu::pit::initialize(100);
    cu::console::write("[ok] PIT configured for 100 Hz\n");

    cu::memory::initialize(*boot_info);
    const cu::u64 frame_probe = cu::memory::allocate_frame();
    if (frame_probe == 0) {
        cu::panic("physical frame allocator returned no memory");
    }
    cu::memory::release_frame(frame_probe);

    if (!cu::vmm::initialize(*boot_info)) {
        cu::panic("kernel page-table initialization failed");
    }
    cu::u64 kernel_physical = 0;
    if (!cu::vmm::translate(cu::KERNEL_ENTRY_VIRTUAL, kernel_physical)) {
        cu::panic("kernel virtual address is not mapped");
    }

    cu::console::printf("[ok] frame bitmap: %llu free (%llu MiB mapped), "
                        "%llu MiB usable\n",
                        static_cast<unsigned long long>(cu::memory::free_frames()),
                        static_cast<unsigned long long>(cu::memory::free_frames() * 4 /
                                                        1024),
                        static_cast<unsigned long long>(cu::memory::usable_bytes() /
                                                        (1024 * 1024)));
    cu::console::printf("[ok] allocator probe: 0x%llx\n",
                        static_cast<unsigned long long>(frame_probe));
    cu::console::printf("[ok] kernel page tables: CR3=0x%llx, %llu frames, "
                        "kernel -> 0x%llx\n",
                        static_cast<unsigned long long>(cu::vmm::pml4_frame()),
                        static_cast<unsigned long long>(cu::vmm::table_frames()),
                        static_cast<unsigned long long>(kernel_physical));
    cu::console::write("[ok] long mode active, kernel-owned 1 GiB identity "
                       "+ 1 GiB higher-half map\n");

    if (!cu::heap::initialize()) {
        cu::panic("kernel heap initialization failed");
    }
    const cu::heap::Statistics heap_stats = cu::heap::statistics();
    cu::console::printf("[ok] kernel heap: 0x%llx, %llu KiB mapped, "
                        "%llu KiB free\n",
                        static_cast<unsigned long long>(heap_stats.virtual_base),
                        static_cast<unsigned long long>(heap_stats.mapped_bytes / 1024),
                        static_cast<unsigned long long>(heap_stats.free_bytes / 1024));

    cu::process::initialize();
    cu::snapshot::initialize();

    if (!cu::module::initialize()) {
        cu::console::write("[warn] one or more required modules failed\n");
    }
    cu::console::printf("[ok] modules: %u\n",
                        static_cast<unsigned int>(cu::module::count()));
    cu::module::list();

    cu::block::initialize(*boot_info);
    cu::console::printf("[ok] block devices: %u\n",
                        static_cast<unsigned int>(cu::block::count()));
    for (cu::u32 index = 0; index < cu::block::count(); ++index) {
        const cu::block::Device* disk = cu::block::device(index);
        if (disk == nullptr) {
            continue;
        }
        cu::console::printf("  %s: %llu MiB%s\n", disk->name,
                            static_cast<unsigned long long>(
                                disk->sector_count * cu::block::SECTOR_SIZE /
                                (1024 * 1024)),
                            disk->boot ? " (boot)" : "");
    }

    if (cu::fs::initialize()) {
        for (cu::u32 index = 0; index < cu::fs::MAX_VOLUMES; ++index) {
            if (cu::fs::mounted(index)) {
                cu::console::printf("[ok] %s: /disk%u on %s\n",
                                    cu::fs::format_name(index),
                                    static_cast<unsigned int>(index + 1),
                                    cu::fs::device_name(index));
            }
        }
    } else {
        cu::console::write("[warn] no filesystem mounted; use 'format diskN'\n");
    }

    cu::pic::unmask(cu::pic::IRQ_TIMER);
    cu::pic::unmask(cu::pic::IRQ_KEYBOARD);
    cu::pic::unmask(cu::pic::IRQ_MOUSE);
    cpu_sti();

    if (!cu::thread::initialize()) {
        cu::panic("kernel thread scheduler initialization failed");
    }
    cu::net::initialize();

    // UHCI enumeration uses the scheduler timer for reset delays.
    cu::usb::initialize();
    if (cu::usb::mouse_available()) {
        cu::console::write("[ok] USB HID mouse\n");
    }

    cu::console::write("\nInterrupts enabled. Type 'Help' for commands.\n\n");
    cu::shell::run(*boot_info);

    cpu_halt_forever();
}
