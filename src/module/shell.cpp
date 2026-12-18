#include "block.hpp"
#include "console.hpp"
#include "cpu.hpp"
#include "fileio.hpp"
#include "cuformat.hpp"
#include "driver.hpp"
#include "fs.hpp"
#include "file.hpp"
#include "gui.hpp"
#include "heap.hpp"
#include "keyboard.hpp"
#include "lib.hpp"
#include "memory.hpp"
#include "module.hpp"
#include "net.hpp"
#include "process.hpp"
#include "reload.hpp"
#include "serial.hpp"
#include "shell.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"
#include "user.hpp"
#include "version.hpp"
#include "vmm.hpp"

namespace cu {
namespace shell {

namespace {

constexpr usize LINE_CAPACITY = 200;
constexpr usize PATH_CAPACITY = 280;
constexpr usize COMPONENT_CAPACITY = 64;
constexpr usize MAX_COMPONENTS = 16;
constexpr u32 TERMINAL_COUNT = 10;
constexpr u32 JOB_CAPACITY = 8;
constexpr u32 CAPTURE_CAPACITY = 2048;
constexpr u32 CACHE_CAPACITY = 2048;
constexpr u32 LOG_LINES = 256;
// Storage bounds for the shell layout. The live grid is derived from the
// console backend in update_geometry(); these only size the static buffers.
constexpr u32 MAX_LOG_WIDTH = 256;
constexpr u32 MAX_LOG_ROWS = 140;
constexpr u32 MIN_COLUMNS = 20;
constexpr u32 MIN_ROWS = 8;
// Rows reserved outside the scrolling log area: work directory, two
// separators, the input line, and the status line.
constexpr u32 FIXED_ROWS = 5;
constexpr u32 MAX_MEMORY_HANDLES = 8;
constexpr u32 MAX_TASKS = 6;
constexpr u32 HISTORY_LINES = 16;
constexpr u32 MAX_TREE_ENTRIES = 24;
constexpr u32 MAX_TREE_DEPTH = 8;
constexpr usize WORKER_STACK = 65536;

constexpr u32 ROW_WORKDIR = 0;
constexpr u32 ROW_LOG_TOP = 1;

// Live layout, recomputed from console::columns()/rows() at shell start.
u32 g_log_width = 80;
u32 g_log_rows = 20;
u32 g_row_separator_top = 21;
u32 g_row_input = 22;
u32 g_row_separator_bottom = 23;
u32 g_row_status = 24;

enum class Severity : u32 {
    None = 0,
    Info,
    Warning,
    Error,
    Crash,
};

enum class ReloadState : u32 {
    None = 0,
    Pending,
    Refreshing,
};

struct LogLine {
    char text[MAX_LOG_WIDTH + 1];
    u16 length;
    u8 attribute;
};

struct CaptureCell {
    char value;
    u8 attribute;
};

struct Capture {
    CaptureCell cells[CAPTURE_CAPACITY];
    u32 length;
};

struct Job {
    char line[LINE_CAPACITY];
    u32 sequence;
};

struct Terminal {
    char cwd[PATH_CAPACITY];
    bool locked_cwd;
    Job jobs[JOB_CAPACITY];
    u32 head;
    u32 tail;
    bool running;
    u32 completed;
    u32 failed;
    int thread_id;
    char clip_path[PATH_CAPACITY];
    u8 clip_type;
};

// The "..." virtual file belongs to a directory, not to a terminal: two
// terminals working in the same directory share one cache.
constexpr u32 CACHE_SLOTS = 8;

struct DirectoryCache {
    bool used;
    u32 stamp;
    char directory[PATH_CAPACITY];
    char data[CACHE_CAPACITY];
    u32 length;
};

struct PathParts {
    u32 volume;
    char components[MAX_COMPONENTS][COMPONENT_CAPACITY];
    u32 count;
};

struct MemoryHandle {
    bool used;
    u8* data;
    usize size;
};

struct TaskRecord {
    bool used;
    int id;
    int thread_id;
    u8 state; // 1 running, 2 stopped, 3 done
    char name[24];
    char command[LINE_CAPACITY];
    char cwd[PATH_CAPACITY];
    bool locked_cwd;
};

struct JobContext {
    int terminal;
    int capture_index;
    Terminal* term;
    char* cwd;
    bool* locked_cwd;
    Severity severity;
    bool fs_locked;
};

struct DirectoryListContext {
    JobContext* context;
    const char* parent;
    u32 count;
};

struct EntryBuffer {
    fs::Entry entries[MAX_TREE_ENTRIES];
    u32 count;
    bool overflow;
};

using Handler = void (*)(JobContext&, const char*);

struct CommandEntry {
    const char* name;
    const char* alias;
    bool filesystem;
    Handler handler;
};

const BootInfo* g_boot_info = nullptr;
Terminal g_terminals[TERMINAL_COUNT];
DirectoryCache g_caches[CACHE_SLOTS];
u32 g_cache_clock = 0;
Capture g_captures[TERMINAL_COUNT + MAX_TASKS];
TaskRecord g_tasks[MAX_TASKS];
MemoryHandle g_memory[MAX_MEMORY_HANDLES];
LogLine g_log[LOG_LINES];
u32 g_log_head = 0;
u32 g_log_count = 0;
u64 g_info_count = 0;
Severity g_info_severity = Severity::None;
ReloadState g_reload_state = ReloadState::None;
bool g_dirty = true;
u32 g_focus = 0;
u32 g_round_robin = 0;
u32 g_next_sequence = 1;
int g_next_task_id = 1;
int g_fs_owner = -1;

char g_input[LINE_CAPACITY];
u32 g_input_length = 0;
char g_history[HISTORY_LINES][LINE_CAPACITY];
u32 g_history_count = 0;
u32 g_history_next = 0;

char g_displayed[MAX_LOG_ROWS][MAX_LOG_WIDTH];
u8 g_displayed_attribute[MAX_LOG_ROWS];
bool g_displayed_valid[MAX_LOG_ROWS];

// Forward declarations for helpers used across the command table.
void command_help(JobContext&, const char*);
void command_info(JobContext&, const char*);
void command_list_modules(JobContext&, const char*);
void command_memory(JobContext&, const char*);
void command_virtual_memory(JobContext&, const char*);
void command_heap(JobContext&, const char*);
void command_uptime(JobContext&, const char*);
void command_disks(JobContext&, const char*);
void command_drivers(JobContext&, const char*);
void command_sector(JobContext&, const char*);
void command_disk_test(JobContext&, const char*);
void command_format(JobContext&, const char*);
void command_format_cufs(JobContext&, const char*);
void command_list_directories(JobContext&, const char*);
void command_list_files(JobContext&, const char*);
void command_filesystem_tree(JobContext&, const char*);
void command_create_directory(JobContext&, const char*);
void command_destroy_directory(JobContext&, const char*);
void command_change_directory(JobContext&, const char*);
void command_lock_directory(JobContext&, const char*);
void command_unlock_directory(JobContext&, const char*);
void command_create_file(JobContext&, const char*);
void command_destroy_file(JobContext&, const char*);
void command_copy_file(JobContext&, const char*);
void command_cut_file(JobContext&, const char*);
void command_paste_file(JobContext&, const char*);
void command_rename_file(JobContext&, const char*);
void command_copy_directory(JobContext&, const char*);
void command_cut_directory(JobContext&, const char*);
void command_paste_directory(JobContext&, const char*);
void command_rename_directory(JobContext&, const char*);
void command_load_file(JobContext&, const char*);
void command_store_file(JobContext&, const char*);
void command_append_file(JobContext&, const char*);
void command_hex_append(JobContext&, const char*);
void command_show_file(JobContext&, const char*);
void command_run(JobContext&, const char*);
void command_run_image(JobContext&, const char*);
void command_spawn(JobContext&, const char*);
void command_process_wait(JobContext&, const char*);
void command_process_list(JobContext&, const char*);
void command_module_tests(JobContext&, const char*);
void command_load_module(JobContext&, const char*);
void command_unload_module(JobContext&, const char*);
void command_load_driver(JobContext&, const char*);
void command_unload_driver(JobContext&, const char*);
void command_allocate_memory(JobContext&, const char*);
void command_free_memory(JobContext&, const char*);
void command_write_memory(JobContext&, const char*);
void command_read_memory(JobContext&, const char*);
void command_dump_memory(JobContext&, const char*);
void command_create_task(JobContext&, const char*);
void command_destroy_task(JobContext&, const char*);
void command_stop_task(JobContext&, const char*);
void command_continue_task(JobContext&, const char*);
void command_list_tasks(JobContext&, const char*);
void command_create_connect(JobContext&, const char*);
void command_destroy_connect(JobContext&, const char*);
void command_list_connects(JobContext&, const char*);
void command_send_connect(JobContext&, const char*);
void command_recv_connect(JobContext&, const char*);
void command_ping(JobContext&, const char*);
void command_ping_ipv6(JobContext&, const char*);
void command_ip(JobContext&, const char*);
void command_shutdown(JobContext&, const char*);
void command_reboot(JobContext&, const char*);
void command_halt(JobContext&, const char*);
void command_reload_kernel(JobContext&, const char*);
void command_echo(JobContext&, const char*);
void command_cush(JobContext&, const char*);
void command_cup(JobContext&, const char*);
void command_autostart(JobContext&, const char*);
void run_autorum(JobContext&, const char*, u32);
void list_external_commands(JobContext&, const char*);
void list_application_commands(JobContext&);
bool run_cucm(JobContext&, const char*, const char*, const char*);
void execute_line(JobContext&, char*);

const CommandEntry COMMANDS[] = {
    {"Help", nullptr, true, command_help},
    {"CuSh", nullptr, true, command_cush},
    {"CuPackage", "Cup", true, command_cup},
    {"AutoStartup", nullptr, true, command_autostart},
    {"SystemInfo", "Info", false, command_info},
    {"ListModules", "Modules", false, command_list_modules},
    {"MemoryInfo", "Mem", false, command_memory},
    {"VirtualMemory", "Vm", false, command_virtual_memory},
    {"HeapInfo", "Heap", false, command_heap},
    {"Uptime", "Ticks", false, command_uptime},
    {"DiskInfo", "Disks", false, command_disks},
    {"Drivers", nullptr, false, command_drivers},
    {"Sector", nullptr, false, command_sector},
    {"DiskTest", nullptr, true, command_disk_test},
    {"FormatDisk", "Format", true, command_format},
    {"FormatCuFS", nullptr, true, command_format_cufs},
    {"ListDirectories", nullptr, true, command_list_directories},
    {"ListFiles", nullptr, true, command_list_files},
    {"FileSystemTree", nullptr, true, command_filesystem_tree},
    {"CreateDirectory", "Mkdir", true, command_create_directory},
    {"DestroyDirectory", "Rmdir", true, command_destroy_directory},
    {"ChangeWorkDirectory", "Cd", true, command_change_directory},
    {"LockWorkDirectory", "LockDir", false, command_lock_directory},
    {"UnlockWorkDirectory", "UnlockDir", false, command_unlock_directory},
    {"CreateFile", "MkFile", true, command_create_file},
    {"DestroyFile", "RmFile", true, command_destroy_file},
    {"CopyFile", "Cp", true, command_copy_file},
    {"CutFile", nullptr, true, command_cut_file},
    {"PasteFile", nullptr, true, command_paste_file},
    {"RenameFile", "Mv", true, command_rename_file},
    {"CopyDirectory", "CpDir", true, command_copy_directory},
    {"CutDirectory", nullptr, true, command_cut_directory},
    {"PasteDirectory", nullptr, true, command_paste_directory},
    {"RenameDirectory", "MvDir", true, command_rename_directory},
    {"LoadFile", nullptr, true, command_load_file},
    {"StoreFile", "Write", true, command_store_file},
    {"AppendFile", "Append", true, command_append_file},
    {"HexAppend", "Hexa", true, command_hex_append},
    {"ShowFile", "Cat", true, command_show_file},
    {"Run", nullptr, true, command_run},
    {"RunImage", "RunImg", true, command_run_image},
    {"Spawn", nullptr, true, command_spawn},
    {"ProcessWait", "PWait", true, command_process_wait},
    {"ProcessList", "Ps", true, command_process_list},
    {"ModuleTests", "ModTest", true, command_module_tests},
    {"LoadModule", "LoadMod", true, command_load_module},
    {"UnloadModule", "UnloadMod", true, command_unload_module},
    {"LoadDriver", nullptr, false, command_load_driver},
    {"UnloadDriver", nullptr, false, command_unload_driver},
    {"AllocateMemory", "Malloc", false, command_allocate_memory},
    {"FreeMemory", "Free", false, command_free_memory},
    {"WriteMemory", nullptr, false, command_write_memory},
    {"ReadMemory", nullptr, false, command_read_memory},
    {"DumpMemory", nullptr, false, command_dump_memory},
    {"CreateTask", nullptr, false, command_create_task},
    {"DestroyTask", nullptr, false, command_destroy_task},
    {"StopTask", nullptr, false, command_stop_task},
    {"ContinueTask", nullptr, false, command_continue_task},
    {"ListTasks", nullptr, false, command_list_tasks},
    {"CreateConnect", nullptr, false, command_create_connect},
    {"DestroyConnect", nullptr, false, command_destroy_connect},
    {"ListConnects", nullptr, false, command_list_connects},
    {"SendConnect", nullptr, false, command_send_connect},
    {"RecvConnect", nullptr, false, command_recv_connect},
    {"Ping", nullptr, false, command_ping},
    {"PingIPv6", nullptr, false, command_ping_ipv6},
    {"IP", nullptr, false, command_ip},
    {"Shutdown", nullptr, false, command_shutdown},
    {"Reboot", nullptr, false, command_reboot},
    {"Halt", nullptr, false, command_halt},
    {"ReloadKernel", nullptr, true, command_reload_kernel},
    {"Echo", nullptr, false, command_echo},
};

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------

char lower_ascii(char value)
{
    return (value >= 'A' && value <= 'Z')
               ? static_cast<char>(value + ('a' - 'A'))
               : value;
}

char upper_ascii(char value)
{
    return (value >= 'a' && value <= 'z')
               ? static_cast<char>(value - ('a' - 'A'))
               : value;
}

void canonicalize_command_name(char* text)
{
    if (text != nullptr && text[0] != '\0') {
        text[0] = upper_ascii(text[0]);
    }
}

bool equals_ci(const char* left, const char* right)
{
    if (left == nullptr || right == nullptr) {
        return false;
    }
    while (*left != '\0' && *right != '\0') {
        if (lower_ascii(*left) != lower_ascii(*right)) {
            return false;
        }
        ++left;
        ++right;
    }
    return *left == '\0' && *right == '\0';
}

bool starts_ci(const char* text, const char* prefix)
{
    while (*prefix != '\0') {
        if (lower_ascii(*text) != lower_ascii(*prefix)) {
            return false;
        }
        ++text;
        ++prefix;
    }
    return true;
}

void copy_text(char* output, usize capacity, const char* input)
{
    if (output == nullptr || capacity == 0) {
        return;
    }
    usize index = 0;
    if (input != nullptr) {
        while (input[index] != '\0' && index + 1 < capacity) {
            output[index] = input[index];
            ++index;
        }
    }
    output[index] = '\0';
}

void append_text(char* output, usize capacity, usize& position,
                 const char* input)
{
    if (input == nullptr) {
        return;
    }
    while (*input != '\0' && position + 1 < capacity) {
        output[position++] = *input++;
    }
    output[position < capacity ? position : capacity - 1] = '\0';
}

void append_char(char* output, usize capacity, usize& position, char value)
{
    if (position + 1 < capacity) {
        output[position++] = value;
        output[position] = '\0';
    }
}

void append_number(char* output, usize capacity, usize& position, u64 value,
                   u32 base)
{
    char digits[24];
    u32 count = 0;
    do {
        const u32 digit = static_cast<u32>(value % base);
        digits[count++] =
            static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
        value /= base;
    } while (value != 0);
    while (count != 0) {
        append_char(output, capacity, position, digits[--count]);
    }
}

void skip_spaces(const char*& cursor)
{
    while (*cursor == ' ' || *cursor == '\t') {
        ++cursor;
    }
}

void trim_argument(const char* argument, char* output, usize capacity)
{
    if (argument == nullptr) {
        output[0] = '\0';
        return;
    }
    const char* begin = argument;
    while (*begin == ' ' || *begin == '\t') {
        ++begin;
    }
    const char* end = begin + strlen(begin);
    while (end != begin && (end[-1] == ' ' || end[-1] == '\t')) {
        --end;
    }
    usize length = static_cast<usize>(end - begin);
    if (length >= 2 && begin[0] == '"' && begin[length - 1] == '"') {
        ++begin;
        length -= 2;
    }
    if (length + 1 > capacity) {
        length = capacity - 1;
    }
    memcpy(output, begin, length);
    output[length] = '\0';
}

bool next_token(const char*& cursor, char* output, usize capacity)
{
    skip_spaces(cursor);
    if (*cursor == '\0') {
        output[0] = '\0';
        return false;
    }
    usize length = 0;
    if (*cursor == '"') {
        ++cursor;
        while (*cursor != '\0' && *cursor != '"') {
            if (length + 1 < capacity) {
                output[length++] = *cursor;
            }
            ++cursor;
        }
        if (*cursor == '"') {
            ++cursor;
        }
    } else {
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
            if (length + 1 < capacity) {
                output[length++] = *cursor;
            }
            ++cursor;
        }
    }
    output[length] = '\0';
    return true;
}

bool parse_u32(const char* text, u32& value)
{
    if (text == nullptr || *text == '\0') {
        return false;
    }
    u32 base = 10;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text += 2;
    }
    u64 result = 0;
    while (*text != '\0') {
        u32 digit = 0;
        if (*text >= '0' && *text <= '9') {
            digit = static_cast<u32>(*text - '0');
        } else if (base == 16 && *text >= 'a' && *text <= 'f') {
            digit = static_cast<u32>(*text - 'a' + 10);
        } else if (base == 16 && *text >= 'A' && *text <= 'F') {
            digit = static_cast<u32>(*text - 'A' + 10);
        } else {
            return false;
        }
        if (digit >= base) {
            return false;
        }
        result = result * base + digit;
        if (result > 0xFFFFFFFFULL) {
            return false;
        }
        ++text;
    }
    value = static_cast<u32>(result);
    return true;
}

u16 hex_digit(char value)
{
    if (value >= '0' && value <= '9') {
        return static_cast<u16>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<u16>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<u16>(value - 'A' + 10);
    }
    return 0xFFFF;
}

u32 parse_hex_bytes(const char* text, u8* output, u32 capacity)
{
    u32 count = 0;
    u16 high = 0xFFFF;
    while (*text != '\0' && count < capacity) {
        if (*text == ' ' || *text == '\t' || *text == ',') {
            ++text;
            continue;
        }
        const u16 digit = hex_digit(*text);
        if (digit == 0xFFFF) {
            break;
        }
        if (high == 0xFFFF) {
            high = digit;
        } else {
            output[count++] = static_cast<u8>((high << 4) | digit);
            high = 0xFFFF;
        }
        ++text;
    }
    return count;
}

Severity severity_max(Severity left, Severity right)
{
    return static_cast<u32>(left) >= static_cast<u32>(right) ? left : right;
}

void ctx_print(JobContext& context, const char* format, ...)
{
    (void)context;
    va_list arguments;
    __builtin_va_start(arguments, format);
    console::vprintf(format, arguments);
    __builtin_va_end(arguments);
}

void ctx_error(JobContext& context, const char* format, ...)
{
    console::set_color(console::Color::LightRed, console::Color::Black);
    va_list arguments;
    __builtin_va_start(arguments, format);
    console::vprintf(format, arguments);
    __builtin_va_end(arguments);
    console::reset_color();
    context.severity = severity_max(context.severity, Severity::Error);
}

void ctx_warn(JobContext& context, const char* format, ...)
{
    console::set_color(console::Color::Yellow, console::Color::Black);
    va_list arguments;
    __builtin_va_start(arguments, format);
    console::vprintf(format, arguments);
    __builtin_va_end(arguments);
    console::reset_color();
    context.severity = severity_max(context.severity, Severity::Warning);
}

void ctx_note(JobContext& context, const char* format, ...)
{
    console::set_color(console::Color::LightCyan, console::Color::Black);
    va_list arguments;
    __builtin_va_start(arguments, format);
    console::vprintf(format, arguments);
    __builtin_va_end(arguments);
    console::reset_color();
    context.severity = severity_max(context.severity, Severity::Info);
}

// ---------------------------------------------------------------------------
// Log ring and output capture
// ---------------------------------------------------------------------------

bool is_blank_message(const CaptureCell* cells, u32 length)
{
    for (u32 index = 0; index < length; ++index) {
        if (cells[index].value != ' ') {
            return false;
        }
    }
    return true;
}

// Counts one logical message, regardless of how many 80-column rows it
// occupies in the ring.
void count_message(const CaptureCell* cells, u32 length)
{
    if (length != 0 && !is_blank_message(cells, length)) {
        ++g_info_count;
    }
}

void push_log_cells(const CaptureCell* cells, u32 length)
{
    u8 attribute = cells != nullptr && length != 0 ? cells[0].attribute : 0x07;
    if (attribute == 0) {
        attribute = 0x07;
    }

    u32 offset = 0;
    do {
        u32 take = length - offset;
        if (take > g_log_width) {
            take = g_log_width;
        }
        u32 index = 0;
        if (g_log_count < LOG_LINES) {
            index = (g_log_head + g_log_count) % LOG_LINES;
            ++g_log_count;
        } else {
            index = g_log_head;
            g_log_head = (g_log_head + 1) % LOG_LINES;
        }
        LogLine& line = g_log[index];
        for (u32 position = 0; position < take; ++position) {
            line.text[position] = cells[offset + position].value;
        }
        line.text[take] = '\0';
        line.length = static_cast<u16>(take);
        line.attribute = attribute;
        offset += take;
    } while (offset < length);
}

void push_log_line(const char* text, u8 attribute)
{
    CaptureCell cells[MAX_LOG_WIDTH];
    const usize length = strlen(text);
    bool blank = true;
    for (usize index = 0; index < length; ++index) {
        if (text[index] != ' ') {
            blank = false;
            break;
        }
    }
    if (!blank) {
        ++g_info_count;
    }
    u32 offset = 0;
    do {
        u32 take = static_cast<u32>(length - offset);
        if (take > g_log_width) {
            take = g_log_width;
        }
        for (u32 index = 0; index < take; ++index) {
            cells[index].value = text[offset + index];
            cells[index].attribute = attribute;
        }
        push_log_cells(cells, take);
        offset += take;
    } while (offset < length);
}

void capture_reset(Capture& capture)
{
    capture.length = 0;
}

void capture_flush_lines(Capture& capture)
{
    u32 start = 0;
    u32 index = 0;
    while (index < capture.length) {
        const char value = capture.cells[index].value;
        if (value == '\n' || value == '\r') {
            count_message(capture.cells + start, index - start);
            push_log_cells(capture.cells + start, index - start);
            if (value == '\r' && index + 1 < capture.length &&
                capture.cells[index + 1].value == '\n') {
                ++index;
            }
            start = index + 1;
        }
        ++index;
    }
    if (start != 0) {
        const u32 remaining = capture.length - start;
        for (u32 position = 0; position < remaining; ++position) {
            capture.cells[position] = capture.cells[start + position];
        }
        capture.length = remaining;
    }
}

void capture_flush(Capture& capture)
{
    capture_flush_lines(capture);
    if (capture.length != 0) {
        count_message(capture.cells, capture.length);
        push_log_cells(capture.cells, capture.length);
        capture.length = 0;
    }
}

void capture_sink(void* raw, char value, u8 attribute)
{
    auto* capture = static_cast<Capture*>(raw);
    if (capture == nullptr) {
        return;
    }
    if (value == '\b') {
        return;
    }
    if (value == '\t') {
        for (u32 index = 0; index < 4; ++index) {
            capture_sink(raw, ' ', attribute);
        }
        return;
    }
    if (value != '\n' && value != '\r' &&
        (value < 0x20 || static_cast<u8>(value) >= 0x7F)) {
        return;
    }
    if (capture->length >= CAPTURE_CAPACITY) {
        capture_flush_lines(*capture);
        if (capture->length >= CAPTURE_CAPACITY) {
            capture_flush(*capture);
        }
    }
    capture->cells[capture->length].value = value;
    capture->cells[capture->length].attribute = attribute;
    ++capture->length;
    if (value == '\n' || value == '\r') {
        capture_flush_lines(*capture);
    }
}

// Main-thread formatted log output (used by meta commands).
void main_log(const char* format, ...)
{
    Capture capture;
    capture_reset(capture);
    console::set_sink(capture_sink, &capture);
    console::reset_color();
    va_list arguments;
    __builtin_va_start(arguments, format);
    console::vprintf(format, arguments);
    __builtin_va_end(arguments);
    console::set_sink(nullptr, nullptr);
    capture_flush(capture);
    g_dirty = true;
}

// ---------------------------------------------------------------------------
// Path handling
// ---------------------------------------------------------------------------

bool parse_components(const char* cursor, PathParts& parts)
{
    while (*cursor == '/') {
        ++cursor;
    }
    while (*cursor != '\0') {
        const char* begin = cursor;
        while (*cursor != '\0' && *cursor != '/') {
            ++cursor;
        }
        const usize length = static_cast<usize>(cursor - begin);
        if (length != 0) {
            if (length == 1 && begin[0] == '.') {
                // current directory
            } else if (length == 2 && begin[0] == '.' && begin[1] == '.') {
                if (parts.count != 0) {
                    --parts.count;
                }
            } else {
                if (parts.count >= MAX_COMPONENTS ||
                    length + 1 > COMPONENT_CAPACITY) {
                    return false;
                }
                memcpy(parts.components[parts.count], begin, length);
                parts.components[parts.count][length] = '\0';
                ++parts.count;
            }
        }
        while (*cursor == '/') {
            ++cursor;
        }
    }
    return true;
}

bool parse_absolute_parts(const char* path, PathParts& parts)
{
    parts.volume = 0;
    parts.count = 0;
    if (path == nullptr) {
        return false;
    }
    const char* cursor = path;
    while (*cursor == '/') {
        ++cursor;
    }
    if (starts_ci(cursor, "disks/")) {
        cursor += 6;
    }
    if (!starts_ci(cursor, "disk")) {
        return false;
    }
    cursor += 4;
    if (*cursor < '0' || *cursor > '9') {
        return false;
    }
    u32 volume = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        volume = volume * 10 + static_cast<u32>(*cursor - '0');
        if (volume > 4) {
            return false;
        }
        ++cursor;
    }
    if (volume == 0 || (*cursor != '\0' && *cursor != '/')) {
        return false;
    }
    parts.volume = volume;
    return parse_components(cursor, parts);
}

