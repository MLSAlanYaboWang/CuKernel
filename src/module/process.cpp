#include "process.hpp"

#include "console.hpp"
#include "file.hpp"
#include "fs.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "thread.hpp"
#include "types.hpp"
#include "user.hpp"

namespace cu {
namespace process {

namespace {

constexpr u32 MAX_ARGV = 32;

struct Process {
    bool used;
    u32 id;
    u32 pid;
    u32 thread_id;
    State state;
    i32 exit_code;
    char name[MAX_NAME];
    char arguments[MAX_ARGUMENTS];
    u32 argument_offsets[MAX_ARGV];
    u32 argument_count;
    u8* image;
    usize image_size;
};

Process g_processes[MAX_PROCESSES];
u32 g_next_id = 1;
u32 g_next_pid = 1;
volatile u32 g_current_pid = 0;

const char* basename(const char* path)
{
    if (path == nullptr) {
        return "process";
    }
    const char* name = path;
    for (const char* scan = path; *scan != '\0'; ++scan) {
        if (*scan == '/' || *scan == '\\') {
            name = scan + 1;
        }
    }
    return name;
}

void copy_text(char* output, usize capacity, const char* text)
{
    usize index = 0;
    if (text != nullptr) {
        while (text[index] != '\0' && index + 1 < capacity) {
            output[index] = text[index];
            ++index;
        }
    }
    output[index] = '\0';
}

void process_entry(void* raw)
{
    Process* process = static_cast<Process*>(raw);
    if (process == nullptr || process->image == nullptr) {
        thread::exit();
    }
    g_current_pid = process->pid;
    const char* argv[MAX_ARGV];
    for (u32 index = 0; index < process->argument_count; ++index) {
        argv[index] = process->arguments + process->argument_offsets[index];
    }
    user::RunResult result{};
    (void)user::run_image_argv(process->image, process->image_size, argv,
                               process->argument_count, result);
    process->exit_code = result.loaded
                             ? (result.faulted
                                    ? 128
                                    : static_cast<i32>(result.exit_code))
                             : 127;
    process->state = State::Done;
    if (process->image != nullptr) {
        heap::deallocate(process->image);
        process->image = nullptr;
    }
    g_current_pid = 0;
    thread::exit();
}

Process* find(u32 id)
{
    for (u32 index = 0; index < MAX_PROCESSES; ++index) {
        if (g_processes[index].used && g_processes[index].id == id) {
            return &g_processes[index];
        }
    }
    return nullptr;
}

} // namespace

bool initialize()
{
    for (u32 index = 0; index < MAX_PROCESSES; ++index) {
        g_processes[index] = Process{};
    }
    g_next_id = 1;
    g_next_pid = 1;
    g_current_pid = 0;
    return true;
}

bool available()
{
    return user::available();
}

bool spawn(const char* path, const char* const* arguments, u32 argument_count,
           u32& id)
{
    id = 0;
    if (path == nullptr || !user::available()) {
        return false;
    }
    Process* slot = nullptr;
    for (u32 index = 0; index < MAX_PROCESSES; ++index) {
        if (!g_processes[index].used) {
            slot = &g_processes[index];
            break;
        }
    }
    if (slot == nullptr) {
        return false;
    }

    File file(File::DiskFile, path);
    if (!file.open() || file.size() == 0) {
        return false;
    }
    const usize size = file.size();
    u8* image = static_cast<u8*>(heap::allocate(size));
    if (image == nullptr) {
        file.close();
        return false;
    }
    const isize read = file.read(image, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(image);
        return false;
    }

    *slot = Process{};
    slot->used = true;
    slot->id = g_next_id++;
    slot->pid = g_next_pid++;
    slot->state = State::Running;
    slot->exit_code = 0;
    slot->image = image;
    slot->image_size = size;
    copy_text(slot->name, sizeof(slot->name), basename(path));

    usize position = 0;
    slot->arguments[0] = '\0';
    slot->argument_count = 0;
    // argv[0] is the program path, matching the native CuEx convention.
    const char* program = basename(path);
    const char* first_arguments[1] = {program};
    for (u32 index = 0; index < argument_count + 1; ++index) {
        const char* argument = index == 0 ? first_arguments[0]
                                          : (arguments != nullptr
                                                 ? arguments[index - 1]
                                                 : nullptr);
        if (argument == nullptr) {
            continue;
        }
        if (slot->argument_count >= MAX_ARGV) {
            break;
        }
        slot->argument_offsets[slot->argument_count++] =
            static_cast<u32>(position);
        usize argument_index = 0;
        while (argument[argument_index] != '\0' &&
               position + 1 < sizeof(slot->arguments)) {
            slot->arguments[position++] = argument[argument_index++];
        }
        slot->arguments[position++] = '\0';
    }

    const int thread_id = thread::spawn(slot->name, process_entry, slot,
                                        32768);
    if (thread_id < 0) {
        heap::deallocate(image);
        *slot = Process{};
        return false;
    }
    slot->thread_id = static_cast<u32>(thread_id);
    id = slot->id;
    return true;
}

bool wait(u32 id, i32& status)
{
    Process* process = find(id);
    status = -1;
    if (process == nullptr) {
        return false;
    }
    while (process->state == State::Running) {
        thread::sleep_ticks(1);
    }
    status = process->exit_code;
    return true;
}

bool exit_status(u32 id, i32& status)
{
    Process* process = find(id);
    status = -1;
    if (process == nullptr || process->state != State::Done) {
        return false;
    }
    status = process->exit_code;
    return true;
}

bool kill(u32 id)
{
    Process* process = find(id);
    if (process == nullptr || process->state != State::Running) {
        return false;
    }
    thread::terminate(static_cast<int>(process->thread_id));
    process->state = State::Done;
    process->exit_code = -1;
    return true;
}

u32 current_pid()
{
    return g_current_pid;
}

u32 count()
{
    u32 total = 0;
    for (u32 index = 0; index < MAX_PROCESSES; ++index) {
        if (g_processes[index].used) {
            ++total;
        }
    }
    return total;
}

bool info(u32 index, Info& out)
{
    if (index >= MAX_PROCESSES || !g_processes[index].used) {
        return false;
    }
    const Process& process = g_processes[index];
    out.id = process.id;
    out.pid = process.pid;
    out.thread_id = process.thread_id;
    out.state = process.state;
    out.exit_code = process.exit_code;
    out.name = process.name;
    return true;
}

} // namespace process
} // namespace cu