bool resolve_path(const char* cwd, const char* input, char* output,
                  usize capacity)
{
    PathParts parts;
    if (input == nullptr || input[0] == '\0') {
        copy_text(output, capacity, cwd);
        return output[0] != '\0';
    }
    if (input[0] == '/') {
        if (input[1] == '\0') {
            if (!parse_absolute_parts(cwd, parts)) {
                return false;
            }
        } else if (!parse_absolute_parts(input, parts)) {
            return false;
        }
    } else {
        if (!parse_absolute_parts(cwd, parts)) {
            return false;
        }
        if (!parse_components(input, parts)) {
            return false;
        }
    }

    usize position = 0;
    output[0] = '\0';
    append_text(output, capacity, position, "/disk");
    append_number(output, capacity, position, parts.volume, 10);
    for (u32 index = 0; index < parts.count; ++index) {
        append_char(output, capacity, position, '/');
        append_text(output, capacity, position, parts.components[index]);
    }
    return true;
}

// Single-path commands accept a whitespace-separated component list:
// "mkdir . a" is "./a" and "mkdir .. a" is "../a". A quoted token keeps
// its spaces, so mkdir "/disk1/Hello Directory" names one entry.
bool build_path_expression(const char* argument, char* output, usize capacity)
{
    const char* cursor = argument;
    char token[PATH_CAPACITY];
    usize position = 0;
    bool first = true;
    output[0] = '\0';
    while (next_token(cursor, token, sizeof(token))) {
        const usize length = strlen(token);
        if (length == 0) {
            continue;
        }
        if (!first) {
            if (position + 1 >= capacity) {
                return false;
            }
            output[position++] = '/';
        }
        if (position + length + 1 > capacity) {
            return false;
        }
        memcpy(output + position, token, length);
        position += length;
        first = false;
    }
    output[position] = '\0';
    return true;
}

bool resolve_argument_path(const char* cwd, const char* argument, char* output,
                           usize capacity)
{
    char expression[PATH_CAPACITY];
    if (!build_path_expression(argument, expression, sizeof(expression))) {
        return false;
    }
    return resolve_path(cwd, expression, output, capacity);
}

// "..." names the in-memory cache file of the directory before it. It is
// never a FAT32 entry, so any real directory operation on it is rejected.
bool is_cache_path(const char* canonical, char* directory, usize capacity)
{
    const usize length = strlen(canonical);
    if (length < 4 || canonical[length - 4] != '/' ||
        canonical[length - 3] != '.' || canonical[length - 2] != '.' ||
        canonical[length - 1] != '.') {
        return false;
    }
    for (usize index = 0; index + 4 < length; ++index) {
        if (canonical[index] == '/' && canonical[index + 1] == '.' &&
            canonical[index + 2] == '.' && canonical[index + 3] == '.') {
            return false;
        }
    }
    if (directory != nullptr && capacity != 0) {
        const usize source = length - 4;
        const usize count = source + 1 < capacity ? source : capacity - 1;
        memcpy(directory, canonical, count);
        directory[count] = '\0';
    }
    return true;
}

DirectoryCache* cache_lookup(const char* directory)
{
    for (u32 index = 0; index < CACHE_SLOTS; ++index) {
        DirectoryCache& cache = g_caches[index];
        if (cache.used && strcmp(cache.directory, directory) == 0) {
            cache.stamp = ++g_cache_clock;
            return &cache;
        }
    }
    return nullptr;
}

DirectoryCache* cache_acquire(const char* directory)
{
    DirectoryCache* existing = cache_lookup(directory);
    if (existing != nullptr) {
        return existing;
    }
    DirectoryCache* slot = nullptr;
    for (u32 index = 0; index < CACHE_SLOTS; ++index) {
        if (!g_caches[index].used) {
            slot = &g_caches[index];
            break;
        }
    }
    if (slot == nullptr) {
        slot = &g_caches[0];
        for (u32 index = 1; index < CACHE_SLOTS; ++index) {
            if (g_caches[index].stamp < slot->stamp) {
                slot = &g_caches[index];
            }
        }
    }
    slot->used = true;
    slot->stamp = ++g_cache_clock;
    slot->length = 0;
    copy_text(slot->directory, PATH_CAPACITY, directory);
    return slot;
}

void cache_drop(const char* directory, bool tree)
{
    const usize length = strlen(directory);
    for (u32 index = 0; index < CACHE_SLOTS; ++index) {
        DirectoryCache& cache = g_caches[index];
        if (!cache.used) {
            continue;
        }
        if (strcmp(cache.directory, directory) == 0) {
            cache.used = false;
            continue;
        }
        if (tree && strncmp(cache.directory, directory, length) == 0 &&
            cache.directory[length] == '/') {
            cache.used = false;
        }
    }
}

u32 volume_of(const char* canonical)
{
    if (canonical == nullptr || !starts_ci(canonical, "/disk")) {
        return 0;
    }
    const char* cursor = canonical + 5;
    u32 volume = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        volume = volume * 10 + static_cast<u32>(*cursor - '0');
        ++cursor;
    }
    return volume;
}

void display_path(const char* canonical, char* output, usize capacity)
{
    PathParts parts;
    if (!parse_absolute_parts(canonical, parts)) {
        copy_text(output, capacity, canonical);
        return;
    }
    usize position = 0;
    output[0] = '\0';
    append_text(output, capacity, position, "/disks/disk");
    append_number(output, capacity, position, parts.volume, 10);
    append_char(output, capacity, position, '/');
    for (u32 index = 0; index < parts.count; ++index) {
        append_text(output, capacity, position, parts.components[index]);
        append_char(output, capacity, position, '/');
    }
}

const char* base_name(const char* canonical)
{
    const char* last = canonical;
    for (const char* cursor = canonical; *cursor != '\0'; ++cursor) {
        if (*cursor == '/') {
            last = cursor + 1;
        }
    }
    return last;
}

void parent_path(const char* canonical, char* output, usize capacity)
{
    copy_text(output, capacity, canonical);
    char* last = nullptr;
    for (char* cursor = output; *cursor != '\0'; ++cursor) {
        if (*cursor == '/') {
            last = cursor;
        }
    }
    if (last != nullptr && last != output) {
        *last = '\0';
    }
}

void join_path(const char* parent, const char* name, char* output,
               usize capacity)
{
    usize position = 0;
    output[0] = '\0';
    append_text(output, capacity, position, parent);
    if (position == 0 || output[position - 1] != '/') {
        append_char(output, capacity, position, '/');
    }
    append_text(output, capacity, position, name);
}

bool volume_ready(JobContext& context, const char* canonical)
{
    if (is_cache_path(canonical, nullptr, 0)) {
        ctx_error(context, "... is a virtual cache file\n");
        return false;
    }
    const u32 volume = volume_of(canonical);
    if (volume == 0) {
        ctx_error(context, "invalid path volume\n");
        return false;
    }
    if (!fs::mounted(volume - 1)) {
        ctx_error(context, "/disk%u is not mounted (use FormatDisk %u)\n",
                  volume, volume);
        return false;
    }
    return true;
}

void fs_acquire()
{
    const int current = thread::current_id();
    while (g_fs_owner != -1 && g_fs_owner != current) {
        thread::yield();
    }
    g_fs_owner = current;
}

void fs_release()
{
    g_fs_owner = -1;
}

struct FsGuard {
    JobContext& context;
    explicit FsGuard(JobContext& value) : context(value)
    {
        fs_acquire();
        context.fs_locked = true;
    }
    ~FsGuard()
    {
        if (context.fs_locked) {
            fs_release();
        }
    }
};

// ---------------------------------------------------------------------------
// Info and diagnostics
// ---------------------------------------------------------------------------

void command_help(JobContext& context, const char*)
{
    fs::Entry help_entry;
    if (fs::lookup("/disk1/system/commands/Help.cucm", help_entry) &&
        !help_entry.directory) {
        (void)run_cucm(context, "/disk1/system/commands/Help.cucm", "Help", "");
        return;
    }
    ctx_print(context,
              "Help    show this command list\n"
              "SystemInfo / Info       boot and kernel information\n"
              "MemoryInfo / Mem        firmware memory map\n"
              "VirtualMemory / Vm      page tables and translations\n"
              "HeapInfo / Heap         heap statistics\n"
              "Uptime / Ticks          timer ticks\n"
              "DiskInfo / Disks        block devices and mounts\n"
              "Drivers                 list CuDv driver packages\n"
              "Sector                  dump data-disk sectors\n"
              "DiskTest                storage self-test\n"
              "FormatDisk / Format     format diskN as FAT32 and mount it\n"
              "FormatCuFS diskN        format diskN as native CuFS\n"
              "ListDirectories         list directories in a path\n"
              "ListFiles               list files in a path with full paths\n"
              "FileSystemTree          print a recursive filesystem tree\n"
              "CreateDirectory / Mkdir create a directory\n"
              "DestroyDirectory / Rmdir remove a directory tree\n"
              "ChangeWorkDirectory / Cd change this terminal's directory\n"
              "LockWorkDirectory       lock the terminal directory\n"
              "UnlockWorkDirectory     unlock the terminal directory\n"
              "CreateFile / MkFile     create an empty file\n"
              "DestroyFile / RmFile    remove a file\n"
              "CopyFile / Cp           copy a file\n"
              "CutFile / PasteFile     move a file through the clipboard\n"
              "RenameFile / Mv         rename a file\n"
              "CopyDirectory / CpDir   copy a directory tree\n"
              "CutDirectory / PasteDirectory  move a directory tree\n"
              "RenameDirectory / MvDir rename a directory\n"
              "LoadFile                load a file into a memory handle\n"
              "StoreFile / Write       overwrite a file with text\n"
              "AppendFile / Append     append text to a file\n"
              "HexAppend / Hexa        append hex-encoded bytes to a file\n"
              "ShowFile / Cat          print a file\n"
              "Run                     run a CuEx image\n"
              "Spawn <path> [args...]  run a CuEx image as a process\n"
              "ProcessWait <id>        wait for a process and show its code\n"
              "ProcessList / Ps        list kernel processes\n"
              "ModuleTests             run every registered module self-test\n"
              "LoadModule <path|name>   load a CuKM (name searches \\modules)\n"
              "UnloadModule <name>     stop and unmap a loaded module\n"
              "LoadDriver <name>       validate and mark a CuDv driver loaded\n"
              "UnloadDriver <name>     release a loaded driver\n"
              "RunImage <addr> <size>  run a preloaded CuEx/PoEx image\n"
              "AllocateMemory / Malloc allocate a memory handle\n"
              "FreeMemory / Free       free a memory handle\n"
              "WriteMemory             write hex bytes into a handle\n"
              "ReadMemory              read a handle\n"
              "DumpMemory              hex dump a handle\n"
              "CreateTask              run a command in a background task\n"
              "DestroyTask             terminate a task\n"
              "StopTask / ContinueTask suspend or resume a task\n"
              "ListTasks               list tasks\n"
              "CreateConnect           open a UDP connection\n"
              "DestroyConnect          close a connection\n"
              "ListConnects            list connections\n"
              "SendConnect / RecvConnect send and receive datagrams\n"
              "Ping / PingIPv6         ICMP echo\n"
              "IP                      show or set IPv4 configuration\n"
              "Shutdown / Reboot / Halt\n"
              "ReloadKernel [path]     warm-reload and refresh boot data\n"
              "Gui                     VBE desktop with PS/2 mouse; Esc exits\n"
              "Echo <text>\n"
              "\n"
              "Paths use space-separated components: . is here, .. is up,\n"
              "... is the directory's in-memory cache file. Quote names with\n"
              "spaces, e.g. Mkdir \"/disk1/Hello Directory\".\n"
              "Prefix a command with #N to target terminal N (0-9).\n"
              "Wait / Sync, Clear, Terminals / Ps, Focus <0-9>, History\n"
              "meta-commands run on the input shell; command names are\n"
              "canonical with an uppercase first letter.\n"
              "Wait drains the terminal queues; Terminals lists them.\n");
    context.severity = severity_max(context.severity, Severity::Info);
    ctx_print(context, "\nInstalled command modules (/disk1/system/commands):\n");
    list_external_commands(context, "/system/commands");
    ctx_print(context, "\nApplication command modules:\n");
    list_application_commands(context);
}

void command_info(JobContext& context, const char*)
{
    if (g_boot_info == nullptr) {
        ctx_error(context, "no boot information\n");
        return;
    }
    const BootInfo& boot_info = *g_boot_info;
    ctx_print(context, "%s %s (%s), %s\n", CUKERNEL_NAME,
              CUKERNEL_RELEASE_STRING, CUKERNEL_CODENAME,
              CUKERNEL_ARCH_STRING);
    ctx_print(context, "channel        : %s (%s)\n", CUKERNEL_CHANNEL_NAME,
              CUKERNEL_CHANNEL);
    ctx_print(context, "stage          : %s\n", CUKERNEL_STAGE_STRING);
    ctx_print(context, "higher half    : 0x%llx\n",
              static_cast<unsigned long long>(HIGHER_HALF_BASE));
    ctx_print(context, "kernel virtual : 0x%llx\n",
              static_cast<unsigned long long>(KERNEL_ENTRY_VIRTUAL));
    ctx_print(context, "kernel physical: 0x%llx\n",
              static_cast<unsigned long long>(
                  boot_info.kernel_physical_address));
    ctx_print(context, "kernel size    : %llu bytes\n",
              static_cast<unsigned long long>(boot_info.kernel_image_size));
    ctx_print(context, "boot drive     : 0x%x\n", boot_info.boot_drive);
    ctx_print(context, "idle stack     : 0x%llx\n",
              static_cast<unsigned long long>(cpu_idle_stack_top()));
    ctx_print(context, "timer          : %u Hz\n", timer::frequency());
    ctx_print(context, "threads        : %u\n", thread::thread_count());
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_list_modules(JobContext& context, const char*)
{
    module::list();
    context.severity = severity_max(context.severity, Severity::Info);
}

const char* memory_type_name(u32 type)
{
    switch (type) {
    case 1:
        return "usable";
    case 2:
        return "reserved";
    case 3:
        return "ACPI reclaim";
    case 4:
        return "ACPI NVS";
    case 5:
        return "bad";
    default:
        return "firmware";
    }
}

void command_memory(JobContext& context, const char*)
{
    const u32 count = memory::map_count();
    ctx_print(context, "firmware map (%u entries):\n", count);
    for (u32 index = 0; index < count; ++index) {
        const MemoryMapEntry* entry = memory::map_entry(index);
        if (entry == nullptr) {
            continue;
        }
        ctx_print(context, "  [%u] 0x%llx + 0x%llx  %s\n", index,
                  static_cast<unsigned long long>(entry->base),
                  static_cast<unsigned long long>(entry->length),
                  memory_type_name(entry->type));
    }
    ctx_print(context, "total=%llu MiB usable=%llu MiB free=%llu MiB\n",
              static_cast<unsigned long long>(memory::total_bytes() /
                                              (1024 * 1024)),
              static_cast<unsigned long long>(memory::usable_bytes() /
                                              (1024 * 1024)),
              static_cast<unsigned long long>(memory::free_frames() * 4 /
                                              1024));
    context.severity = severity_max(context.severity, Severity::Info);
}

void print_translation(JobContext& context, const char* label,
                       u64 virtual_address)
{
    u64 physical = 0;
    if (vmm::translate(virtual_address, physical)) {
        ctx_print(context, "%s: 0x%llx -> 0x%llx\n", label,
                  static_cast<unsigned long long>(virtual_address),
                  static_cast<unsigned long long>(physical));
    } else {
        ctx_print(context, "%s: 0x%llx -> unmapped\n", label,
                  static_cast<unsigned long long>(virtual_address));
    }
}

void command_virtual_memory(JobContext& context, const char*)
{
    ctx_print(context, "%s           : 0x%llx\n", vmm::ROOT_REGISTER_NAME,
              static_cast<unsigned long long>(vmm::pml4_frame()));
    ctx_print(context, "table frames : %llu\n",
              static_cast<unsigned long long>(vmm::table_frames()));
    print_translation(context, "kernel physical", KERNEL_PHYSICAL_BASE);
    print_translation(context, "kernel virtual", KERNEL_ENTRY_VIRTUAL);
    print_translation(context, "heap window",
                      heap::statistics().virtual_base);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_heap(JobContext& context, const char*)
{
    const heap::Statistics stats = heap::statistics();
    ctx_print(context, "heap base   : 0x%llx\n",
              static_cast<unsigned long long>(stats.virtual_base));
    ctx_print(context, "mapped      : %llu bytes (%llu pages)\n",
              static_cast<unsigned long long>(stats.mapped_bytes),
              static_cast<unsigned long long>(stats.mapped_bytes / PAGE_SIZE));
    ctx_print(context, "used        : %llu bytes in %llu blocks\n",
              static_cast<unsigned long long>(stats.used_bytes),
              static_cast<unsigned long long>(stats.allocated_blocks));
    ctx_print(context, "free        : %llu bytes in %llu blocks (largest %llu)\n",
              static_cast<unsigned long long>(stats.free_bytes),
              static_cast<unsigned long long>(stats.free_blocks),
              static_cast<unsigned long long>(stats.largest_free));
    ctx_print(context, "allocations : %llu\n",
              static_cast<unsigned long long>(stats.allocation_count));
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_uptime(JobContext& context, const char*)
{
    const u64 ticks = timer::ticks();
    const u32 frequency = timer::frequency();
    const u64 seconds = frequency == 0 ? 0 : ticks / frequency;
    ctx_print(context, "ticks=%llu frequency=%u Hz elapsed=%llu s\n",
              static_cast<unsigned long long>(ticks), frequency,
              static_cast<unsigned long long>(seconds));
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_disks(JobContext& context, const char*)
{
    const u32 count = block::count();
    if (count == 0) {
        ctx_warn(context, "no block devices detected\n");
        return;
    }
    for (u32 index = 0; index < count; ++index) {
        const block::Device* disk = block::device(index);
        if (disk == nullptr) {
            continue;
        }
        ctx_print(context, "  %s: %llu MiB%s\n", disk->name,
                  static_cast<unsigned long long>(
                      disk->sector_count * block::SECTOR_SIZE /
                      (1024 * 1024)),
                  disk->boot ? " (boot)" : "");
    }
    const u32 data_count = block::data_device_count();
    const u32 mountable =
        data_count < fs::MAX_VOLUMES ? data_count : fs::MAX_VOLUMES;
    for (u32 index = 0; index < mountable; ++index) {
        const block::Device* disk = block::data_device(index);
        if (disk == nullptr) {
            continue;
        }
        if (fs::mounted(index)) {
            ctx_print(context, "disk%u -> /disk%u mounted on %s (%s)\n",
                      index + 1, index + 1, fs::device_name(index),
                      fs::format_name(index));
        } else {
            ctx_print(context, "disk%u -> /disk%u not mounted (format disk%u)\n",
                      index + 1, index + 1, index + 1);
        }
    }
    if (data_count > fs::MAX_VOLUMES) {
        ctx_warn(context, "%u extra data disk(s) are not mountable (limit %u)\n",
                 data_count - fs::MAX_VOLUMES, fs::MAX_VOLUMES);
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_drivers(JobContext& context, const char*)
{
    const u32 count = driver::scan();
    if (count == 0) {
        ctx_print(context, "no CuDv driver packages found\n");
        return;
    }
    ctx_print(context, "CuDv driver packages: %u\n", count);
    for (u32 index = 0; index < count; ++index) {
        driver::Info info{};
        if (!driver::info(index, info)) {
            continue;
        }
        ctx_print(context, "  %s %s arch=%s payload=%llu%s%s\n", info.name,
                  info.version,
                  info.arch == 1 ? "x86_64" :
                  (info.arch == 2 ? "aarch64" : "any"),
                  static_cast<unsigned long long>(info.payload_size),
                  (info.flags & driver::FLAG_PRESENT) != 0
                      ? "" : " (no payload for this arch)",
                  (info.flags & driver::FLAG_LOADED) != 0 ? " [loaded]" : "");
        if (info.description[0] != '\0') {
            ctx_print(context, "    %s\n", info.description);
        }
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

void print_sector_lba(JobContext& context, block::Device& disk, u64 lba)
{
    u8 sector[block::SECTOR_SIZE];
    if (!block::read(disk, lba, 1, sector)) {
        ctx_error(context, "sector %llu: read failed\n",
                  static_cast<unsigned long long>(lba));
        return;
    }
    ctx_print(context, "sector %llu:", static_cast<unsigned long long>(lba));
    for (u32 index = 0; index < 32; ++index) {
        ctx_print(context, " %02x", static_cast<unsigned int>(sector[index]));
    }
    ctx_print(context, "\n");
}

void command_sector(JobContext& context, const char*)
{
    block::Device* disk = block::data_device();
    if (disk == nullptr) {
        ctx_error(context, "no data disk; attach a second disk\n");
        return;
    }
    print_sector_lba(context, *disk, 0);
    print_sector_lba(context, *disk, 2048);
    context.severity = severity_max(context.severity, Severity::Info);
}

u32 pattern_step(u32& state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void fill_pattern(u8* buffer, usize bytes, u32& state)
{
    for (usize index = 0; index < bytes; ++index) {
        buffer[index] = static_cast<u8>(pattern_step(state) & 0xFF);
    }
}

bool verify_prefix(const char* path, usize bytes, u32 seed)
{
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    char buffer[257];
    u32 state = seed;
    usize offset = 0;
    while (offset < bytes) {
        usize take = bytes - offset;
        if (take > sizeof(buffer)) {
            take = sizeof(buffer);
        }
        const isize got = file.read(buffer, take);
        if (got <= 0) {
            return false;
        }
        for (isize index = 0; index < got; ++index) {
            if (static_cast<u8>(buffer[index]) !=
                static_cast<u8>(pattern_step(state) & 0xFF)) {
                return false;
            }
        }
        offset += static_cast<usize>(got);
    }
    return true;
}

bool disk_fail(JobContext& context, const char* reason)
{
    ctx_error(context, "disk self-test: FAIL (%s)\n", reason);
    return false;
}

bool run_disk_test(JobContext& context)
{
    if (!volume_ready(context, "/disk1")) {
        return false;
    }
    block::Device* disk = block::data_device(0);
    if (disk == nullptr) {
        return disk_fail(context, "no data disk");
    }

    const char* path = "/disk1/diskcheck.bin";
    const usize total = 8229;
    const u32 seed = 0x9E3779B9U;

    fs::Entry entry;
    if (fs::lookup(path, entry)) {
        (void)fs::remove_file(path);
    }
    if (!fs::create_file(path)) {
        return disk_fail(context, "create");
    }

    {
        File file(File::DiskFile, path);
        if (!file.open()) {
            return disk_fail(context, "open for write");
        }
        u32 state = seed;
        u8 chunk[301];
        usize written = 0;
        while (written < total) {
            usize take = total - written;
            if (take > sizeof(chunk)) {
                take = sizeof(chunk);
            }
            fill_pattern(chunk, take, state);
            const isize got = file.write(chunk, take);
            if (got != static_cast<isize>(take)) {
                return disk_fail(context, "write");
            }
            written += static_cast<usize>(got);
        }
        if (file.size() != total) {
            return disk_fail(context, "size after write");
        }
    }
    ctx_print(context, "disk self-test: wrote %llu bytes\n",
              static_cast<unsigned long long>(total));

    fs::unmount(0);
    if (!fs::mount(*disk, 0)) {
        return disk_fail(context, "remount after write");
    }
    if (!fs::lookup(path, entry) || entry.directory || entry.size != total) {
        return disk_fail(context, "size after remount");
    }
    if (!verify_prefix(path, total, seed)) {
        return disk_fail(context, "read-back content");
    }
    ctx_print(context, "disk self-test: remount read-back verified\n");

    {
        File file(File::DiskFile, path);
        if (!file.open()) {
            return disk_fail(context, "open for truncate");
        }
        if (!file.truncate(777) || file.size() != 777) {
            return disk_fail(context, "truncate");
        }
    }
    fs::unmount(0);
    if (!fs::mount(*disk, 0)) {
        return disk_fail(context, "remount after truncate");
    }
    if (!fs::lookup(path, entry) || entry.size != 777) {
        return disk_fail(context, "truncated size on disk");
    }
    if (!verify_prefix(path, 777, seed)) {
        return disk_fail(context, "truncated content");
    }
    ctx_print(context, "disk self-test: truncate verified\n");

    {
        File file(File::DiskFile, path);
        if (!file.open() || !file.seek(1000)) {
            return disk_fail(context, "open for extend");
        }
        const char marker[] = "XYZ";
        if (file.write(marker, 3) != 3 || file.size() != 1003) {
            return disk_fail(context, "extend write");
        }
    }
    fs::unmount(0);
    if (!fs::mount(*disk, 0)) {
        return disk_fail(context, "remount after extend");
    }
    if (!fs::lookup(path, entry) || entry.size != 1003) {
        return disk_fail(context, "extended size on disk");
    }
    {
        File file(File::DiskFile, path);
        char marker[4];
        if (!file.open() || !file.seek(1000) || file.read(marker, 3) != 3 ||
            marker[0] != 'X' || marker[1] != 'Y' || marker[2] != 'Z') {
            return disk_fail(context, "extended content");
        }
    }
    {
        File file(File::DiskFile, path);
        char hole[223];
        if (!file.open() || !file.seek(777) ||
            file.read(hole, sizeof(hole)) !=
                static_cast<isize>(sizeof(hole))) {
            return disk_fail(context, "hole read");
        }
        for (usize index = 0; index < sizeof(hole); ++index) {
            if (hole[index] != 0) {
                return disk_fail(context, "hole is not zero-filled");
            }
        }
    }
    ctx_print(context, "disk self-test: extend verified\n");

    if (!fs::remove_file(path)) {
        return disk_fail(context, "remove");
    }
    if (fs::lookup(path, entry)) {
        return disk_fail(context, "file still present after remove");
    }
    ctx_print(context, "disk self-test: PASS\n");
    context.severity = severity_max(context.severity, Severity::Info);
    return true;
}

void command_disk_test(JobContext& context, const char*)
{
    (void)run_disk_test(context);
}

// ---------------------------------------------------------------------------
// Filesystem commands
// ---------------------------------------------------------------------------

bool parse_volume_number(const char* argument, u32& number)
{
    char token[32];
    trim_argument(argument, token, sizeof(token));
    const char* cursor = token;
    if (starts_ci(cursor, "disk")) {
        cursor += 4;
    }
    if (*cursor < '0' || *cursor > '9') {
        return false;
    }
    u32 value = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        value = value * 10 + static_cast<u32>(*cursor - '0');
        if (value > fs::MAX_VOLUMES) {
            return false;
        }
        ++cursor;
    }
    if (value == 0 || *cursor != '\0') {
        return false;
    }
    number = value;
    return true;
}

void command_format_cufs(JobContext& context, const char* argument)
{
    u32 number = 0;
    if (!parse_volume_number(argument, number)) {
        ctx_error(context, "usage: FormatCuFS diskN\n");
        return;
    }
    const u32 volume_index = number - 1;
    block::Device* disk = block::data_device(volume_index);
    if (disk == nullptr) {
        ctx_error(context, "disk%u does not exist\n", number);
        return;
    }
    if (disk->boot) {
        ctx_error(context, "refusing to format the boot disk\n");
        return;
    }
    ctx_print(context, "formatting disk%u (%s, %llu MiB) as CuFS...\n",
              number, disk->name,
              static_cast<unsigned long long>(
                  disk->sector_count * block::SECTOR_SIZE / (1024 * 1024)));
    if (fs::format_cufs(*disk, volume_index)) {
        ctx_print(context, "formatted and mounted /disk%u on %s (CuFS)\n",
                  number, disk->name);
        char root[32];
        usize position = 0;
        root[0] = '\0';
        append_text(root, sizeof(root), position, "/disk");
        append_number(root, sizeof(root), position, number, 10);
        cache_drop(root, true);
        copy_text(context.cwd, PATH_CAPACITY, root);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "format failed: %s\n", fs::last_error());
    }
}

void command_format(JobContext& context, const char* argument)
{
    u32 number = 0;
    if (!parse_volume_number(argument, number)) {
        ctx_error(context, "usage: FormatDisk diskN\n");
        return;
    }
    const u32 volume_index = number - 1;
    block::Device* disk = block::data_device(volume_index);
    if (disk == nullptr) {
        ctx_error(context, "disk%u does not exist\n", number);
        return;
    }
    if (disk->boot) {
        ctx_error(context, "refusing to format the boot disk\n");
        return;
    }
    ctx_print(context, "formatting disk%u (%s, %llu MiB) as FAT32...\n",
              number, disk->name,
              static_cast<unsigned long long>(
                  disk->sector_count * block::SECTOR_SIZE / (1024 * 1024)));
    if (fs::format(*disk, volume_index)) {
        ctx_print(context, "formatted and mounted /disk%u on %s\n", number,
                  disk->name);
        char root[32];
        usize position = 0;
        root[0] = '\0';
        append_text(root, sizeof(root), position, "/disk");
        append_number(root, sizeof(root), position, number, 10);
        cache_drop(root, true);
        copy_text(context.cwd, PATH_CAPACITY, root);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "format failed: %s\n", fs::last_error());
    }
}

bool directory_list_callback(const fs::Entry& entry, void* raw_context)
{
    if (!entry.directory) {
        return true;
    }
    auto* list = static_cast<DirectoryListContext*>(raw_context);
    char child[PATH_CAPACITY];
    join_path(list->parent, entry.name, child, sizeof(child));
    ctx_print(*list->context, "%s/\n", child);
    ++list->count;
    return true;
}

bool file_list_callback(const fs::Entry& entry, void* raw_context)
{
    if (entry.directory) {
        return true;
    }
    auto* list = static_cast<DirectoryListContext*>(raw_context);
    char child[PATH_CAPACITY];
    join_path(list->parent, entry.name, child, sizeof(child));
    ctx_print(*list->context, "%10llu  %s\n",
              static_cast<unsigned long long>(entry.size), child);
    ++list->count;
    return true;
}

void command_list_directories(JobContext& context, const char* argument)
{
    char path[PATH_CAPACITY];
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path))) {
        ctx_error(context, "invalid path\n");
        return;
    }
    if (!volume_ready(context, path)) {
        return;
    }
    DirectoryListContext list{&context, path, 0};
    if (!fs::list(path, directory_list_callback, &list)) {
        ctx_error(context, "cannot list %s\n", path);
        return;
    }
    if (list.count == 0) {
        ctx_print(context, "(empty)\n");
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_list_files(JobContext& context, const char* argument)
{
    char path[PATH_CAPACITY];
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path))) {
        ctx_error(context, "invalid path\n");
        return;
    }
    if (!volume_ready(context, path)) {
        return;
    }
    DirectoryListContext list{&context, path, 0};
    if (!fs::list(path, file_list_callback, &list)) {
        ctx_error(context, "cannot list %s\n", path);
        return;
    }
    if (list.count == 0) {
        ctx_print(context, "(empty)\n");
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

// fs::list walks with shared sector state, so a recursive tree walk first
// snapshots each directory into heap memory and only then recurses.
bool collect_directory(const char* path, fs::Entry*& entries, u32& count)
{
    struct Counter {
        u32 count;
    };
    Counter counter{0};
    auto count_entry = [](const fs::Entry&, void* raw) -> bool {
        ++static_cast<Counter*>(raw)->count;
        return true;
    };
    if (!fs::list(path, count_entry, &counter)) {
        return false;
    }
    entries = nullptr;
    count = counter.count;
    if (count == 0) {
        return true;
    }
    entries = static_cast<fs::Entry*>(
        heap::allocate(count * sizeof(fs::Entry)));
    if (entries == nullptr) {
        return false;
    }
    struct Filler {
        fs::Entry* entries;
        u32 count;
        u32 used;
    };
    Filler filler{entries, count, 0};
    auto fill_entry = [](const fs::Entry& entry, void* raw) -> bool {
        auto* state = static_cast<Filler*>(raw);
        if (state->used < state->count) {
            state->entries[state->used++] = entry;
        }
        return true;
    };
    if (!fs::list(path, fill_entry, &filler)) {
        heap::deallocate(entries);
        entries = nullptr;
        count = 0;
        return false;
    }
    count = filler.used;
    return true;
}

void print_tree(JobContext& context, const char* path, u32 depth)
{
    if (depth > MAX_TREE_DEPTH) {
        ctx_warn(context, "%s: directory tree is too deep\n", path);
        return;
    }
    fs::Entry* entries = nullptr;
    u32 count = 0;
    if (!collect_directory(path, entries, count)) {
        ctx_error(context, "cannot enumerate %s\n", path);
        return;
    }
    if (count == 0) {
        ctx_print(context, "(empty)\n");
    }
    for (u32 index = 0; index < count; ++index) {
        const fs::Entry& entry = entries[index];
        char line[PATH_CAPACITY];
        usize position = 0;
        line[0] = '\0';
        for (u32 indent = 0; indent < depth; ++indent) {
            append_text(line, sizeof(line), position, "  ");
        }
        append_text(line, sizeof(line), position, entry.name);
        if (entry.directory) {
            append_char(line, sizeof(line), position, '/');
        }
        append_char(line, sizeof(line), position, '\n');
        ctx_print(context, "%s", line);
        if (entry.directory) {
            char child[PATH_CAPACITY];
            join_path(path, entry.name, child, sizeof(child));
            print_tree(context, child, depth + 1);
        }
    }
    heap::deallocate(entries);
}

void command_filesystem_tree(JobContext& context, const char* argument)
{
    char path[PATH_CAPACITY];
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path))) {
        ctx_error(context, "invalid path\n");
        return;
    }
    if (!volume_ready(context, path)) {
        return;
    }
    fs::Entry root;
    if (!fs::lookup(path, root) || !root.directory) {
        ctx_error(context, "not a directory: %s\n", path);
        return;
    }
    ctx_print(context, "%s/\n", path);
    print_tree(context, path, 1);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_create_directory(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: CreateDirectory <path>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    if (fs::make_directory(path)) {
        ctx_print(context, "created directory %s\n", path);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "mkdir failed: %s\n", path);
    }
}

bool remove_tree(JobContext& context, const char* path, u32 depth,
                 u32& removed)
{
    if (depth > MAX_TREE_DEPTH) {
        ctx_error(context, "directory tree is too deep\n");
        return false;
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry)) {
        ctx_error(context, "no such file or directory: %s\n", path);
        return false;
    }
    if (!entry.directory) {
        if (!fs::remove_file(path)) {
            ctx_error(context, "cannot remove %s\n", path);
            return false;
        }
        ++removed;
        return true;
    }
    if (volume_of(path) != 0 && strlen(path) <= 6) {
        ctx_error(context, "refusing to remove a volume root\n");
        return false;
    }

    EntryBuffer* buffer = static_cast<EntryBuffer*>(heap::allocate(sizeof(EntryBuffer)));
    if (buffer == nullptr) {
        ctx_error(context, "out of memory\n");
        return false;
    }
    buffer->count = 0;
    buffer->overflow = false;
    auto collect = [](const fs::Entry& candidate, void* raw) -> bool {
        auto* state = static_cast<EntryBuffer*>(raw);
        if (state->count >= MAX_TREE_ENTRIES) {
            state->overflow = true;
            return true;
        }
        state->entries[state->count++] = candidate;
        return true;
    };
    if (!fs::list(path, collect, buffer) || buffer->overflow) {
        heap::deallocate(buffer);
        ctx_error(context, "cannot enumerate %s (too many entries?)\n", path);
        return false;
    }
    for (u32 index = 0; index < buffer->count; ++index) {
        char child[PATH_CAPACITY];
        join_path(path, buffer->entries[index].name, child, sizeof(child));
        if (!remove_tree(context, child, depth + 1, removed)) {
            heap::deallocate(buffer);
            return false;
        }
    }
    heap::deallocate(buffer);
    if (!fs::remove_directory(path)) {
        ctx_error(context, "cannot remove directory %s\n", path);
        return false;
    }
    ++removed;
    return true;
}

void command_destroy_directory(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: DestroyDirectory <path>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    u32 removed = 0;
    if (remove_tree(context, path, 0, removed)) {
        cache_drop(path, true);
        ctx_print(context, "removed directory %s\n", path);
        context.severity = severity_max(context.severity, Severity::Info);
    }
}

void command_change_directory(JobContext& context, const char* argument)
{
    char path[PATH_CAPACITY];
    if (context.locked_cwd != nullptr && *context.locked_cwd) {
        ctx_error(context, "work directory is locked (UnlockWorkDirectory)\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry) || !entry.directory) {
        ctx_error(context, "not a directory: %s\n", path);
        return;
    }
    copy_text(context.cwd, PATH_CAPACITY, path);
    char display[PATH_CAPACITY];
    display_path(path, display, sizeof(display));
    ctx_print(context, "work directory: %s\n", display);
    context.severity = severity_max(context.severity, Severity::Info);
    run_autorum(context, path, 0);
}

void command_lock_directory(JobContext& context, const char*)
{
    if (context.locked_cwd == nullptr) {
        ctx_error(context, "this context has no work directory\n");
        return;
    }
    *context.locked_cwd = true;
    ctx_print(context, "work directory locked\n");
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_unlock_directory(JobContext& context, const char*)
{
    if (context.locked_cwd == nullptr) {
        ctx_error(context, "this context has no work directory\n");
        return;
    }
    *context.locked_cwd = false;
    ctx_print(context, "work directory unlocked\n");
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_create_file(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: CreateFile <path>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    if (fs::create_file(path)) {
        ctx_print(context, "created file %s\n", path);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "mkfile failed: %s\n", path);
    }
}

void command_destroy_file(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: DestroyFile <path>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    if (fs::remove_file(path)) {
        ctx_print(context, "removed file %s\n", path);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "rmfile failed: %s\n", path);
    }
}

bool copy_file_impl(JobContext& context, const char* source,
                    const char* destination, bool overwrite)
{
    fs::Entry source_entry;
    if (!fs::lookup(source, source_entry) || source_entry.directory) {
        ctx_error(context, "cannot read file %s\n", source);
        return false;
    }

    char target[PATH_CAPACITY];
    copy_text(target, sizeof(target), destination);
    fs::Entry target_entry;
    if (fs::lookup(target, target_entry) && target_entry.directory) {
        char joined[PATH_CAPACITY];
        join_path(target, base_name(source), joined, sizeof(joined));
        copy_text(target, sizeof(target), joined);
        if (fs::lookup(target, target_entry) && target_entry.directory) {
            ctx_error(context, "%s is a directory\n", target);
            return false;
        }
    }
    const bool exists = fs::lookup(target, target_entry);
    if (exists && !target_entry.directory && !overwrite) {
        ctx_error(context, "%s already exists\n", target);
        return false;
    }
    if (!exists && !fs::create_file(target)) {
        ctx_error(context, "cannot create %s\n", target);
        return false;
    }

    File input(File::DiskFile, source);
    File output(File::DiskFile, target);
    if (!input.open() || !output.open()) {
        ctx_error(context, "cannot open %s\n",
                  !input.is_open() ? source : target);
        return false;
    }
    if (!output.truncate(0)) {
        ctx_error(context, "cannot truncate %s\n", target);
        return false;
    }
    char buffer[512];
    usize total = 0;
    for (;;) {
        const isize got = input.read(buffer, sizeof(buffer));
        if (got < 0) {
            ctx_error(context, "read failed: %s\n", source);
            return false;
        }
        if (got == 0) {
            break;
        }
        const isize wrote = output.write(buffer, static_cast<usize>(got));
        if (wrote != got) {
            ctx_error(context, "write failed: %s\n", target);
            return false;
        }
        total += static_cast<usize>(got);
    }
    output.close();
    input.close();
    ctx_print(context, "copied %s -> %s (%llu bytes)\n", source, target,
              static_cast<unsigned long long>(total));
    context.severity = severity_max(context.severity, Severity::Info);
    return true;
}

bool copy_tree_impl(JobContext& context, const char* source,
                    const char* destination, u32 depth)
{
    if (depth > MAX_TREE_DEPTH) {
        ctx_error(context, "directory tree is too deep\n");
        return false;
    }
    fs::Entry source_entry;
    if (!fs::lookup(source, source_entry) || !source_entry.directory) {
        ctx_error(context, "not a directory: %s\n", source);
        return false;
    }
    fs::Entry destination_entry;
    if (!fs::lookup(destination, destination_entry)) {
        if (!fs::make_directory(destination)) {
            ctx_error(context, "cannot create %s\n", destination);
            return false;
        }
    } else if (!destination_entry.directory) {
        ctx_error(context, "%s is not a directory\n", destination);
        return false;
    }

    EntryBuffer* buffer = static_cast<EntryBuffer*>(heap::allocate(sizeof(EntryBuffer)));
    if (buffer == nullptr) {
        ctx_error(context, "out of memory\n");
        return false;
    }
    buffer->count = 0;
    buffer->overflow = false;
    auto collect = [](const fs::Entry& candidate, void* raw) -> bool {
        auto* state = static_cast<EntryBuffer*>(raw);
        if (state->count >= MAX_TREE_ENTRIES) {
            state->overflow = true;
            return true;
        }
        state->entries[state->count++] = candidate;
        return true;
    };
    if (!fs::list(source, collect, buffer) || buffer->overflow) {
        heap::deallocate(buffer);
        ctx_error(context, "cannot enumerate %s (too many entries?)\n",
                  source);
        return false;
    }
    for (u32 index = 0; index < buffer->count; ++index) {
        char source_child[PATH_CAPACITY];
        char destination_child[PATH_CAPACITY];
        join_path(source, buffer->entries[index].name, source_child,
                  sizeof(source_child));
        join_path(destination, buffer->entries[index].name, destination_child,
                  sizeof(destination_child));
        if (buffer->entries[index].directory) {
            if (!copy_tree_impl(context, source_child, destination_child,
                                depth + 1)) {
                heap::deallocate(buffer);
                return false;
            }
        } else if (!copy_file_impl(context, source_child, destination_child,
                                   true)) {
            heap::deallocate(buffer);
            return false;
        }
    }
    heap::deallocate(buffer);
    ctx_print(context, "copied directory %s -> %s\n", source, destination);
    context.severity = severity_max(context.severity, Severity::Info);
    return true;
}

void command_copy_file(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char source[PATH_CAPACITY];
    char destination[PATH_CAPACITY];
    if (!next_token(cursor, source, sizeof(source)) ||
        !next_token(cursor, destination, sizeof(destination))) {
        ctx_error(context, "usage: CopyFile <source> <destination>\n");
        return;
    }
    char source_path[PATH_CAPACITY];
    char destination_path[PATH_CAPACITY];
    if (!resolve_path(context.cwd, source, source_path, sizeof(source_path)) ||
        !resolve_path(context.cwd, destination, destination_path,
                      sizeof(destination_path)) ||
        !volume_ready(context, source_path) ||
        !volume_ready(context, destination_path)) {
        return;
    }
    (void)copy_file_impl(context, source_path, destination_path, true);
}

void command_copy_directory(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char source[PATH_CAPACITY];
    char destination[PATH_CAPACITY];
    if (!next_token(cursor, source, sizeof(source)) ||
        !next_token(cursor, destination, sizeof(destination))) {
        ctx_error(context, "usage: CopyDirectory <source> <destination>\n");
        return;
    }
    char source_path[PATH_CAPACITY];
    char destination_path[PATH_CAPACITY];
    if (!resolve_path(context.cwd, source, source_path, sizeof(source_path)) ||
        !resolve_path(context.cwd, destination, destination_path,
                      sizeof(destination_path)) ||
        !volume_ready(context, source_path) ||
        !volume_ready(context, destination_path)) {
        return;
    }
    (void)copy_tree_impl(context, source_path, destination_path, 0);
}

void command_cut_file(JobContext& context, const char* argument)
{
    if (context.term == nullptr) {
        ctx_error(context, "clipboard is only available to terminal jobs\n");
        return;
    }
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0' ||
        !resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry) || entry.directory) {
        ctx_error(context, "not a file: %s\n", path);
        return;
    }
    copy_text(context.term->clip_path, PATH_CAPACITY, path);
    context.term->clip_type = 1;
    ctx_print(context, "cut file %s\n", path);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_cut_directory(JobContext& context, const char* argument)
{
    if (context.term == nullptr) {
        ctx_error(context, "clipboard is only available to terminal jobs\n");
        return;
    }
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0' ||
        !resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry) || !entry.directory) {
        ctx_error(context, "not a directory: %s\n", path);
        return;
    }
    copy_text(context.term->clip_path, PATH_CAPACITY, path);
    context.term->clip_type = 2;
    ctx_print(context, "cut directory %s\n", path);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_paste_file(JobContext& context, const char* argument)
{
    if (context.term == nullptr || context.term->clip_type != 1) {
        ctx_error(context, "clipboard does not hold a file (CutFile first)\n");
        return;
    }
    char requested[PATH_CAPACITY];
    char destination[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0' ||
        !resolve_argument_path(context.cwd, argument, destination,
                               sizeof(destination)) ||
        !volume_ready(context, destination)) {
        return;
    }
    fs::Entry destination_entry;
    if (fs::lookup(destination, destination_entry) &&
        destination_entry.directory) {
        char joined[PATH_CAPACITY];
        join_path(destination, base_name(context.term->clip_path), joined,
                  sizeof(joined));
        copy_text(destination, sizeof(destination), joined);
    }
    if (!copy_file_impl(context, context.term->clip_path, destination, false)) {
        return;
    }
    if (!fs::remove_file(context.term->clip_path)) {
        ctx_warn(context, "copied but could not remove %s\n",
                 context.term->clip_path);
        return;
    }
    ctx_print(context, "moved %s -> %s\n", context.term->clip_path,
              destination);
    context.term->clip_type = 0;
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_paste_directory(JobContext& context, const char* argument)
{
    if (context.term == nullptr || context.term->clip_type != 2) {
        ctx_error(context,
                  "clipboard does not hold a directory (CutDirectory first)\n");
        return;
    }
    char requested[PATH_CAPACITY];
    char destination[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0' ||
        !resolve_argument_path(context.cwd, argument, destination,
                               sizeof(destination)) ||
        !volume_ready(context, destination)) {
        return;
    }
    fs::Entry destination_entry;
    if (fs::lookup(destination, destination_entry) &&
        destination_entry.directory) {
        char joined[PATH_CAPACITY];
        join_path(destination, base_name(context.term->clip_path), joined,
                  sizeof(joined));
        copy_text(destination, sizeof(destination), joined);
    }
    if (!copy_tree_impl(context, context.term->clip_path, destination, 0)) {
        return;
    }
    u32 removed = 0;
    if (!remove_tree(context, context.term->clip_path, 0, removed)) {
        ctx_warn(context, "copied but could not remove %s\n",
                 context.term->clip_path);
        return;
    }
    ctx_print(context, "moved %s -> %s\n", context.term->clip_path,
              destination);
    context.term->clip_type = 0;
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_rename_file(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char source[PATH_CAPACITY];
    char new_name[PATH_CAPACITY];
    if (!next_token(cursor, source, sizeof(source)) ||
        !next_token(cursor, new_name, sizeof(new_name))) {
        ctx_error(context, "usage: RenameFile <path> <newname>\n");
        return;
    }
    char source_path[PATH_CAPACITY];
    char destination[PATH_CAPACITY];
    if (!resolve_path(context.cwd, source, source_path, sizeof(source_path)) ||
        !volume_ready(context, source_path)) {
        return;
    }
    if (new_name[0] == '/') {
        if (!resolve_path(context.cwd, new_name, destination,
                          sizeof(destination))) {
            return;
        }
    } else {
        char parent[PATH_CAPACITY];
        parent_path(source_path, parent, sizeof(parent));
        join_path(parent, new_name, destination, sizeof(destination));
    }
    if (!volume_ready(context, destination)) {
        return;
    }
    if (!copy_file_impl(context, source_path, destination, false)) {
        return;
    }
    if (!fs::remove_file(source_path)) {
        ctx_warn(context, "copied but could not remove %s\n", source_path);
        return;
    }
    ctx_print(context, "renamed %s -> %s\n", source_path, destination);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_rename_directory(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char source[PATH_CAPACITY];
    char new_name[PATH_CAPACITY];
    if (!next_token(cursor, source, sizeof(source)) ||
        !next_token(cursor, new_name, sizeof(new_name))) {
        ctx_error(context, "usage: RenameDirectory <path> <newname>\n");
        return;
    }
    char source_path[PATH_CAPACITY];
    char destination[PATH_CAPACITY];
    if (!resolve_path(context.cwd, source, source_path, sizeof(source_path)) ||
        !volume_ready(context, source_path)) {
        return;
    }
    if (new_name[0] == '/') {
        if (!resolve_path(context.cwd, new_name, destination,
                          sizeof(destination))) {
            return;
        }
    } else {
        char parent[PATH_CAPACITY];
        parent_path(source_path, parent, sizeof(parent));
        join_path(parent, new_name, destination, sizeof(destination));
    }
    if (!volume_ready(context, destination)) {
        return;
    }
    if (!copy_tree_impl(context, source_path, destination, 0)) {
        return;
    }
    u32 removed = 0;
    if (!remove_tree(context, source_path, 0, removed)) {
        ctx_warn(context, "copied but could not remove %s\n", source_path);
        return;
    }
    ctx_print(context, "renamed %s -> %s\n", source_path, destination);
    context.severity = severity_max(context.severity, Severity::Info);
}

void write_file(JobContext& context, const char* argument, bool append)
{
    char path_argument[PATH_CAPACITY];
    char text[LINE_CAPACITY];
    const char* cursor = argument;
    if (!next_token(cursor, path_argument, sizeof(path_argument))) {
        ctx_error(context, append ? "usage: AppendFile <path> <text>\n"
                                  : "usage: StoreFile <path> <text>\n");
        return;
    }
    trim_argument(cursor, text, sizeof(text));

    char path[PATH_CAPACITY];
    if (!resolve_path(context.cwd, path_argument, path, sizeof(path))) {
        ctx_error(context, "invalid path\n");
        return;
    }
    char cache_directory[PATH_CAPACITY];
    if (is_cache_path(path, cache_directory, sizeof(cache_directory))) {
        DirectoryCache* cache = cache_acquire(cache_directory);
        const usize bytes = strlen(text);
        if (append) {
            if (static_cast<usize>(cache->length) + bytes > CACHE_CAPACITY) {
                ctx_error(context, "cache file is full\n");
                return;
            }
            memcpy(cache->data + cache->length, text, bytes);
            cache->length += static_cast<u32>(bytes);
        } else {
            if (bytes > CACHE_CAPACITY) {
                ctx_error(context, "cache file is full\n");
                return;
            }
            memcpy(cache->data, text, bytes);
            cache->length = static_cast<u32>(bytes);
        }
        ctx_print(context, "wrote %llu bytes to ...\n",
                  static_cast<unsigned long long>(bytes));
        context.severity = severity_max(context.severity, Severity::Info);
        return;
    }
    if (!volume_ready(context, path)) {
        return;
    }
    fs::Entry existing;
    if (fs::lookup(path, existing)) {
        if (existing.directory) {
            ctx_error(context, "%s is a directory\n", path);
            return;
        }
    } else if (!fs::create_file(path)) {
        ctx_error(context, "cannot create %s\n", path);
        return;
    }

    File file(File::DiskFile, path);
    if (!file.open()) {
        ctx_error(context, "cannot open %s for writing\n", path);
        return;
    }
    if (append) {
        if (!file.seek(file.size())) {
            ctx_error(context, "cannot seek %s\n", path);
            return;
        }
    } else if (!file.truncate(0)) {
        ctx_error(context, "cannot truncate %s\n", path);
        return;
    }

    const usize bytes = strlen(text);
    if (bytes != 0) {
        const isize written = file.write(text, bytes);
        if (written < 0 || static_cast<usize>(written) != bytes) {
            ctx_error(context, "write failed: %s\n", path);
            return;
        }
    }
    file.close();
    ctx_print(context, "wrote %llu bytes to %s\n",
              static_cast<unsigned long long>(bytes), path);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_store_file(JobContext& context, const char* argument)
{
    write_file(context, argument, false);
}

void command_append_file(JobContext& context, const char* argument)
{
    write_file(context, argument, true);
}

namespace {
int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
} // namespace

void command_hex_append(JobContext& context, const char* argument)
{
    char path_argument[PATH_CAPACITY];
    char hex[LINE_CAPACITY];
    const char* cursor = argument;
    if (!next_token(cursor, path_argument, sizeof(path_argument))) {
        ctx_error(context, "usage: HexAppend <path> <hex bytes>\n");
        return;
    }
    trim_argument(cursor, hex, sizeof(hex));

    u8 bytes[LINE_CAPACITY / 2];
    usize count = 0;
    const usize length = strlen(hex);
    usize index = 0;
    while (index < length) {
        if (hex[index] == ' ') {
            ++index;
            continue;
        }
        const int high = hex_nibble(hex[index]);
        const int low = index + 1 < length ? hex_nibble(hex[index + 1]) : -1;
        if (high < 0 || low < 0) {
            ctx_error(context, "invalid hex byte at offset %llu\n",
                      static_cast<unsigned long long>(index));
            return;
        }
        if (count >= sizeof(bytes)) {
            ctx_error(context, "hex payload is too long\n");
            return;
        }
        bytes[count++] = static_cast<u8>((high << 4) | low);
        index += 2;
    }

    char path[PATH_CAPACITY];
    if (!resolve_path(context.cwd, path_argument, path, sizeof(path))) {
        ctx_error(context, "invalid path\n");
        return;
    }
    if (!volume_ready(context, path)) {
        return;
    }
    fs::Entry existing;
    if (fs::lookup(path, existing)) {
        if (existing.directory) {
            ctx_error(context, "%s is a directory\n", path);
            return;
        }
    } else if (!fs::create_file(path)) {
        ctx_error(context, "cannot create %s\n", path);
        return;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        ctx_error(context, "cannot open %s for writing\n", path);
        return;
    }
    if (!file.seek(file.size())) {
        ctx_error(context, "cannot seek %s\n", path);
        file.close();
        return;
    }
    if (count != 0) {
        const isize written = file.write(bytes, count);
        if (written < 0 || static_cast<usize>(written) != count) {
            ctx_error(context, "write failed: %s\n", path);
            file.close();
            return;
        }
    }
    file.close();
    ctx_print(context, "hex +%llu bytes -> %s\n",
              static_cast<unsigned long long>(count), path);
}

void command_show_file(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: ShowFile <path>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path))) {
        ctx_error(context, "invalid path\n");
        return;
    }
    char cache_directory[PATH_CAPACITY];
    if (is_cache_path(path, cache_directory, sizeof(cache_directory))) {
        DirectoryCache* cache = cache_lookup(cache_directory);
        if (cache != nullptr) {
            for (u32 index = 0; index < cache->length; ++index) {
                console::put(cache->data[index]);
            }
        }
        console::put('\n');
        context.severity = severity_max(context.severity, Severity::Info);
        return;
    }
    if (!volume_ready(context, path)) {
        return;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        ctx_error(context, "cannot open %s\n", path);
        return;
    }
    char buffer[257];
    for (;;) {
        const isize got = file.read(buffer, sizeof(buffer));
        if (got < 0) {
            ctx_error(context, "read error\n");
            return;
        }
        if (got == 0) {
            break;
        }
        for (isize index = 0; index < got; ++index) {
            console::put(buffer[index]);
        }
    }
    console::put('\n');
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_run(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    const char* cursor = argument;
    if (!next_token(cursor, requested, sizeof(requested))) {
        ctx_error(context, "usage: Run <path.cuex> [args...]\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, requested, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }

    char storage[31][128];
    const char* argv[32];
    u32 argc = 0;
    argv[argc++] = path;
    char token[128];
    while (argc < 32 && next_token(cursor, token, sizeof(token))) {
        usize length = strlen(token);
        if (length + 1 > sizeof(storage[argc - 1])) {
            ctx_error(context, "argument is too long\n");
            return;
        }
        memcpy(storage[argc - 1], token, length + 1);
        argv[argc] = storage[argc - 1];
        ++argc;
    }
    (void)user::run(path, argv, argc);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_load_module(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: LoadModule <path.cukm|name>\n");
        return;
    }

    bool found = false;
    bool plain_name = true;
    for (const char* scan = requested; *scan != '\0'; ++scan) {
        if (*scan == '/' || *scan == '.') {
            plain_name = false;
            break;
        }
    }
    if (plain_name) {
        // Name form: LoadModule CuInstaller searches \modules on every mounted
        // volume (current volume first, and <name>-aarch64.cukm on AArch64),
        // then the legacy system and root locations.
        char name[96];
        usize length = 0;
        while (requested[length] != '\0' && length + 1 < sizeof(name)) {
            name[length] = requested[length];
            ++length;
        }
        name[length] = '\0';
#if defined(__aarch64__)
        // dist/installer ships CuInstaller-aarch64.cukm; accept both spellings.
        const char* suffixes[2] = {"-aarch64", ""};
#else
        const char* suffixes[1] = {""};
#endif
        const u32 suffix_count =
            static_cast<u32>(sizeof(suffixes) / sizeof(suffixes[0]));
        char candidate[PATH_CAPACITY];
        auto try_prefix = [&](const char* prefix) {
            if (found) {
                return;
            }
            for (u32 suffix_index = 0; suffix_index < suffix_count;
                 ++suffix_index) {
                usize position = 0;
                append_text(candidate, sizeof(candidate), position, prefix);
                append_text(candidate, sizeof(candidate), position, name);
                append_text(candidate, sizeof(candidate), position,
                            suffixes[suffix_index]);
                append_text(candidate, sizeof(candidate), position, ".cukm");
                fs::Entry entry;
                if (fs::lookup(candidate, entry) && !entry.directory) {
                    const usize copy = strlen(candidate);
                    memcpy(path, candidate, copy + 1);
                    found = true;
                    return;
                }
            }
        };

        const u32 cwd_volume = volume_of(context.cwd);
        const u32 first_volume = (cwd_volume != 0 ? cwd_volume : 1) - 1;
        char modules_root[32];
        char searched[128];
        usize searched_position = 0;
        searched[0] = '\0';
        for (u32 offset = 0; offset < fs::MAX_VOLUMES && !found; ++offset) {
            const u32 volume = (first_volume + offset) % fs::MAX_VOLUMES;
            if (!fs::mounted(volume)) {
                continue;
            }
            usize position = 0;
            modules_root[0] = '\0';
            append_text(modules_root, sizeof(modules_root), position, "/disk");
            append_number(modules_root, sizeof(modules_root), position,
                          volume + 1, 10);
            append_text(modules_root, sizeof(modules_root), position,
                        "/modules/");
            if (searched_position != 0) {
                append_text(searched, sizeof(searched), searched_position, " ");
            }
            append_text(searched, sizeof(searched), searched_position, "/disk");
            append_number(searched, sizeof(searched), searched_position,
                          volume + 1, 10);
            append_text(searched, sizeof(searched), searched_position,
                        "/modules");
            try_prefix(modules_root);
        }
        if (!found) {
            try_prefix("/disk1/system/modules/");
            try_prefix("/disk1/");
        }
        if (!found) {
            ctx_error(context, "module not found: %s (searched %s)\n",
                      requested,
                      searched_position != 0 ? searched : "/diskN/modules");
            return;
        }
    }
    if (!found &&
        (!resolve_argument_path(context.cwd, requested, path, sizeof(path)) ||
         !volume_ready(context, path))) {
        ctx_error(context, "module not found: %s\n", requested);
        return;
    }
    if (module::load_file(path)) {
        ctx_print(context, "module loaded: %s\n", path);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "module load failed: %s\n", path);
    }
}

void command_unload_module(JobContext& context, const char* argument)
{
    char name[64];
    trim_argument(argument, name, sizeof(name));
    if (name[0] == '\0') {
        ctx_error(context, "usage: UnloadModule <name>\n");
        return;
    }
    if (module::unload(name)) {
        ctx_print(context, "module unloaded: %s\n", name);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "cannot unload module: %s\n", name);
    }
}

void command_load_driver(JobContext& context, const char* argument)
{
    char name[64];
    trim_argument(argument, name, sizeof(name));
    if (name[0] == '\0') {
        ctx_error(context, "usage: LoadDriver <name>\n");
        return;
    }
    if (driver::count() == 0) {
        (void)driver::scan();
    }
    if (driver::load(name)) {
        ctx_print(context, "driver loaded: %s\n", name);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "cannot load driver %s: %s\n", name,
                  driver::last_error());
    }
}

void command_unload_driver(JobContext& context, const char* argument)
{
    char name[64];
    trim_argument(argument, name, sizeof(name));
    if (name[0] == '\0') {
        ctx_error(context, "usage: UnloadDriver <name>\n");
        return;
    }
    if (driver::unload(name)) {
        ctx_print(context, "driver unloaded: %s\n", name);
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        ctx_error(context, "cannot unload driver %s: %s\n", name,
                  driver::last_error());
    }
}

void command_module_tests(JobContext& context, const char*)
{
    u32 passed = 0;
    u32 failed = 0;
    if (!module::run_tests(passed, failed)) {
        ctx_error(context, "cu.test service is not available\n");
        return;
    }
    ctx_print(context, "module self-tests: %u passed, %u failed\n", passed,
              failed);
    if (failed != 0) {
        context.severity = severity_max(context.severity, Severity::Warning);
    } else {
        context.severity = severity_max(context.severity, Severity::Info);
    }
}

void command_spawn(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    const char* cursor = argument;
    if (!next_token(cursor, requested, sizeof(requested))) {
        ctx_error(context, "usage: Spawn <path.cuex> [args...]\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, requested, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    if (!process::available()) {
        ctx_error(context, "process execution is not available\n");
        return;
    }
    char storage[8][128];
    const char* arguments[8];
    u32 count = 0;
    char token[128];
    while (count < 8 && next_token(cursor, token, sizeof(token))) {
        usize length = strlen(token);
        if (length + 1 > sizeof(storage[count])) {
            ctx_error(context, "argument is too long\n");
            return;
        }
        memcpy(storage[count], token, length + 1);
        arguments[count] = storage[count];
        ++count;
    }
    u32 id = 0;
    if (!process::spawn(path, arguments, count, id)) {
        ctx_error(context, "cannot spawn %s\n", path);
        return;
    }
    ctx_print(context, "process %u started: %s\n", id, path);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_process_wait(JobContext& context, const char* argument)
{
    char token[32];
    trim_argument(argument, token, sizeof(token));
    u32 id = 0;
    if (!parse_u32(token, id) || id == 0) {
        ctx_error(context, "usage: ProcessWait <id>\n");
        return;
    }
    i32 status = 0;
    if (!process::wait(id, status)) {
        ctx_error(context, "no such process: %u\n", id);
        return;
    }
    ctx_print(context, "process %u exited with code %d\n", id, status);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_process_list(JobContext& context, const char*)
{
    bool any = false;
    for (u32 index = 0; index < process::MAX_PROCESSES; ++index) {
        process::Info info{};
        if (!process::info(index, info)) {
            continue;
        }
        any = true;
        ctx_print(context, "process %u pid %u thread %u %s %s\n",
                  info.id, info.pid, info.thread_id,
                  info.state == process::State::Running ? "running" : "done",
                  info.name != nullptr ? info.name : "?");
    }
    if (!any) {
        ctx_print(context, "(no processes)\n");
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_run_image(JobContext& context, const char* argument)
{
    char address_text[64];
    char size_text[64];
    const char* cursor = argument;
    if (!next_token(cursor, address_text, sizeof(address_text)) ||
        !next_token(cursor, size_text, sizeof(size_text))) {
        ctx_error(context, "usage: RunImage <physical-address> <size>\n");
        return;
    }
    u32 address = 0;
    u32 size = 0;
    if (!parse_u32(address_text, address) || !parse_u32(size_text, size) ||
        size == 0) {
        ctx_error(context, "invalid address or size\n");
        return;
    }
#if defined(__x86_64__)
    (void)user::run_image(
        reinterpret_cast<const u8*>(static_cast<uptr>(address)),
        static_cast<usize>(size));
    context.severity = severity_max(context.severity, Severity::Info);
#else
    (void)address;
    (void)size;
    ctx_error(context, "RunImage is only supported on AMD64\n");
#endif
}

void command_load_file(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: LoadFile <path>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        ctx_error(context, "cannot open %s\n", path);
        return;
    }
    const usize size = file.size();
    if (size == 0 || size > 1024 * 1024) {
        ctx_error(context, "file is empty or too large\n");
        return;
    }
    i32 slot = -1;
    for (u32 index = 0; index < MAX_MEMORY_HANDLES; ++index) {
        if (!g_memory[index].used) {
            slot = static_cast<i32>(index);
            break;
        }
    }
    if (slot < 0) {
        ctx_error(context, "no free memory handle\n");
        return;
    }
    u8* data = static_cast<u8*>(heap::allocate(size));
    if (data == nullptr) {
        ctx_error(context, "out of memory\n");
        return;
    }
    usize offset = 0;
    while (offset < size) {
        const isize got = file.read(data + offset, size - offset);
        if (got <= 0) {
            heap::deallocate(data);
            ctx_error(context, "read failed: %s\n", path);
            return;
        }
        offset += static_cast<usize>(got);
    }
    g_memory[slot].used = true;
    g_memory[slot].data = data;
    g_memory[slot].size = size;
    ctx_print(context, "loaded %s into handle %d (%llu bytes)\n", path,
              slot + 1, static_cast<unsigned long long>(size));
    context.severity = severity_max(context.severity, Severity::Info);
}

// ---------------------------------------------------------------------------
// Memory handles
// ---------------------------------------------------------------------------

MemoryHandle* handle_by_id(u32 id)
{
    if (id == 0 || id > MAX_MEMORY_HANDLES) {
        return nullptr;
    }
    MemoryHandle& handle = g_memory[id - 1];
    return handle.used ? &handle : nullptr;
}

void command_allocate_memory(JobContext& context, const char* argument)
{
    char token[32];
    u32 size = 0;
    trim_argument(argument, token, sizeof(token));
    if (!parse_u32(token, size) || size == 0 || size > 1024 * 1024) {
        ctx_error(context, "usage: AllocateMemory <bytes>\n");
        return;
    }
    i32 slot = -1;
    for (u32 index = 0; index < MAX_MEMORY_HANDLES; ++index) {
        if (!g_memory[index].used) {
            slot = static_cast<i32>(index);
            break;
        }
    }
    if (slot < 0) {
        ctx_error(context, "no free memory handle\n");
        return;
    }
    u8* data = static_cast<u8*>(heap::allocate(size));
    if (data == nullptr) {
        ctx_error(context, "out of memory\n");
        return;
    }
    memset(data, 0, size);
    g_memory[slot].used = true;
    g_memory[slot].data = data;
    g_memory[slot].size = size;
    ctx_print(context, "handle %d allocated (%u bytes)\n", slot + 1, size);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_free_memory(JobContext& context, const char* argument)
{
    char token[32];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    MemoryHandle* handle = parse_u32(token, id) ? handle_by_id(id) : nullptr;
    if (handle == nullptr) {
        ctx_error(context, "usage: FreeMemory <handle>\n");
        return;
    }
    heap::deallocate(handle->data);
    handle->used = false;
    handle->data = nullptr;
    handle->size = 0;
    ctx_print(context, "handle %u freed\n", id);
    context.severity = severity_max(context.severity, Severity::Info);
}

void dump_bytes(JobContext& context, const u8* data, usize size,
                usize offset, usize length)
{
    if (offset >= size) {
        ctx_error(context, "offset is outside the handle\n");
        return;
    }
    if (length > size - offset) {
        length = size - offset;
    }
    if (length > 1024) {
        length = 1024;
    }
    for (usize base = 0; base < length; base += 16) {
        ctx_print(context, "%08llx  ",
                  static_cast<unsigned long long>(offset + base));
        for (usize index = 0; index < 16; ++index) {
            if (base + index < length) {
                ctx_print(context, "%02x ",
                          static_cast<unsigned int>(data[offset + base + index]));
            } else {
                ctx_print(context, "   ");
            }
        }
        ctx_print(context, " |");
        for (usize index = 0; index < 16 && base + index < length; ++index) {
            const u8 value = data[offset + base + index];
            console::put(value >= 0x20 && value < 0x7F
                             ? static_cast<char>(value)
                             : '.');
        }
        ctx_print(context, "|\n");
    }
}

void command_write_memory(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char id_text[16];
    char offset_text[16];
    if (!next_token(cursor, id_text, sizeof(id_text)) ||
        !next_token(cursor, offset_text, sizeof(offset_text))) {
        ctx_error(context,
                  "usage: WriteMemory <handle> <offset> <hex bytes>\n");
        return;
    }
    u32 id = 0;
    u32 offset = 0;
    MemoryHandle* handle = parse_u32(id_text, id) ? handle_by_id(id) : nullptr;
    if (handle == nullptr || !parse_u32(offset_text, offset) ||
        offset > handle->size) {
        ctx_error(context, "invalid handle or offset\n");
        return;
    }
    u8 bytes[256];
    const u32 count = parse_hex_bytes(cursor, bytes, sizeof(bytes));
    if (count == 0 || offset + count > handle->size) {
        ctx_error(context, "invalid hex data or range\n");
        return;
    }
    memcpy(handle->data + offset, bytes, count);
    ctx_print(context, "wrote %u bytes at offset %u\n", count, offset);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_read_memory(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char id_text[16];
    char offset_text[16];
    char length_text[16];
    if (!next_token(cursor, id_text, sizeof(id_text))) {
        ctx_error(context,
                  "usage: ReadMemory <handle> [offset] [length]\n");
        return;
    }
    u32 id = 0;
    u32 offset = 0;
    u32 length = 0;
    MemoryHandle* handle = parse_u32(id_text, id) ? handle_by_id(id) : nullptr;
    if (handle == nullptr) {
        ctx_error(context, "invalid handle\n");
        return;
    }
    if (next_token(cursor, offset_text, sizeof(offset_text)) &&
        !parse_u32(offset_text, offset)) {
        ctx_error(context, "invalid offset\n");
        return;
    }
    if (next_token(cursor, length_text, sizeof(length_text)) &&
        !parse_u32(length_text, length)) {
        ctx_error(context, "invalid length\n");
        return;
    }
    if (length == 0) {
        length = handle->size > offset ? handle->size - offset : 0;
    }
    dump_bytes(context, handle->data, handle->size, offset, length);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_dump_memory(JobContext& context, const char* argument)
{
    command_read_memory(context, argument);
}

// ---------------------------------------------------------------------------
// Tasks
// ---------------------------------------------------------------------------

void task_entry(void* argument)
{
    const int slot = static_cast<int>(reinterpret_cast<uptr>(argument));
    if (slot < 0 || slot >= static_cast<int>(MAX_TASKS)) {
        return;
    }
    TaskRecord& task = g_tasks[slot];
    Capture& capture = g_captures[TERMINAL_COUNT + static_cast<u32>(slot)];
    capture_reset(capture);

    JobContext context{};
    context.terminal = -1;
    context.capture_index = static_cast<int>(TERMINAL_COUNT) + slot;
    context.term = nullptr;
    context.cwd = task.cwd;
    context.locked_cwd = &task.locked_cwd;
    context.severity = Severity::Info;

    thread::set_sink(capture_sink, &capture);
    char line[LINE_CAPACITY];
    copy_text(line, sizeof(line), task.command);
    execute_line(context, line);
    thread::set_sink(nullptr, nullptr);
    capture_flush(capture);

    task.state = 3;
    g_info_severity = severity_max(g_info_severity, context.severity);
    g_dirty = true;
}

TaskRecord* task_by_id(u32 id)
{
    for (u32 index = 0; index < MAX_TASKS; ++index) {
        if (g_tasks[index].used &&
            g_tasks[index].id == static_cast<int>(id)) {
            return &g_tasks[index];
        }
    }
    return nullptr;
}

void command_create_task(JobContext& context, const char* argument)
{
    char command[LINE_CAPACITY];
    trim_argument(argument, command, sizeof(command));
    if (command[0] == '\0') {
        ctx_error(context, "usage: CreateTask <command>\n");
        return;
    }
    i32 slot = -1;
    for (u32 index = 0; index < MAX_TASKS; ++index) {
        if (!g_tasks[index].used) {
            slot = static_cast<i32>(index);
            break;
        }
    }
    if (slot < 0) {
        ctx_error(context, "no free task slot\n");
        return;
    }
    TaskRecord& task = g_tasks[slot];
    task = TaskRecord{};
    task.used = true;
    task.id = g_next_task_id++;
    task.state = 1;
    task.thread_id = -1;
    copy_text(task.command, sizeof(task.command), command);
    copy_text(task.cwd, sizeof(task.cwd), context.cwd);
    const char* cursor = command;
    char name[24];
    if (!next_token(cursor, name, sizeof(name))) {
        copy_text(name, sizeof(name), "task");
    }
    copy_text(task.name, sizeof(task.name), name);

    char header[LINE_CAPACITY + 32];
    usize position = 0;
    header[0] = '\0';
    append_text(header, sizeof(header), position, "[task ");
    append_number(header, sizeof(header), position,
                  static_cast<u64>(task.id), 10);
    append_text(header, sizeof(header), position, "] ");
    append_text(header, sizeof(header), position, command);
    push_log_line(header, 0x0E);

    const int thread_id = thread::spawn("task", task_entry,
                                        reinterpret_cast<void*>(
                                            static_cast<uptr>(slot)),
                                        WORKER_STACK);
    if (thread_id < 0) {
        task.used = false;
        ctx_error(context, "cannot spawn task\n");
        return;
    }
    task.thread_id = thread_id;
    ctx_print(context, "created task %d (thread %d)\n", task.id, thread_id);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_destroy_task(JobContext& context, const char* argument)
{
    char token[16];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    TaskRecord* task = parse_u32(token, id) ? task_by_id(id) : nullptr;
    if (task == nullptr) {
        ctx_error(context, "usage: DestroyTask <id>\n");
        return;
    }
    if (task->thread_id >= 0) {
        (void)thread::terminate(task->thread_id);
    }
    ctx_print(context, "destroyed task %u\n", id);
    *task = TaskRecord{};
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_stop_task(JobContext& context, const char* argument)
{
    char token[16];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    TaskRecord* task = parse_u32(token, id) ? task_by_id(id) : nullptr;
    if (task == nullptr || task->thread_id < 0) {
        ctx_error(context, "usage: StopTask <id>\n");
        return;
    }
    if (!thread::set_suspended(task->thread_id, true)) {
        ctx_error(context, "task is not running\n");
        return;
    }
    task->state = 2;
    ctx_print(context, "task %u stopped\n", id);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_continue_task(JobContext& context, const char* argument)
{
    char token[16];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    TaskRecord* task = parse_u32(token, id) ? task_by_id(id) : nullptr;
    if (task == nullptr || task->thread_id < 0) {
        ctx_error(context, "usage: ContinueTask <id>\n");
        return;
    }
    if (!thread::set_suspended(task->thread_id, false)) {
        ctx_error(context, "task is not running\n");
        return;
    }
    task->state = 1;
    ctx_print(context, "task %u continued\n", id);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_list_tasks(JobContext& context, const char*)
{
    static const char* states[] = {"free", "running", "stopped", "done"};
    bool any = false;
    for (u32 index = 0; index < MAX_TASKS; ++index) {
        const TaskRecord& task = g_tasks[index];
        if (!task.used) {
            continue;
        }
        any = true;
        const char* state = task.state <= 3 ? states[task.state] : "?";
        ctx_print(context, "task %d  thread %d  %s  %s\n", task.id,
                  task.thread_id, state, task.command);
    }
    if (!any) {
        ctx_print(context, "(no tasks)\n");
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

// ---------------------------------------------------------------------------
// Network
// ---------------------------------------------------------------------------

void ping_report(void* raw, u32 sequence, u32 rtt_ms, bool reply)
{
    auto* context = static_cast<JobContext*>(raw);
    if (context == nullptr) {
        return;
    }
    if (reply) {
        ctx_print(*context, "reply from peer: seq=%u time=%u ms\n", sequence,
                  rtt_ms);
    } else {
        ctx_print(*context, "request timeout for seq=%u\n", sequence);
    }
}

void print_ping_stats(JobContext& context, const net::PingStats& stats)
{
    const u32 loss =
        stats.sent == 0 ? 0 : ((stats.sent - stats.received) * 100) / stats.sent;
    const u32 average =
        stats.received == 0 ? 0 : stats.total_ms / stats.received;
    ctx_print(context,
              "%u packets transmitted, %u received, %u%% packet loss\n",
              stats.sent, stats.received, loss);
    if (stats.received != 0) {
        ctx_print(context, "rtt min/avg/max = %u/%u/%u ms\n", stats.min_ms,
                  average, stats.max_ms);
    }
}

void command_ping(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char address_text[64];
    char count_text[16];
    if (!next_token(cursor, address_text, sizeof(address_text))) {
        ctx_error(context, "usage: Ping <ipv4> [count]\n");
        return;
    }
    u32 count = 4;
    if (next_token(cursor, count_text, sizeof(count_text)) &&
        (!parse_u32(count_text, count) || count == 0 || count > 100)) {
        ctx_error(context, "invalid count\n");
        return;
    }
    u32 address = 0;
    if (!net::parse_ipv4(address_text, address)) {
        ctx_error(context, "invalid IPv4 address: %s\n", address_text);
        return;
    }
    ctx_note(context, "PING %s (%u packets)\n", address_text, count);
    net::PingStats stats{};
    const bool any = net::ping_ipv4(address, count, 1000, ping_report,
                                    &context, stats);
    print_ping_stats(context, stats);
    if (!any) {
        if (stats.sent == 0) {
            ctx_error(context, "no route (ARP unresolved or no device)\n");
        } else {
            ctx_warn(context, "all packets were lost\n");
        }
    } else {
        context.severity = severity_max(context.severity, Severity::Info);
    }
}

void command_ping_ipv6(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char address_text[80];
    char count_text[16];
    if (!next_token(cursor, address_text, sizeof(address_text))) {
        ctx_error(context, "usage: PingIPv6 <address> [count]\n");
        return;
    }
    u32 count = 4;
    if (next_token(cursor, count_text, sizeof(count_text)) &&
        (!parse_u32(count_text, count) || count == 0 || count > 100)) {
        ctx_error(context, "invalid count\n");
        return;
    }
    u8 address[16];
    if (!net::parse_ipv6(address_text, address)) {
        ctx_error(context, "invalid IPv6 address: %s\n", address_text);
        return;
    }
    ctx_note(context, "PING6 %s (%u packets)\n", address_text, count);
    net::PingStats stats{};
    const bool any = net::ping_ipv6(address, count, 1000, ping_report,
                                    &context, stats);
    print_ping_stats(context, stats);
    if (!any) {
        if (stats.sent == 0) {
            ctx_error(context, "no route (neighbor unresolved or no device)\n");
        } else {
            ctx_warn(context, "all packets were lost\n");
        }
    } else {
        context.severity = severity_max(context.severity, Severity::Info);
    }
}

void command_ip(JobContext& context, const char* argument)
{
    char trimmed[LINE_CAPACITY];
    trim_argument(argument, trimmed, sizeof(trimmed));
    if (trimmed[0] != '\0') {
        const char* cursor = trimmed;
        char word[32];
        next_token(cursor, word, sizeof(word));
        if (equals_ci(word, "Set")) {
            char address_text[64];
            char gateway_text[64];
            if (!next_token(cursor, address_text, sizeof(address_text))) {
                ctx_error(context, "usage: IP Set <addr>[/prefix] [gateway]\n");
                return;
            }
            u32 address = 0;
            u32 prefix = 24;
            char* slash = nullptr;
            for (char* scan = address_text; *scan != '\0'; ++scan) {
                if (*scan == '/') {
                    slash = scan;
                    break;
                }
            }
            if (slash != nullptr) {
                *slash = '\0';
                u32 parsed = 0;
                if (!parse_u32(slash + 1, parsed) || parsed > 32) {
                    ctx_error(context, "invalid prefix\n");
                    return;
                }
                prefix = parsed;
            }
            if (!net::parse_ipv4(address_text, address)) {
                ctx_error(context, "invalid IPv4 address\n");
                return;
            }
            u32 gateway = net::gateway_ipv4();
            if (next_token(cursor, gateway_text, sizeof(gateway_text)) &&
                !net::parse_ipv4(gateway_text, gateway)) {
                ctx_error(context, "invalid gateway\n");
                return;
            }
            const u32 mask =
                prefix == 0 ? 0 : 0xFFFFFFFFU << (32 - prefix);
            (void)net::set_ipv4(address, mask, gateway);
        } else {
            ctx_error(context, "usage: IP [Set <addr>[/prefix] [gateway]]\n");
            return;
        }
    }

    char text[64];
    ctx_print(context, "lo      up  127.0.0.1/8  ::1/128\n");
    if (net::has_network_device()) {
        net::format_ipv4(net::local_ipv4(), text, sizeof(text));
        char mask_text[64];
        net::format_ipv4(net::netmask_ipv4(), mask_text, sizeof(mask_text));
        char gateway_text[64];
        if (net::gateway_ipv4() != 0) {
            net::format_ipv4(net::gateway_ipv4(), gateway_text,
                             sizeof(gateway_text));
        } else {
            copy_text(gateway_text, sizeof(gateway_text), "none");
        }
        const u8* mac = net::local_mac();
        ctx_print(context, "%s up  mac %02x:%02x:%02x:%02x:%02x:%02x  "
                           "%s mask %s gw %s\n",
                  net::device_name(), mac[0], mac[1], mac[2], mac[3], mac[4],
                  mac[5], text, mask_text, gateway_text);
        u8 ipv6[16];
        if (net::local_ipv6(ipv6)) {
            char ipv6_text[64];
            net::format_ipv6(ipv6, ipv6_text, sizeof(ipv6_text));
            ctx_print(context, "        ipv6 %s/64\n", ipv6_text);
        }
    } else {
        ctx_print(context, "ne0     down (no network device)\n");
    }
    const net::Statistics stats = net::statistics();
    ctx_print(context,
              "rx %llu frames / %llu bytes, tx %llu frames / %llu bytes\n",
              static_cast<unsigned long long>(stats.rx_frames),
              static_cast<unsigned long long>(stats.rx_bytes),
              static_cast<unsigned long long>(stats.tx_frames),
              static_cast<unsigned long long>(stats.tx_bytes));
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_create_connect(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char address_text[64];
    char port_text[16];
    if (!next_token(cursor, address_text, sizeof(address_text)) ||
        !next_token(cursor, port_text, sizeof(port_text))) {
        ctx_error(context, "usage: CreateConnect <ipv4> <port>\n");
        return;
    }
    u32 address = 0;
    u32 port = 0;
    if (!net::parse_ipv4(address_text, address) ||
        !parse_u32(port_text, port) || port == 0 || port > 65535) {
        ctx_error(context, "invalid address or port\n");
        return;
    }
    const int id = net::create_connection(address, static_cast<u16>(port));
    if (id == 0) {
        ctx_error(context, "no free connection slots\n");
        return;
    }
    net::ConnectionInfo info{};
    if (net::connection_info(id, info)) {
        char text[64];
        net::format_ipv4(info.remote_ip, text, sizeof(text));
        ctx_print(context, "connection %d -> %s:%u (udp, local %u)\n", id,
                  text, info.remote_port, info.local_port);
    } else {
        ctx_print(context, "connection %d created\n", id);
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_destroy_connect(JobContext& context, const char* argument)
{
    char token[16];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    if (!parse_u32(token, id) || !net::destroy_connection(static_cast<int>(id))) {
        ctx_error(context, "usage: DestroyConnect <id>\n");
        return;
    }
    ctx_print(context, "connection %u destroyed\n", id);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_list_connects(JobContext& context, const char* argument)
{
    char token[16];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    if (token[0] != '\0') {
        net::ConnectionInfo info{};
        if (!parse_u32(token, id) || !net::connection_info(static_cast<int>(id),
                                                          info)) {
            ctx_error(context, "no such connection\n");
            return;
        }
        char text[64];
        net::format_ipv4(info.remote_ip, text, sizeof(text));
        ctx_print(context,
                  "connection %d -> %s:%u local %u sent %u recv %u drop %u\n",
                  info.id, text, info.remote_port, info.local_port, info.sent,
                  info.received, info.dropped);
        context.severity = severity_max(context.severity, Severity::Info);
        return;
    }
    bool any = false;
    for (u32 index = 0; index < net::MAX_CONNECTIONS; ++index) {
        net::ConnectionInfo info{};
        if (!net::connection_at(index, info)) {
            continue;
        }
        any = true;
        char text[64];
        net::format_ipv4(info.remote_ip, text, sizeof(text));
        ctx_print(context,
                  "connection %d -> %s:%u local %u sent %u recv %u drop %u\n",
                  info.id, text, info.remote_port, info.local_port, info.sent,
                  info.received, info.dropped);
    }
    if (!any) {
        ctx_print(context, "(no connections)\n");
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_send_connect(JobContext& context, const char* argument)
{
    const char* cursor = argument;
    char id_text[16];
    if (!next_token(cursor, id_text, sizeof(id_text))) {
        ctx_error(context, "usage: SendConnect <id> <text>\n");
        return;
    }
    u32 id = 0;
    if (!parse_u32(id_text, id)) {
        ctx_error(context, "invalid connection id\n");
        return;
    }
    char text[512];
    trim_argument(cursor, text, sizeof(text));
    const usize length = strlen(text);
    if (!net::send_connection(static_cast<int>(id), text, length)) {
        ctx_error(context, "send failed\n");
        return;
    }
    ctx_print(context, "sent %llu bytes on connection %u\n",
              static_cast<unsigned long long>(length), id);
    context.severity = severity_max(context.severity, Severity::Info);
}

void command_recv_connect(JobContext& context, const char* argument)
{
    char token[16];
    u32 id = 0;
    trim_argument(argument, token, sizeof(token));
    if (!parse_u32(token, id)) {
        ctx_error(context, "usage: RecvConnect <id>\n");
        return;
    }
    u8 buffer[256];
    u32 total = 0;
    for (u32 index = 0; index < 4; ++index) {
        const usize got = net::receive_connection(static_cast<int>(id), buffer,
                                                  sizeof(buffer) - 1);
        if (got == 0) {
            break;
        }
        buffer[got] = '\0';
        ctx_print(context, "datagram %u (%llu bytes): %s\n", total + 1,
                  static_cast<unsigned long long>(got),
                  reinterpret_cast<const char*>(buffer));
        ++total;
    }
    if (total == 0) {
        ctx_print(context, "(no datagrams)\n");
    }
    context.severity = severity_max(context.severity, Severity::Info);
}

// ---------------------------------------------------------------------------
// System commands
// ---------------------------------------------------------------------------

void command_shutdown(JobContext& context, const char*)
{
    ctx_print(context, "Powering off...\n");
    cpu_shutdown();
}

void command_reboot(JobContext& context, const char*)
{
    ctx_print(context, "Resetting machine...\n");
    cpu_reboot();
}

void command_halt(JobContext& context, const char*)
{
    ctx_print(context, "System halted.\n");
    cpu_cli();
    cpu_halt_forever();
}

void command_reload_kernel(JobContext& context, const char* argument)
{
    char path[PATH_CAPACITY];
    char requested[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    const char* source = nullptr;
    if (requested[0] != '\0') {
        if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
            !volume_ready(context, path)) {
            return;
        }
        source = path;
    }

    g_reload_state = ReloadState::Pending;
    g_dirty = true;
    ctx_note(context, "reload: staging kernel image\n");
    thread::yield();

    if (g_boot_info == nullptr) {
        g_reload_state = ReloadState::None;
        ctx_error(context, "reload: no boot information\n");
        return;
    }
    g_reload_state = ReloadState::Refreshing;
    g_dirty = true;
    ctx_note(context, "reload: refreshing kernel data\n");
    thread::yield();
    ctx_note(context, "reload: entering new kernel\n");
    thread::yield();

    if (!reload::kernel_image(*g_boot_info, source)) {
        g_reload_state = ReloadState::None;
        ctx_error(context,
                  "reload failed; supply a CuKernel image with "
                  "ReloadKernel <path>\n");
        return;
    }
    g_reload_state = ReloadState::None;
}

void command_echo(JobContext& context, const char* argument)
{
    char text[LINE_CAPACITY];
    trim_argument(argument, text, sizeof(text));
    ctx_print(context, "%s\n", text);
    context.severity = severity_max(context.severity, Severity::Info);
}

// ---------------------------------------------------------------------------
// Settings, CuSh scripts, and external CuCm commands
// ---------------------------------------------------------------------------

constexpr usize MAX_SCRIPT_BYTES = 64 * 1024;
constexpr usize MAX_SCRIPT_LINE = 512;
constexpr u32 MAX_SCRIPT_DEPTH = 8;
constexpr u32 MAX_ENV_VARS = 32;
constexpr usize ENV_NAME = 32;
constexpr usize ENV_VALUE = 128;
constexpr const char* SETTINGS_PATH = "/disk1/system/settings.cfg";
constexpr const char* SETTINGS_FALLBACK = "/disk1/settings.cfg";
constexpr const char* COMMAND_PATH = "/disk1/system/commands";

struct EnvVar {
    bool used;
    char name[ENV_NAME];
    char value[ENV_VALUE];
};

EnvVar g_env[MAX_ENV_VARS];

void env_reset()
{
    for (u32 index = 0; index < MAX_ENV_VARS; ++index) {
        g_env[index].used = false;
    }
}

EnvVar* env_find(const char* name)
{
    for (u32 index = 0; index < MAX_ENV_VARS; ++index) {
        if (g_env[index].used && strcmp(g_env[index].name, name) == 0) {
            return &g_env[index];
        }
    }
    return nullptr;
}

void env_set(const char* name, const char* value)
{
    if (name == nullptr || name[0] == '\0' || strlen(name) >= ENV_NAME) {
        return;
    }
    EnvVar* entry = env_find(name);
    if (entry == nullptr) {
        for (u32 index = 0; index < MAX_ENV_VARS; ++index) {
            if (!g_env[index].used) {
                entry = &g_env[index];
                entry->used = true;
                copy_text(entry->name, ENV_NAME, name);
                break;
            }
        }
    }
    if (entry != nullptr) {
        copy_text(entry->value, ENV_VALUE, value != nullptr ? value : "");
    }
}

void env_unset(const char* name)
{
    EnvVar* entry = env_find(name);
    if (entry != nullptr) {
        entry->used = false;
    }
}

bool read_text_file(const char* path, char* buffer, usize capacity, usize& size)
{
    size = 0;
    if (path == nullptr || buffer == nullptr || capacity < 2) {
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        return false;
    }
    const usize length = file.size();
    if (length + 1 > capacity) {
        file.close();
        return false;
    }
    const isize read = file.read(buffer, length);
    file.close();
    if (read != static_cast<isize>(length)) {
        return false;
    }
    buffer[length] = '\0';
    size = length;
    return true;
}

const char* env_builtin(JobContext& context, const char* name, char* scratch,
                        usize capacity)
{
    if (strcmp(name, "CWD") == 0) {
        return context.cwd;
    }
    if (strcmp(name, "ARCH") == 0) {
#if defined(__x86_64__)
        return "x86_64";
#else
        return "aarch64";
#endif
    }
    if (strcmp(name, "SYS") == 0) {
        return "cu";
    }
    if (strcmp(name, "OS_VERSION") == 0) {
        return CUKERNEL_VERSION_STRING;
    }
    if (strcmp(name, "USER") == 0) {
        char text[4096];
        usize size = 0;
        if (read_text_file(SETTINGS_PATH, text, sizeof(text), size) ||
            read_text_file(SETTINGS_FALLBACK, text, sizeof(text), size)) {
            const char* cursor = text;
            while (*cursor != '\0') {
                const char* end = cursor;
                while (*end != '\0' && *end != '\n' && *end != '\r') {
                    ++end;
                }
                if (end - cursor > 4 && strncmp(cursor, "User=", 5) == 0) {
                    usize length = static_cast<usize>(end - cursor - 5);
                    if (length + 1 > capacity) {
                        length = capacity - 1;
                    }
                    memcpy(scratch, cursor + 5, length);
                    scratch[length] = '\0';
                    return scratch;
                }
                while (*end == '\r' || *end == '\n') {
                    ++end;
                }
                cursor = end;
            }
        }
        return "admin";
    }
    return nullptr;
}

const char* env_lookup(JobContext& context, const char* name, char* scratch,
                       usize capacity)
{
    EnvVar* entry = env_find(name);
    if (entry != nullptr) {
        return entry->value;
    }
    return env_builtin(context, name, scratch, capacity);
}

bool setting_lookup(const char* key, char* output, usize capacity, bool& found)
{
    found = false;
    if (output != nullptr && capacity != 0) {
        output[0] = '\0';
    }
    char text[4096];
    usize size = 0;
    if (!read_text_file(SETTINGS_PATH, text, sizeof(text), size) &&
        !read_text_file(SETTINGS_FALLBACK, text, sizeof(text), size)) {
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
            if (output != nullptr) {
                memcpy(output, cursor + key_length + 1, value_length);
                output[value_length] = '\0';
            }
            found = true;
            return true;
        }
        while (*end == '\r' || *end == '\n') {
            ++end;
        }
        cursor = end;
    }
    return true;
}

bool setting_bool(const char* key, bool fallback)
{
    char value[32];
    bool found = false;
    if (!setting_lookup(key, value, sizeof(value), found) || !found) {
        return fallback;
    }
    return equals_ci(value, "true") || equals_ci(value, "1") ||
           equals_ci(value, "yes") || equals_ci(value, "on");
}

bool expand_variables(JobContext& context, const char* input, char* output,
                      usize capacity)
{
    usize position = 0;
    const char* cursor = input;
    while (*cursor != '\0') {
        if (*cursor != '$') {
            if (position + 1 >= capacity) {
                return false;
            }
            output[position++] = *cursor++;
            continue;
        }
        ++cursor;
        if (*cursor == '$') {
            if (position + 1 >= capacity) {
                return false;
            }
            output[position++] = '$';
            ++cursor;
            continue;
        }
        char name[ENV_NAME];
        usize name_length = 0;
        if (*cursor == '{') {
            ++cursor;
            while (*cursor != '\0' && *cursor != '}') {
                if (name_length + 1 < sizeof(name)) {
                    name[name_length++] = *cursor;
                }
                ++cursor;
            }
            if (*cursor == '}') {
                ++cursor;
            }
        } else {
            while ((*cursor >= 'A' && *cursor <= 'Z') ||
                   (*cursor >= 'a' && *cursor <= 'z') ||
                   (*cursor >= '0' && *cursor <= '9') || *cursor == '_') {
                if (name_length + 1 < sizeof(name)) {
                    name[name_length++] = *cursor;
                }
                ++cursor;
            }
        }
        name[name_length] = '\0';
        if (name_length == 0) {
            if (position + 1 >= capacity) {
                return false;
            }
            output[position++] = '$';
            continue;
        }
        char scratch[ENV_VALUE];
        const char* value = env_lookup(context, name, scratch, sizeof(scratch));
        if (value != nullptr) {
            const usize length = strlen(value);
            if (position + length + 1 > capacity) {
                return false;
            }
            memcpy(output + position, value, length);
            position += length;
        }
    }
    output[position] = '\0';
    return true;
}

bool file_is_script(const char* path)
{
    fs::Entry entry;
    return fs::lookup(path, entry) && !entry.directory;
}

bool run_script(JobContext& context, const char* path, u32 depth);

void run_autorum(JobContext& context, const char* directory, u32 depth)
{
    if (depth >= MAX_SCRIPT_DEPTH || !setting_bool("AutoRun", true)) {
        return;
    }
    char path[PATH_CAPACITY];
    usize position = 0;
    path[0] = '\0';
    append_text(path, sizeof(path), position, directory);
    append_text(path, sizeof(path), position, "/AutoRun.cush");
    if (!file_is_script(path)) {
        return;
    }
    (void)run_script(context, path, depth + 1);
}

bool execute_command(JobContext& context, char* line);

struct CommandScan {
    JobContext* context;
    const char* directory;
    bool any;
};

bool command_scan_entry(const fs::Entry& entry, void* raw)
{
    auto* scan = static_cast<CommandScan*>(raw);
    const char* name = entry.name;
    const usize length = strlen(name);
    if (entry.directory || length <= 5 ||
        !equals_ci(name + length - 5, ".cucm")) {
        return true;
    }
    char command[64];
    usize copy = length - 5;
    if (copy + 1 > sizeof(command)) {
        copy = sizeof(command) - 1;
    }
    memcpy(command, name, copy);
    command[copy] = '\0';
    canonicalize_command_name(command);
    ctx_print(*scan->context, "  %-20s %s\n", command, scan->directory);
    scan->any = true;
    return true;
}

void list_external_commands(JobContext& context, const char* directory)
{
    CommandScan scan{&context, directory, false};
    (void)fs::list(directory, command_scan_entry, &scan);
}

constexpr u32 MAX_APPLICATIONS = 16;

char g_application_names[MAX_APPLICATIONS][64];
u32 g_application_count = 0;

struct AppCollect {
    u32 count;
};

bool app_collect_entry(const fs::Entry& entry, void* raw)
{
    if (!entry.directory || entry.name[0] == '.') {
        return true;
    }
    auto* collect = static_cast<AppCollect*>(raw);
    if (collect->count >= MAX_APPLICATIONS) {
        return false;
    }
    copy_text(g_application_names[collect->count], 64, entry.name);
    ++collect->count;
    return true;
}

u32 collect_applications()
{
    g_application_count = 0;
    AppCollect collect{0};
    (void)fs::list("/disk1/software/application", app_collect_entry,
                      &collect);
    g_application_count = collect.count;
    return g_application_count;
}

struct ProgScan {
    const char* name;
    const char* directory;
    char* output;
    usize capacity;
    bool found;
};

bool prog_scan_entry(const fs::Entry& entry, void* raw)
{
    if (entry.directory) {
        return true;
    }
    auto* scan = static_cast<ProgScan*>(raw);
    const char* base = entry.name;
    const char* dot = nullptr;
    for (const char* cursor = base; *cursor != 0; ++cursor) {
        if (*cursor == '.') {
            dot = cursor;
        }
    }
    if (dot == nullptr) {
        return true;
    }
    const usize name_length = static_cast<usize>(dot - base);
    if (name_length != strlen(scan->name)) {
        return true;
    }
    char base_name[96];
    if (name_length + 1 > sizeof(base_name)) {
        return true;
    }
    memcpy(base_name, base, name_length);
    base_name[name_length] = 0;
    if (!equals_ci(base_name, scan->name)) {
        return true;
    }
    if (!equals_ci(dot, ".cuex") && !equals_ci(dot, ".poex") &&
        !equals_ci(dot, ".cucm")) {
        return true;
    }
    usize position = 0;
    scan->output[0] = 0;
    append_text(scan->output, scan->capacity, position, scan->directory);
    append_text(scan->output, scan->capacity, position, "/");
    append_text(scan->output, scan->capacity, position, entry.name);
    scan->found = true;
    return true;
}

void list_application_commands(JobContext& context)
{
    const u32 count = collect_applications();
    for (u32 index = 0; index < count; ++index) {
        char path[PATH_CAPACITY];
        usize position = 0;
        path[0] = 0;
        append_text(path, sizeof(path), position,
                    "/disk1/software/application");
        append_text(path, sizeof(path), position, "/");
        append_text(path, sizeof(path), position, g_application_names[index]);
        append_text(path, sizeof(path), position, "/prog");
        CommandScan commands{&context, "application", false};
        (void)fs::list(path, command_scan_entry, &commands);
    }
}

struct CucmScan {
    const char* directory;
    const char* file_name;
    char* output;
    usize capacity;
    bool found;
};

bool cucm_scan_entry(const fs::Entry& entry, void* raw)
{
    if (entry.directory) {
        return true;
    }
    auto* scan = static_cast<CucmScan*>(raw);
    if (!equals_ci(entry.name, scan->file_name)) {
        return true;
    }
    usize position = 0;
    scan->output[0] = '\0';
    append_text(scan->output, scan->capacity, position, scan->directory);
    append_text(scan->output, scan->capacity, position, "/");
    append_text(scan->output, scan->capacity, position, entry.name);
    scan->found = true;
    return false;
}

bool find_command_file(const char* directory, const char* name, char* output,
                       usize capacity)
{
    char candidate[PATH_CAPACITY];
    usize position = 0;
    candidate[0] = '\0';
    append_text(candidate, sizeof(candidate), position, directory);
    append_text(candidate, sizeof(candidate), position, "/");
    append_text(candidate, sizeof(candidate), position, name);
    append_text(candidate, sizeof(candidate), position, ".cucm");
    fs::Entry entry;
    if (fs::lookup(candidate, entry) && !entry.directory) {
        copy_text(output, capacity, candidate);
        return true;
    }
    char file_name[96];
    position = 0;
    file_name[0] = '\0';
    append_text(file_name, sizeof(file_name), position, name);
    append_text(file_name, sizeof(file_name), position, ".cucm");
    CucmScan scan{directory, file_name, output, capacity, false};
    (void)fs::list(directory, cucm_scan_entry, &scan);
    return scan.found;
}

bool find_external_path(JobContext& context, const char* name, char* output,
                        usize capacity)
{
    if (find_command_file(context.cwd, name, output, capacity)) {
        return true;
    }
    if (find_command_file(COMMAND_PATH, name, output, capacity)) {
        return true;
    }
    const u32 count = collect_applications();
    for (u32 index = 0; index < count; ++index) {
        char directory[PATH_CAPACITY];
        usize position = 0;
        directory[0] = 0;
        append_text(directory, sizeof(directory), position,
                    "/disk1/software/application");
        append_text(directory, sizeof(directory), position, "/");
        append_text(directory, sizeof(directory), position,
                    g_application_names[index]);
        append_text(directory, sizeof(directory), position, "/prog");
        ProgScan scan{name, directory, output, capacity, false};
        (void)fs::list(directory, prog_scan_entry, &scan);
        if (scan.found) {
            return true;
        }
    }
    return false;
}

bool run_cucm(JobContext& context, const char* path, const char* name,
              const char* argument)
{
    File file(File::DiskFile, path);
    if (!file.open()) {
        ctx_error(context, "cannot open command: %s\n", path);
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > cuformat::MAX_IMAGE_BYTES) {
        file.close();
        ctx_error(context, "invalid CuCm size: %s\n", path);
        return false;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        file.close();
        ctx_error(context, "out of memory for CuCm\n");
        return false;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(blob);
        ctx_error(context, "short read from CuCm\n");
        return false;
    }

    char member_base[64];
    usize base_length = 0;
    const char* base = path;
    for (const char* scan = path; *scan != '\0'; ++scan) {
        if (*scan == '/') {
            base = scan + 1;
        }
    }
    while (base[base_length] != '\0' && base[base_length] != '.' &&
           base_length + 1 < sizeof(member_base)) {
        member_base[base_length] = base[base_length];
        ++base_length;
    }
    member_base[base_length] = '\0';
    if (base_length == 0) {
        copy_text(member_base, sizeof(member_base), name);
    }

    char member[96];
    usize position = 0;
    member[0] = '\0';
#if defined(__x86_64__)
    append_text(member, sizeof(member), position, "x86_64/");
#else
    append_text(member, sizeof(member), position, "aarch64/");
#endif
    append_text(member, sizeof(member), position, member_base);
    append_text(member, sizeof(member), position, ".bin");

    u8* payload = static_cast<u8*>(heap::allocate(size));
    if (payload == nullptr) {
        heap::deallocate(blob);
        ctx_error(context, "out of memory for CuCm payload\n");
        return false;
    }
    usize written = 0;
    const bool extracted = cuformat::extract_member(
        blob, size, member, payload, size, written);
    heap::deallocate(blob);
    if (!extracted || written == 0) {
        heap::deallocate(payload);
        ctx_error(context, "CuCm has no %s member: %s\n", member,
                  cuformat::last_error());
        return false;
    }

    char storage[31][128];
    const char* argv[32];
    u32 argc = 0;
    argv[argc++] = name;
    char token[128];
    const char* cursor = argument != nullptr ? argument : "";
    while (argc < 32 && next_token(cursor, token, sizeof(token))) {
        usize length = strlen(token);
        if (length + 1 > sizeof(storage[argc - 1])) {
            heap::deallocate(payload);
            ctx_error(context, "command argument is too long\n");
            return false;
        }
        memcpy(storage[argc - 1], token, length + 1);
        argv[argc] = storage[argc - 1];
        ++argc;
    }

    FsGuard guard(context);
    user::RunResult result{};
    const bool ok = user::run_image_argv(payload, written, argv, argc,
                                         result) &&
                    !result.faulted;
    heap::deallocate(payload);
    if (!ok) {
        ctx_error(context, "command failed: %s\n", name);
    }
    context.severity = severity_max(context.severity, Severity::Info);
    return ok;
}

bool run_external(JobContext& context, const char* command,
                  const char* argument)
{
    char name[64];
    copy_text(name, sizeof(name), command);
    usize name_length = strlen(name);
    if (name_length > 5 && equals_ci(name + name_length - 5, ".cucm")) {
        name_length -= 5;
        name[name_length] = '\0';
    }
    canonicalize_command_name(name);
    char path[PATH_CAPACITY];
    bool found = false;
    {
        FsGuard guard(context);
        found = find_external_path(context, name, path, sizeof(path));
    }
    if (!found) {
        return false;
    }
    const usize path_length = strlen(path);
    if (path_length > 5 && equals_ci(path + path_length - 5, ".cucm")) {
        return run_cucm(context, path, name, argument);
    }

    char storage[31][128];
    const char* argv[32];
    u32 argc = 0;
    argv[argc++] = path;
    char token[128];
    const char* cursor = argument != nullptr ? argument : "";
    while (argc < 32 && next_token(cursor, token, sizeof(token))) {
        usize token_length = strlen(token);
        if (token_length + 1 > sizeof(storage[argc - 1])) {
            ctx_error(context, "argument is too long\n");
            return false;
        }
        memcpy(storage[argc - 1], token, token_length + 1);
        argv[argc] = storage[argc - 1];
        ++argc;
    }
    FsGuard guard(context);
    return user::run(path, argv, argc);
}

bool script_condition(JobContext& context, const char* cursor, bool& result,
                      const char*& rest)
{
    char token[64];
    result = false;
    if (!next_token(cursor, token, sizeof(token))) {
        return false;
    }
    bool negate = false;
    if (equals_ci(token, "Not")) {
        negate = true;
        if (!next_token(cursor, token, sizeof(token))) {
            return false;
        }
    }
    if (equals_ci(token, "Exist")) {
        char target[PATH_CAPACITY];
        if (!next_token(cursor, target, sizeof(target))) {
            return false;
        }
        char expression[PATH_CAPACITY];
        char path[PATH_CAPACITY];
        if (!build_path_expression(target, expression, sizeof(expression)) ||
            !resolve_path(context.cwd, expression, path, sizeof(path))) {
            return false;
        }
        fs::Entry entry;
        result = fs::lookup(path, entry);
    } else if (equals_ci(token, "Equal") || equals_ci(token, "NotEqual")) {
        const bool invert = equals_ci(token, "NotEqual");
        char left[128];
        char right[128];
        if (!next_token(cursor, left, sizeof(left)) ||
            !next_token(cursor, right, sizeof(right))) {
            return false;
        }
        result = strcmp(left, right) == 0;
        if (invert) {
            result = !result;
        }
    } else {
        return false;
    }
    if (negate) {
        result = !result;
    }
    skip_spaces(cursor);
    rest = cursor;
    return true;
}

bool script_statement(JobContext& context, char* line, u32 depth,
                      int& exit_code, bool& exited)
{
    char expanded[MAX_SCRIPT_LINE * 2];
    if (!expand_variables(context, line, expanded, sizeof(expanded))) {
        ctx_error(context, "script: line is too long\n");
        return false;
    }
    const char* cursor = expanded;
    skip_spaces(cursor);
    if (*cursor == '\0' || *cursor == '#') {
        return true;
    }
    if (*cursor == ':') {
        return true;
    }

    char word[64];
    const char* scan = cursor;
    usize length = 0;
    while (*scan != '\0' && *scan != ' ' && *scan != '\t') {
        if (length + 1 < sizeof(word)) {
            word[length++] = *scan;
        }
        ++scan;
    }
    word[length] = '\0';
    skip_spaces(scan);

    if (equals_ci(word, "Set")) {
        char name[ENV_NAME];
        if (!next_token(scan, name, sizeof(name))) {
            ctx_error(context, "set: missing name\n");
            return false;
        }
        char value[ENV_VALUE];
        trim_argument(scan, value, sizeof(value));
        env_set(name, value);
        return true;
    }
    if (equals_ci(word, "Unset")) {
        char name[ENV_NAME];
        if (next_token(scan, name, sizeof(name))) {
            env_unset(name);
        }
        return true;
    }
    if (equals_ci(word, "Echo")) {
        char text[ENV_VALUE * 2];
        trim_argument(scan, text, sizeof(text));
        ctx_print(context, "%s\n", text);
        return true;
    }
    if (equals_ci(word, "Exit")) {
        char code_text[32];
        trim_argument(scan, code_text, sizeof(code_text));
        u32 code = 0;
        if (code_text[0] != '\0' && parse_u32(code_text, code)) {
            exit_code = static_cast<int>(code);
        } else {
            exit_code = 0;
        }
        exited = true;
        return true;
    }
    if (equals_ci(word, "Call") || equals_ci(word, "Source")) {
        char target[PATH_CAPACITY];
        if (!next_token(scan, target, sizeof(target))) {
            ctx_error(context, "call: missing script path\n");
            return false;
        }
        if (depth + 1 >= MAX_SCRIPT_DEPTH) {
            ctx_error(context, "call: nesting limit reached\n");
            return false;
        }
        char expression[PATH_CAPACITY];
        char path[PATH_CAPACITY];
        if (!build_path_expression(target, expression, sizeof(expression)) ||
            !resolve_path(context.cwd, expression, path, sizeof(path))) {
            ctx_error(context, "call: invalid path\n");
            return false;
        }
        const int status = run_script(context, path, depth + 1) ? 0 : 1;
        exit_code = status;
        return status == 0;
    }
    if (equals_ci(word, "If")) {
        bool condition = false;
        const char* rest = nullptr;
        if (!script_condition(context, scan, condition, rest)) {
            ctx_error(context, "script: malformed if statement\n");
            return false;
        }
        if (!condition) {
            return true;
        }
        char rest_copy[MAX_SCRIPT_LINE];
        copy_text(rest_copy, sizeof(rest_copy), rest);
        return script_statement(context, rest_copy, depth, exit_code, exited);
    }
    if (equals_ci(word, "Cd") || equals_ci(word, "ChangeWorkDirectory")) {
        command_change_directory(context, scan);
        return true;
    }
    if (equals_ci(word, "Run")) {
        command_run(context, scan);
        return true;
    }

    char statement[MAX_SCRIPT_LINE];
    copy_text(statement, sizeof(statement), expanded);
    if (!execute_command(context, statement)) {
        exit_code = 1;
        return false;
    }
    return true;
}

bool run_script(JobContext& context, const char* path, u32 depth)
{
    if (depth >= MAX_SCRIPT_DEPTH) {
        ctx_error(context, "cush: nesting limit reached\n");
        return false;
    }
    File file(File::DiskFile, path);
    if (!file.open()) {
        ctx_error(context, "cush: cannot open %s\n", path);
        return false;
    }
    const usize size = file.size();
    if (size == 0 || size > MAX_SCRIPT_BYTES) {
        file.close();
        ctx_error(context, "cush: invalid script size\n");
        return false;
    }
    char* text = static_cast<char*>(heap::allocate(size + 1));
    if (text == nullptr) {
        file.close();
        ctx_error(context, "cush: out of memory\n");
        return false;
    }
    const isize read = file.read(text, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(text);
        ctx_error(context, "cush: short read\n");
        return false;
    }
    text[size] = '\0';

    char line[MAX_SCRIPT_LINE];
    usize position = 0;
    int exit_code = 0;
    bool exited = false;
    for (usize index = 0; index <= size && !exited; ++index) {
        const char value = index < size ? text[index] : '\n';
        if (value == '\n' || value == '\r') {
            line[position] = '\0';
            if (position != 0) {
                if (!script_statement(context, line, depth, exit_code,
                                      exited)) {
                    exit_code = exit_code != 0 ? exit_code : 2;
                    break;
                }
            }
            position = 0;
            if (value == '\r' && index + 1 < size && text[index + 1] == '\n') {
                ++index;
            }
        } else if (position + 1 < sizeof(line)) {
            line[position++] = value;
        } else {
            ctx_error(context, "cush: line exceeds %u bytes\n",
                      static_cast<unsigned>(sizeof(line)));
            heap::deallocate(text);
            return false;
        }
    }
    heap::deallocate(text);

    if (exit_code == 0) {
        context.severity = severity_max(context.severity, Severity::Info);
    } else {
        context.severity = severity_max(context.severity, Severity::Error);
    }
    return exit_code == 0;
}

void command_cush(JobContext& context, const char* argument)
{
    char requested[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    trim_argument(argument, requested, sizeof(requested));
    if (requested[0] == '\0') {
        ctx_error(context, "usage: CuSh <path.cush>\n");
        return;
    }
    if (!resolve_argument_path(context.cwd, argument, path, sizeof(path)) ||
        !volume_ready(context, path)) {
        return;
    }
    (void)run_script(context, path, 0);
}

void command_autostart(JobContext& context, const char*)
{
    if (!setting_bool("AutoRun", true)) {
        return;
    }
    const char* startup = "/disk1/AutoRun.cush";
    if (file_is_script(startup)) {
        (void)run_script(context, startup, 0);
    } else {
        run_autorum(context, context.cwd, 0);
    }
}

// ---------------------------------------------------------------------------
// CuPackage (cup): CuPk install/list/remove
// ---------------------------------------------------------------------------

constexpr const char* APPLICATION_ROOT = "/disk1/software/application";
constexpr const char* PACKAGE_SOURCE = "/disk1/packages";
constexpr usize MAX_PACKAGE_BYTES = 8 * 1024 * 1024;
constexpr u32 MAX_INSTALL_DEPTH = 16;

bool ensure_directory(const char* path)
{
    fs::Entry entry;
    if (fs::lookup(path, entry)) {
        return entry.directory;
    }
    char parent[PATH_CAPACITY];
    copy_text(parent, sizeof(parent), path);
    char* slash = nullptr;
    for (char* cursor = parent; *cursor != '\0'; ++cursor) {
        if (*cursor == '/') {
            slash = cursor;
        }
    }
    if (slash == nullptr || slash == parent) {
        return false;
    }
    *slash = '\0';
    if (!ensure_directory(parent)) {
        return false;
    }
    return fs::make_directory(path);
}

bool package_text(const u8* blob, usize size, const char* member, char* output,
                  usize capacity)
{
    if (capacity == 0) {
        return false;
    }
    output[0] = '\0';
    usize written = 0;
    u8 buffer[512];
    if (!cuformat::extract_member(blob, size, member, buffer,
                                  sizeof(buffer) - 1, written)) {
        return false;
    }
    if (written >= capacity) {
        written = capacity - 1;
    }
    memcpy(output, buffer, written);
    output[written] = '\0';
    return true;
}

bool valid_package_name(const char* name)
{
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    for (const char* cursor = name; *cursor != '\0'; ++cursor) {
        const char c = *cursor;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                        c == '.';
        if (!ok) {
            return false;
        }
    }
    return true;
}

int version_compare(const char* left, const char* right)
{
    for (u32 part = 0; part < 3; ++part) {
        u32 a = 0;
        u32 b = 0;
        while (*left >= '0' && *left <= '9') {
            a = a * 10 + static_cast<u32>(*left - '0');
            ++left;
        }
        while (*right >= '0' && *right <= '9') {
            b = b * 10 + static_cast<u32>(*right - '0');
            ++right;
        }
        if (a != b) {
            return a < b ? -1 : 1;
        }
        if (*left == '.') {
            ++left;
        }
        if (*right == '.') {
            ++right;
        }
    }
    return 0;
}

bool dependency_satisfied(JobContext& context, const char* line)
{
    char name[64];
    usize length = 0;
    const char* cursor = line;
    while (*cursor == ' ' || *cursor == '\t') {
        ++cursor;
    }
    while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' &&
           length + 1 < sizeof(name)) {
        name[length++] = *cursor++;
    }
    name[length] = '\0';
    if (length == 0) {
        return true;
    }
    char relation[4] = ">=";
    while (*cursor == ' ' || *cursor == '\t') {
        ++cursor;
    }
    if (*cursor == '>' || *cursor == '<' || *cursor == '=') {
        relation[0] = *cursor++;
        relation[1] = '\0';
        if (*cursor == '=') {
            relation[1] = '=';
            relation[2] = '\0';
            ++cursor;
        }
        while (*cursor == ' ' || *cursor == '\t') {
            ++cursor;
        }
    }
    char required[32];
    copy_text(required, sizeof(required), cursor);

    char version_path[PATH_CAPACITY];
    usize position = 0;
    version_path[0] = '\0';
    append_text(version_path, sizeof(version_path), position, APPLICATION_ROOT);
    append_text(version_path, sizeof(version_path), position, "/");
    append_text(version_path, sizeof(version_path), position, name);
    append_text(version_path, sizeof(version_path), position, "/version");
    char installed[32];
    if (!read_text_file(version_path, installed, sizeof(installed), position)) {
        ctx_error(context, "Cup: missing dependency %s %s\n", name, required);
        return false;
    }
    const int compare = version_compare(installed, required);
    bool ok = true;
    if (strcmp(relation, ">=") == 0) {
        ok = compare >= 0;
    } else if (strcmp(relation, ">") == 0) {
        ok = compare > 0;
    } else if (strcmp(relation, "<=") == 0) {
        ok = compare <= 0;
    } else if (strcmp(relation, "<") == 0) {
        ok = compare < 0;
    } else {
        ok = compare == 0;
    }
    if (!ok) {
        ctx_error(context, "Cup: %s %s is installed but %s is required\n",
                  name, installed, required);
    }
    return ok;
}

struct CupInstall {
    JobContext* context;
    const u8* blob;
    usize size;
    const char* root;
    u32 files;
    bool failed;
};

bool cup_member(const char* path, u64 size, void* raw)
{
    auto* install = static_cast<CupInstall*>(raw);
    const bool wanted = strncmp(path, "prog/", 5) == 0 ||
                        strncmp(path, "auto/", 5) == 0 ||
                        strncmp(path, "icon/", 5) == 0;
    if (!wanted) {
        return true;
    }
    if (size == 0 || size > MAX_PACKAGE_BYTES) {
        ctx_error(*install->context, "Cup: invalid member size for %s\n", path);
        install->failed = true;
        return false;
    }
    char destination[PATH_CAPACITY];
    usize position = 0;
    destination[0] = '\0';
    append_text(destination, sizeof(destination), position, install->root);
    append_text(destination, sizeof(destination), position, "/");
    append_text(destination, sizeof(destination), position, path);
    char parent[PATH_CAPACITY];
    copy_text(parent, sizeof(parent), destination);
    char* slash = nullptr;
    for (char* cursor = parent; *cursor != '\0'; ++cursor) {
        if (*cursor == '/') {
            slash = cursor;
        }
    }
    if (slash == nullptr) {
        ctx_error(*install->context, "Cup: invalid destination %s\n",
                  destination);
        install->failed = true;
        return false;
    }
    *slash = 0;
    if (!ensure_directory(parent)) {
        ctx_error(*install->context, "Cup: cannot create %s\n", parent);
        install->failed = true;
        return false;
    }
    u8* buffer = static_cast<u8*>(heap::allocate(static_cast<usize>(size)));
    if (buffer == nullptr) {
        ctx_error(*install->context, "Cup: out of memory for %s\n", path);
        install->failed = true;
        return false;
    }
    usize written = 0;
    const bool ok = cuformat::extract_member(install->blob, install->size,
                                             path, buffer,
                                             static_cast<usize>(size), written);
    if (!ok || written != size) {
        ctx_error(*install->context, "Cup: extract %s: %s\n", path,
                  cuformat::last_error());
        heap::deallocate(buffer);
        install->failed = true;
        return false;
    }
    fs::Entry existing;
    if (!fs::create_file(destination)) {
        if (!fs::lookup(destination, existing) || existing.directory) {
            ctx_error(*install->context, "Cup: cannot create %s\n", destination);
            heap::deallocate(buffer);
            install->failed = true;
            return false;
        }
    }
    File file(File::DiskFile, destination);
    if (!file.open()) {
        ctx_error(*install->context, "Cup: cannot open %s\n", destination);
        heap::deallocate(buffer);
        install->failed = true;
        return false;
    }
    if (!file.truncate(0)) {
        ctx_error(*install->context, "Cup: cannot truncate %s\n", destination);
        file.close();
        heap::deallocate(buffer);
        install->failed = true;
        return false;
    }
    usize offset = 0;
    while (offset < written) {
        usize chunk = written - offset;
        if (chunk > 4096) {
            chunk = 4096;
        }
        const isize result = file.write(buffer + offset, chunk);
        if (result <= 0) {
            ctx_error(*install->context, "Cup: short write %s at %llu\n",
                      destination,
                      static_cast<unsigned long long>(offset));
            file.close();
            heap::deallocate(buffer);
            install->failed = true;
            return false;
        }
        offset += static_cast<usize>(result);
    }
    file.close();
    heap::deallocate(buffer);
    ++install->files;
    return true;
}

bool install_package(JobContext& context, const u8* blob, usize size,
                     u32 depth);

bool install_dependencies(JobContext& context, const char* text, u32 depth)
{
    const char* cursor = text;
    char line[128];
    while (*cursor != '\0') {
        const char* end = cursor;
        while (*end != '\0' && *end != '\n' && *end != '\r') {
            ++end;
        }
        usize length = static_cast<usize>(end - cursor);
        if (length >= sizeof(line)) {
            length = sizeof(line) - 1;
        }
        memcpy(line, cursor, length);
        line[length] = '\0';
        if (length != 0 && !dependency_satisfied(context, line)) {
            char name[64];
            usize count = 0;
            const char* scan = line;
            while (*scan == ' ' || *scan == '\t') {
                ++scan;
            }
            while (*scan != '\0' && *scan != ' ' && *scan != '\t' &&
                   count + 1 < sizeof(name)) {
                name[count++] = *scan++;
            }
            name[count] = '\0';
            char path[PATH_CAPACITY];
            usize position = 0;
            path[0] = '\0';
            append_text(path, sizeof(path), position, PACKAGE_SOURCE);
            append_text(path, sizeof(path), position, "/");
            append_text(path, sizeof(path), position, name);
            append_text(path, sizeof(path), position, ".cupk");
            File file(File::DiskFile, path);
            if (!file.open()) {
                ctx_error(context, "Cup: dependency %s is not installed and %s "
                          "is missing\n", name, path);
                return false;
            }
            const usize package_size = file.size();
            if (package_size == 0 || package_size > MAX_PACKAGE_BYTES) {
                file.close();
                return false;
            }
            u8* dependency = static_cast<u8*>(heap::allocate(package_size));
            if (dependency == nullptr) {
                file.close();
                return false;
            }
            const isize read = file.read(dependency, package_size);
            file.close();
            if (read != static_cast<isize>(package_size)) {
                heap::deallocate(dependency);
                return false;
            }
            const bool ok = install_package(context, dependency, package_size,
                                            depth + 1);
            heap::deallocate(dependency);
            if (!ok) {
                return false;
            }
        }
        while (*end == '\r' || *end == '\n') {
            ++end;
        }
        cursor = end;
    }
    return true;
}

bool install_package(JobContext& context, const u8* blob, usize size,
                     u32 depth)
{
    if (depth >= MAX_INSTALL_DEPTH) {
        ctx_error(context, "Cup: dependency depth limit reached\n");
        return false;
    }
    char belonging[64];
    char arch[32];
    char version[32];
    char rely[512];
    if (!package_text(blob, size, "belonging", belonging, sizeof(belonging)) ||
        !package_text(blob, size, "arch", arch, sizeof(arch)) ||
        !package_text(blob, size, "version", version, sizeof(version))) {
        ctx_error(context, "Cup: package metadata is incomplete\n");
        return false;
    }
    if (!package_text(blob, size, "rely", rely, sizeof(rely))) {
        rely[0] = '\0';
    }
    if (!valid_package_name(belonging)) {
        ctx_error(context, "Cup: invalid package name\n");
        return false;
    }
#if defined(__x86_64__)
    const char* native_arch = "x86_64";
#else
    const char* native_arch = "aarch64";
#endif
    if (strcmp(arch, "all") != 0 && strcmp(arch, native_arch) != 0) {
        ctx_error(context, "Cup: package is for %s, this machine is %s\n",
                  arch, native_arch);
        return false;
    }
    if (!install_dependencies(context, rely, depth)) {
        return false;
    }
    char root[PATH_CAPACITY];
    usize position = 0;
    root[0] = '\0';
    append_text(root, sizeof(root), position, APPLICATION_ROOT);
    append_text(root, sizeof(root), position, "/");
    append_text(root, sizeof(root), position, belonging);
    if (!ensure_directory(root)) {
        ctx_error(context, "Cup: cannot create %s\n", root);
        return false;
    }
    char directory[PATH_CAPACITY];

    copy_text(directory, sizeof(directory), root);
    position = strlen(directory);
    append_text(directory, sizeof(directory), position, "/prog");
    (void)ensure_directory(directory);
    copy_text(directory, sizeof(directory), root);
    position = strlen(directory);
    append_text(directory, sizeof(directory), position, "/auto");
    (void)ensure_directory(directory);
    copy_text(directory, sizeof(directory), root);
    position = strlen(directory);
    append_text(directory, sizeof(directory), position, "/icon");
    (void)ensure_directory(directory);

    CupInstall install{&context, blob, size, root, 0, false};
    if (!cuformat::visit_members(blob, size, cup_member, &install) ||
        install.failed) {
        ctx_error(context, "Cup: package extraction failed: %s\n",
                  cuformat::last_error());
        return false;
    }
    if (install.files == 0) {
        ctx_error(context, "Cup: package has no prog/auto/icon members\n");
        return false;
    }

    char path[PATH_CAPACITY];
    struct Metadata {
        const char* name;
        const char* value;
    };
    const Metadata metadata[] = {
        {"version", version},
        {"belonging", belonging},
        {"arch", arch},
        {"rely", rely},
    };
    for (u32 index = 0; index < sizeof(metadata) / sizeof(metadata[0]);
         ++index) {
        copy_text(path, sizeof(path), root);
        position = strlen(path);
        append_text(path, sizeof(path), position, "/");
        append_text(path, sizeof(path), position, metadata[index].name);
        if (!fileio::write(path, metadata[index].value,
                           strlen(metadata[index].value),
                           fileio::WRITE_TRUNCATE)) {
            ctx_error(context, "Cup: cannot write %s\n", path);
            return false;
        }
    }
    copy_text(path, sizeof(path), root);
    position = strlen(path);
    append_text(path, sizeof(path), position, "/installed.cupk");
    (void)fileio::write(path, blob, size, fileio::WRITE_TRUNCATE);
    ctx_print(context, "Cup: installed %s %s (%u files) in %s\n", belonging,
              version, install.files, root);
    context.severity = severity_max(context.severity, Severity::Info);
    return true;
}

struct CupList {
    JobContext* context;
};

bool cup_list_entry(const fs::Entry& entry, void* raw)
{
    if (!entry.directory) {
        return true;
    }
    auto* list = static_cast<CupList*>(raw);
    char path[PATH_CAPACITY];
    usize position = 0;
    path[0] = '\0';
    append_text(path, sizeof(path), position, APPLICATION_ROOT);
    append_text(path, sizeof(path), position, "/");
    append_text(path, sizeof(path), position, entry.name);
    append_text(path, sizeof(path), position, "/version");
    char version[32];
    usize size = 0;
    if (!read_text_file(path, version, sizeof(version), size)) {
        copy_text(version, sizeof(version), "?");
    }
    ctx_print(*list->context, "  %-24s %s\n", entry.name, version);
    return true;
}

void command_cup(JobContext& context, const char* argument)
{
    char action[32];
    const char* cursor = argument;
    if (!next_token(cursor, action, sizeof(action))) {
        ctx_print(context,
                  "usage: Cup Install <file.cupk>\n"
                  "       Cup List\n"
                  "       Cup Info <name>\n"
                  "       Cup Remove <name>\n");
        return;
    }
    if (equals_ci(action, "Install")) {
        char path[PATH_CAPACITY];
        if (!resolve_argument_path(context.cwd, cursor, path, sizeof(path)) ||
            !volume_ready(context, path)) {
            return;
        }
        File file(File::DiskFile, path);
        if (!file.open()) {
            ctx_error(context, "Cup: cannot open %s\n", path);
            return;
        }
        const usize size = file.size();
        if (size == 0 || size > MAX_PACKAGE_BYTES) {
            file.close();
            ctx_error(context, "Cup: invalid package size\n");
            return;
        }
        u8* blob = static_cast<u8*>(heap::allocate(size));
        if (blob == nullptr) {
            file.close();
            ctx_error(context, "Cup: out of memory\n");
            return;
        }
        const isize read = file.read(blob, size);
        file.close();
        if (read != static_cast<isize>(size)) {
            heap::deallocate(blob);
            ctx_error(context, "Cup: short read\n");
            return;
        }
        (void)install_package(context, blob, size, 0);
        heap::deallocate(blob);
        return;
    }
    if (equals_ci(action, "List")) {
        ctx_print(context, "installed packages in %s:\n", APPLICATION_ROOT);
        CupList list{&context};
        (void)fs::list(APPLICATION_ROOT, cup_list_entry, &list);
        return;
    }
    if (equals_ci(action, "Info")) {
        char name[64];
        if (!next_token(cursor, name, sizeof(name)) ||
            !valid_package_name(name)) {
            ctx_error(context, "usage: Cup Info <name>\n");
            return;
        }
        for (u32 index = 0; index < 4; ++index) {
            const char* field = index == 0 ? "belonging" :
                                index == 1 ? "version" :
                                index == 2 ? "arch" : "rely";
            char path[PATH_CAPACITY];
            usize position = 0;
            path[0] = '\0';
            append_text(path, sizeof(path), position, APPLICATION_ROOT);
            append_text(path, sizeof(path), position, "/");
            append_text(path, sizeof(path), position, name);
            append_text(path, sizeof(path), position, "/");
            append_text(path, sizeof(path), position, field);
            char value[512];
            usize size = 0;
            if (read_text_file(path, value, sizeof(value), size)) {
                ctx_print(context, "%s: %s\n", field, value);
            }
        }
        return;
    }
    if (equals_ci(action, "Remove")) {
        char name[64];
        if (!next_token(cursor, name, sizeof(name)) ||
            !valid_package_name(name)) {
            ctx_error(context, "usage: Cup Remove <name>\n");
            return;
        }
        char path[PATH_CAPACITY];
        usize position = 0;
        path[0] = '\0';
        append_text(path, sizeof(path), position, APPLICATION_ROOT);
        append_text(path, sizeof(path), position, "/");
        append_text(path, sizeof(path), position, name);
        fs::Entry entry;
        if (!fs::lookup(path, entry) || !entry.directory) {
            ctx_error(context, "Cup: %s is not installed\n", name);
            return;
        }
        if (!fs::remove_directory(path)) {
            ctx_error(context, "Cup: cannot remove %s\n", path);
            return;
        }
        cache_drop(path, true);
        ctx_print(context, "Cup: removed %s\n", name);
        context.severity = severity_max(context.severity, Severity::Info);
        return;
    }
    ctx_error(context, "Cup: unknown action %s\n", action);
}

// ---------------------------------------------------------------------------
// Command dispatch
// ---------------------------------------------------------------------------


const CommandEntry* find_command(const char* name)
{
    for (usize index = 0; index < sizeof(COMMANDS) / sizeof(COMMANDS[0]);
         ++index) {
        const CommandEntry& entry = COMMANDS[index];
        if (equals_ci(name, entry.name) ||
            (entry.alias != nullptr && equals_ci(name, entry.alias))) {
            return &entry;
        }
    }
    return nullptr;
}

bool intrinsic_command(const char* name)
{
    return equals_ci(name, "Help") || equals_ci(name, "CuSh") ||
           equals_ci(name, "AutoStartup") ||
           equals_ci(name, "ChangeWorkDirectory") ||
           equals_ci(name, "Cd") || equals_ci(name, "Echo");
}

bool run_path_command(JobContext& context, const char* command,
                      const char* argument)
{
    bool has_slash = false;
    for (const char* scan = command; *scan != 0; ++scan) {
        if (*scan == '/') {
            has_slash = true;
            break;
        }
    }
    if (!has_slash) {
        const usize length = strlen(command);
        const bool executable =
            (length > 5 && equals_ci(command + length - 5, ".cuex")) ||
            (length > 5 && equals_ci(command + length - 5, ".poex"));
        if (!executable) {
            return false;
        }
    }
    char expression[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    if (!build_path_expression(command, expression, sizeof(expression)) ||
        !resolve_path(context.cwd, expression, path, sizeof(path))) {
        return false;
    }
    if (!volume_ready(context, path)) {
        return true;
    }
    fs::Entry entry;
    if (!fs::lookup(path, entry) || entry.directory) {
        return false;
    }
    (void)argument;
    FsGuard guard(context);
    return user::run(path);
}

bool execute_command(JobContext& context, char* line)
{
    const char* cursor = line;
    skip_spaces(cursor);
    if (*cursor == '\0') {
        return true;
    }
    char command[64];
    usize length = 0;
    while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
        if (length + 1 < sizeof(command)) {
            command[length++] = *cursor;
        }
        ++cursor;
    }
    command[length] = '\0';
    skip_spaces(cursor);
    const char* argument = cursor;

    const CommandEntry* entry = find_command(command);
    const bool legacy = setting_bool("LegacyBuiltins", true);
    if (entry != nullptr && (legacy || intrinsic_command(command))) {
        if (entry->filesystem) {
            FsGuard guard(context);
            entry->handler(context, argument);
        } else {
            entry->handler(context, argument);
        }
        return true;
    }
    if (run_external(context, command, argument)) {
        return true;
    }
    if (run_path_command(context, command, argument)) {
        return true;
    }
    if (entry != nullptr) {
        ctx_error(context, "%s is not installed; use cup to install its CuPk\n",
                  command);
        return false;
    }
    ctx_error(context, "unknown command: %s\n", command);
    return false;
}

void execute_line(JobContext& context, char* line)
{
    (void)execute_command(context, line);
}

// ---------------------------------------------------------------------------
// Terminal queues and workers
// ---------------------------------------------------------------------------

u32 queue_size(const Terminal& terminal)
{
    return (terminal.tail + JOB_CAPACITY - terminal.head) % JOB_CAPACITY;
}

bool enqueue_job(u32 terminal_index, const char* line)
{
    Terminal& terminal = g_terminals[terminal_index];
    const u32 next = (terminal.tail + 1) % JOB_CAPACITY;
    if (next == terminal.head) {
        return false;
    }
    Job& job = terminal.jobs[terminal.tail];
    copy_text(job.line, sizeof(job.line), line);
    job.sequence = g_next_sequence++;
    terminal.tail = next;
    return true;
}

bool dequeue_job(u32 terminal_index, Job& job)
{
    Terminal& terminal = g_terminals[terminal_index];
    if (terminal.head == terminal.tail) {
        return false;
    }
    job = terminal.jobs[terminal.head];
    terminal.head = (terminal.head + 1) % JOB_CAPACITY;
    return true;
}

void worker_entry(void* argument)
{
    const u32 index = static_cast<u32>(reinterpret_cast<uptr>(argument));
    Terminal& terminal = g_terminals[index];
    Capture& capture = g_captures[index];

    for (;;) {
        Job job;
        if (!dequeue_job(index, job)) {
            thread::yield();
            continue;
        }
        terminal.running = true;

        char header[LINE_CAPACITY + 24];
        usize position = 0;
        header[0] = '\0';
        append_text(header, sizeof(header), position, "[t");
        append_number(header, sizeof(header), position, index, 10);
        append_text(header, sizeof(header), position, "] ");
        append_text(header, sizeof(header), position, job.line);
        push_log_line(header, 0x0E);

        capture_reset(capture);
        JobContext context{};
        context.terminal = static_cast<int>(index);
        context.capture_index = static_cast<int>(index);
        context.term = &terminal;
        context.cwd = terminal.cwd;
        context.locked_cwd = &terminal.locked_cwd;
        context.severity = Severity::Info;

        thread::set_sink(capture_sink, &capture);
        execute_line(context, job.line);
        thread::set_sink(nullptr, nullptr);
        capture_flush(capture);

        terminal.running = false;
        ++terminal.completed;
        if (static_cast<u32>(context.severity) >=
            static_cast<u32>(Severity::Error)) {
            ++terminal.failed;
        }
        g_info_severity = context.severity;
        g_dirty = true;
    }
}

// ---------------------------------------------------------------------------
// TUI
// ---------------------------------------------------------------------------

console::Color severity_color(Severity severity)
{
    switch (severity) {
    case Severity::Info:
        return console::Color::LightGreen;
    case Severity::Warning:
        return console::Color::Yellow;
    case Severity::Error:
        return console::Color::Brown;
    case Severity::Crash:
        return console::Color::LightRed;
    default:
        return console::Color::DarkGray;
    }
}

console::Color reload_color(ReloadState state)
{
    switch (state) {
    case ReloadState::Pending:
        return console::Color::LightRed;
    case ReloadState::Refreshing:
        return console::Color::Yellow;
    default:
        return console::Color::LightGreen;
    }
}

void render_workdir()
{
    char line[MAX_LOG_WIDTH];
    for (u32 index = 0; index < g_log_width; ++index) {
        line[index] = ' ';
    }
    char display[PATH_CAPACITY];
    display_path(g_terminals[g_focus].cwd, display, sizeof(display));
    char content[MAX_LOG_WIDTH + 1];
    usize position = 0;
    content[0] = '\0';
    append_text(content, sizeof(content), position, "WorkDirectory: ");
    append_text(content, sizeof(content), position, display);
    char tag[24];
    usize tag_position = 0;
    tag[0] = '\0';
    append_text(tag, sizeof(tag), tag_position, "[t");
    append_number(tag, sizeof(tag), tag_position, g_focus, 10);
    append_char(tag, sizeof(tag), tag_position, ']');
    const usize content_length = strlen(content);
    for (usize index = 0; index < content_length && index < g_log_width;
         ++index) {
        line[index] = content[index];
    }
    const usize tag_length = strlen(tag);
    const usize tag_start = static_cast<usize>(g_log_width) - tag_length;
    for (usize index = 0; index < tag_length; ++index) {
        line[tag_start + index] = tag[index];
    }
    console::draw_text(ROW_WORKDIR, 0, line, g_log_width,
                       console::Color::LightCyan, console::Color::Black);
}

void render_separators()
{
    char line[MAX_LOG_WIDTH];
    for (u32 index = 0; index < g_log_width; ++index) {
        line[index] = '=';
    }
    console::draw_text(g_row_separator_top, 0, line, g_log_width,
                       console::Color::DarkGray, console::Color::Black);
    console::draw_text(g_row_separator_bottom, 0, line, g_log_width,
                       console::Color::DarkGray, console::Color::Black);
}

void render_input()
{
    char line[MAX_LOG_WIDTH];
    for (u32 index = 0; index < g_log_width; ++index) {
        line[index] = ' ';
    }
    line[0] = '>';
    line[1] = ' ';
    for (u32 index = 0; index < g_input_length &&
                         index + 2 < g_log_width;
         ++index) {
        line[index + 2] = g_input[index];
    }
    console::draw_text(g_row_input, 0, line, g_log_width,
                       console::Color::White, console::Color::Black);

    usize caret = 2 + static_cast<usize>(g_input_length);
    if (caret >= g_log_width) {
        caret = g_log_width - 1;
    }
    console::set_cursor(g_row_input, caret);
}

void render_status()
{
    char spaces[MAX_LOG_WIDTH];
    for (u32 index = 0; index < g_log_width; ++index) {
        spaces[index] = ' ';
    }
    console::draw_text(g_row_status, 0, spaces, g_log_width,
                       console::Color::LightGray, console::Color::Black);

    const console::Color info = severity_color(g_info_severity);
    console::draw_text(g_row_status, 0, "%", 1, info, console::Color::Black);

    char count[24];
    usize position = 0;
    count[0] = '\0';
    append_number(count, sizeof(count), position, g_info_count, 10);
    console::draw_text(g_row_status, 1, count, strlen(count),
                       console::Color::LightGray, console::Color::Black);

    char hint[40];
    usize hint_position = 0;
    hint[0] = '\0';
    append_text(hint, sizeof(hint), hint_position, "t");
    append_number(hint, sizeof(hint), hint_position, g_focus, 10);
    append_text(hint, sizeof(hint), hint_position, " q");
    append_number(hint, sizeof(hint), hint_position,
                  queue_size(g_terminals[g_focus]), 10);
    if (g_log_width > 40) {
        console::draw_text(g_row_status, 34, hint, strlen(hint),
                           console::Color::DarkGray, console::Color::Black);
    }

    const console::Color kernel = reload_color(g_reload_state);
    console::draw_text(g_row_status, g_log_width - 2, "#", 1, kernel,
                       console::Color::Black);
    char state = static_cast<char>('0' + static_cast<u32>(g_reload_state));
    console::draw_text(g_row_status, g_log_width - 1, &state, 1, kernel,
                       console::Color::Black);
}

void render_log()
{
    for (u32 row = 0; row < g_log_rows; ++row) {
        char buffer[MAX_LOG_WIDTH];
        u8 attribute = 0x07;
        bool has_line = false;
        const int line_number =
            static_cast<int>(g_log_count) - static_cast<int>(g_log_rows) +
            static_cast<int>(row);
        if (line_number >= 0) {
            const u32 index =
                (g_log_head + static_cast<u32>(line_number)) % LOG_LINES;
            const LogLine& line = g_log[index];
            for (u32 column = 0; column < g_log_width; ++column) {
                buffer[column] = column < line.length ? line.text[column] : ' ';
            }
            attribute = line.attribute;
            has_line = true;
        } else {
            for (u32 column = 0; column < g_log_width; ++column) {
                buffer[column] = ' ';
            }
        }
        if (!has_line) {
            attribute = 0x07;
        }
        const bool changed =
            !g_displayed_valid[row] ||
            memcmp(g_displayed[row], buffer, g_log_width) != 0 ||
            g_displayed_attribute[row] != attribute;
        if (!changed) {
            continue;
        }
        console::Color color = static_cast<console::Color>(attribute & 0x0F);
        if ((attribute & 0x0F) == 0) {
            color = console::Color::LightGray;
        }
        console::draw_text(ROW_LOG_TOP + row, 0, buffer, g_log_width, color,
                           console::Color::Black);
        memcpy(g_displayed[row], buffer, g_log_width);
        g_displayed_attribute[row] = attribute;
        g_displayed_valid[row] = true;
    }
}

// Fit the shell layout to the console backend. The log area absorbs the
// remaining rows between the work-directory line and the fixed bottom rows,
// so a tall GOP framebuffer shows more history instead of leaving it black.
void update_geometry()
{
    u32 columns = static_cast<u32>(console::columns());
    u32 rows = static_cast<u32>(console::rows());
    if (columns < MIN_COLUMNS) {
        columns = MIN_COLUMNS;
    }
    if (columns > MAX_LOG_WIDTH) {
        columns = MAX_LOG_WIDTH;
    }
    if (rows < MIN_ROWS) {
        rows = MIN_ROWS;
    }
    if (rows > MAX_LOG_ROWS + FIXED_ROWS) {
        rows = MAX_LOG_ROWS + FIXED_ROWS;
    }

    g_log_width = columns;
    g_log_rows = rows - FIXED_ROWS;
    g_row_separator_top = g_log_rows + 1;
    g_row_input = g_log_rows + 2;
    g_row_separator_bottom = g_log_rows + 3;
    g_row_status = g_log_rows + 4;
}

void render_all()
{
    console::clear();
    for (u32 row = 0; row < g_log_rows; ++row) {
        g_displayed_valid[row] = false;
    }
    render_separators();
    render_log();
    render_workdir();
    render_input();
    render_status();
    g_dirty = false;
}

void render_if_dirty()
{
    if (!g_dirty) {
        return;
    }
    render_log();
    render_workdir();
    render_status();
    g_dirty = false;
}

void add_history(const char* line)
{
    copy_text(g_history[g_history_next], LINE_CAPACITY, line);
    g_history_next = (g_history_next + 1) % HISTORY_LINES;
    if (g_history_count < HISTORY_LINES) {
        ++g_history_count;
    }
}

void wait_for_idle()
{
    const u64 frequency = timer::frequency();
    const u64 timeout =
        frequency == 0 ? 0 : (frequency * 30);
    const u64 deadline = timer::ticks() + timeout;
    for (;;) {
        bool idle = true;
        for (u32 index = 0; index < TERMINAL_COUNT; ++index) {
            if (g_terminals[index].running ||
                queue_size(g_terminals[index]) != 0) {
                idle = false;
                break;
            }
        }
        if (idle) {
            break;
        }
        if (timeout != 0 && timer::ticks() >= deadline) {
            main_log("[idle timeout]\n");
            g_info_severity = severity_max(g_info_severity, Severity::Error);
            return;
        }
        thread::yield();
        render_if_dirty();
    }
    main_log("[idle]\n");
    g_info_severity = severity_max(g_info_severity, Severity::Info);
}

void clear_log()
{
    g_log_head = 0;
    g_log_count = 0;
    g_info_count = 0;
    g_info_severity = Severity::None;
    for (u32 row = 0; row < g_log_rows; ++row) {
        g_displayed_valid[row] = false;
    }
    push_log_line("log cleared", 0x07);
    g_dirty = true;
}

void list_terminals()
{
    main_log("id  cwd                             queue run ok  fail thread\n");
    for (u32 index = 0; index < TERMINAL_COUNT; ++index) {
        const Terminal& terminal = g_terminals[index];
        char display[PATH_CAPACITY];
        display_path(terminal.cwd, display, sizeof(display));
        main_log("%u   %s  q%u run=%c ok=%u fail=%u thread=%d\n", index,
                 display, queue_size(terminal),
                 terminal.running ? 'y' : 'n', terminal.completed,
                 terminal.failed, terminal.thread_id);
    }
}

void handle_meta_command(const char* command, const char* argument)
{
    if (equals_ci(command, "Wait") || equals_ci(command, "Sync")) {
        wait_for_idle();
    } else if (equals_ci(command, "Clear")) {
        clear_log();
        render_all();
    } else if (equals_ci(command, "Terminals") ||
               equals_ci(command, "Ps")) {
        list_terminals();
    } else if (equals_ci(command, "Focus")) {
        char token[16];
        trim_argument(argument, token, sizeof(token));
        u32 index = 0;
        if (!parse_u32(token, index) || index >= TERMINAL_COUNT) {
            main_log("usage: Focus <0-9>\n");
            return;
        }
        g_focus = index;
        main_log("focus: terminal %u\n", index);
        g_dirty = true;
    } else if (equals_ci(command, "History")) {
        for (u32 index = 0; index < g_history_count; ++index) {
            const u32 position =
                (g_history_next + HISTORY_LINES - 1 - index) % HISTORY_LINES;
            main_log("%u  %s\n", g_history_count - index,
                     g_history[position]);
        }
    } else if (equals_ci(command, "Gui")) {
        if (g_boot_info == nullptr || !gui::available(*g_boot_info)) {
            main_log("GUI unavailable: firmware supplied no framebuffer\n");
        } else {
            const char* icon_pack = nullptr;
            fs::Entry entry;
            if (fs::lookup("/disk1/system/commands/cudesktop.cukm", entry)) {
                icon_pack = "/disk1/system/commands/cudesktop.cukm";
            } else if (fs::lookup("/disk1/cudesktop.cukm", entry)) {
                icon_pack = "/disk1/cudesktop.cukm";
            }
            gui::set_icon_pack(icon_pack);
            gui::run(*g_boot_info);
            gui::set_icon_pack(nullptr);
            console::clear();
            render_all();
            main_log("GUI closed, back to CuShell\n");
        }
        g_dirty = true;
    }
}

bool is_meta_command(const char* command)
{
    return equals_ci(command, "Wait") || equals_ci(command, "Sync") ||
           equals_ci(command, "Clear") || equals_ci(command, "Terminals") ||
           equals_ci(command, "Ps") || equals_ci(command, "Focus") ||
           equals_ci(command, "History") || equals_ci(command, "Gui");
}

u32 terminal_depth(u32 index)
{
    return queue_size(g_terminals[index]);
}

// CuShell dispatch rule:
//
//   shells[min(array<int, 10>{shells[0].depth, ..., shells[9].depth})]
//       .push(commands);   // push does not expand; 9 -> 0
//
// There are exactly TERMINAL_COUNT (10) shells.  `depth` is the number of
// queued commands.  Untargeted input goes to a minimum-depth shell; ties are
// broken in round-robin order starting after the previous dispatch, wrapping
// 9 -> 0.  The queue has a fixed capacity: a full shell rejects the push
// instead of growing, and no extra shell is created.
u32 choose_terminal()
{
    u32 minimum = terminal_depth(0);
    for (u32 index = 1; index < TERMINAL_COUNT; ++index) {
        const u32 depth = terminal_depth(index);
        if (depth < minimum) {
            minimum = depth;
        }
    }
    for (u32 offset = 0; offset < TERMINAL_COUNT; ++offset) {
        const u32 index = (g_round_robin + offset) % TERMINAL_COUNT;
        if (terminal_depth(index) == minimum) {
            g_round_robin = (index + 1) % TERMINAL_COUNT;
            return index;
        }
    }
    return 0;
}

void submit_line(char* line)
{
    while (*line == ' ' || *line == '\t') {
        ++line;
    }
    usize length = strlen(line);
    while (length != 0 && (line[length - 1] == ' ' || line[length - 1] == '\t')) {
        line[--length] = '\0';
    }
    if (length == 0) {
        return;
    }
    add_history(line);

    u32 target = g_focus;
    bool targeted = false;
    char* cursor = line;
    if (*cursor == '#') {
        ++cursor;
        u32 number = 0;
        u32 digits = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            number = number * 10 + static_cast<u32>(*cursor - '0');
            ++digits;
            ++cursor;
        }
        if (digits == 0 || number >= TERMINAL_COUNT) {
            main_log("invalid terminal selector (use #0-#9)\n");
            g_info_severity = severity_max(g_info_severity, Severity::Error);
            return;
        }
        target = number;
        targeted = true;
        g_focus = number;
        while (*cursor == ' ' || *cursor == '\t') {
            ++cursor;
        }
    }

    char command[64];
    usize command_length = 0;
    const char* scan = cursor;
    while (*scan != '\0' && *scan != ' ' && *scan != '\t') {
        if (command_length + 1 < sizeof(command)) {
            command[command_length++] = *scan;
        }
        ++scan;
    }
    command[command_length] = '\0';
    skip_spaces(scan);
    const char* argument = scan;

    if (is_meta_command(command)) {
        handle_meta_command(command, argument);
        g_dirty = true;
        return;
    }

    if (!targeted) {
        target = choose_terminal();
    }
    if (!enqueue_job(target, cursor)) {
        main_log("terminal %u queue is full\n", target);
        g_info_severity = severity_max(g_info_severity, Severity::Error);
        return;
    }
    g_dirty = true;
}

void initialize_terminals()
{
    for (u32 index = 0; index < TERMINAL_COUNT; ++index) {
        Terminal& terminal = g_terminals[index];
        terminal = Terminal{};
        copy_text(terminal.cwd, PATH_CAPACITY, "/disk1");
        terminal.locked_cwd = false;
        terminal.clip_type = 0;
        terminal.thread_id = -1;
    }
    for (u32 slot = 0; slot < MAX_TASKS; ++slot) {
        g_tasks[slot] = TaskRecord{};
    }
    for (u32 index = 0; index < MAX_MEMORY_HANDLES; ++index) {
        g_memory[index] = MemoryHandle{};
    }
}

} // namespace

void run(const BootInfo& boot_info)
{
    g_boot_info = &boot_info;
    update_geometry();
    initialize_terminals();
    g_info_severity = Severity::None;
    g_reload_state = ReloadState::None;
    g_info_count = 0;
    g_log_head = 0;
    g_log_count = 0;
    g_dirty = true;
    g_focus = 0;
    g_round_robin = 0;
    g_next_sequence = 1;
    g_next_task_id = 1;
    g_fs_owner = -1;
    g_input_length = 0;
    g_history_count = 0;
    g_history_next = 0;
    env_reset();

    for (u32 index = 0; index < TERMINAL_COUNT; ++index) {
        g_terminals[index].thread_id =
            thread::spawn("terminal", worker_entry,
                          reinterpret_cast<void*>(static_cast<uptr>(index)),
                          WORKER_STACK);
    }

    console::reset_color();
    render_all();
    push_log_line("CuShell ready: 10 terminal threads, type Help", 0x0B);
    push_log_line("#N targets a terminal; Wait drains the queues", 0x0B);
    (void)enqueue_job(0, "AutoStartup");
    g_dirty = true;
    render_if_dirty();

    bool ignore_line_feed = false;
    for (;;) {
        render_if_dirty();

        char value = 0;
        bool available = keyboard::poll(value);
        if (!available) {
            available = serial::poll(value);
        }

        if (!available) {
            net::poll();
            thread::yield();
            continue;
        }

        if (value == '\r' || value == '\n') {
            if (value == '\n' && ignore_line_feed) {
                ignore_line_feed = false;
                continue;
            }
            ignore_line_feed = (value == '\r');
            g_input[g_input_length] = '\0';
            submit_line(g_input);
            g_input_length = 0;
            g_input[0] = '\0';
            render_input();
            render_if_dirty();
            thread::yield();
            continue;
        }

        ignore_line_feed = false;
        if (value == '\b' || static_cast<u8>(value) == 0x7F) {
            if (g_input_length != 0) {
                --g_input_length;
                g_input[g_input_length] = '\0';
                render_input();
            }
            thread::yield();
            continue;
        }

        if (static_cast<u8>(value) == 0x0C) {
            clear_log();
            render_all();
            thread::yield();
            continue;
        }

        if (value >= 0x20 && value < 0x7F) {
            if (g_input_length + 1 < LINE_CAPACITY) {
                g_input[g_input_length++] = value;
                g_input[g_input_length] = '\0';
                render_input();
            }
        }
        thread::yield();
    }
}

} // namespace shell
} // namespace cu
