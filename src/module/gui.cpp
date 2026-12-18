#include "gui.hpp"
#include "gui_platform.hpp"
#include "framebuffer.hpp"
#include "keyboard.hpp"
#include "serial.hpp"
#include "timer.hpp"
#include "thread.hpp"
#include "types.hpp"
#include "cufont.hpp"
#include "cuformat.hpp"
#include "cuic.hpp"
#include "file.hpp"
#include "fs.hpp"
#include "heap.hpp"
#include "lib.hpp"
#include "net.hpp"

namespace cu {
namespace gui {

namespace {

constexpr usize WINDOW_COUNT = 4;
constexpr usize MAX_ICONS = 6;
constexpr usize ICON_RASTER = 32;
constexpr usize ICON_MEMBER_BYTES = cuic::RGBA_HEADER_SIZE +
                                    ICON_RASTER * ICON_RASTER * 4;
constexpr isize ICON_DRAW_SIZE = 48;
constexpr isize ICON_CELL_WIDTH = 88;
constexpr isize ICON_CELL_HEIGHT = 92;
constexpr isize TOP_BAR_HEIGHT = 30;
constexpr isize TASK_BAR_HEIGHT = 34;
constexpr isize TITLE_BAR_HEIGHT = 28;
constexpr isize LINE_HEIGHT = 18;
constexpr isize CONTENT_PAD = 10;
constexpr usize MAX_LINES = 8;
constexpr usize LINE_CAPACITY = 72;

constexpr usize CURSOR_WIDTH = 12;
constexpr usize CURSOR_HEIGHT = 19;

const char* const CURSOR_ROWS[CURSOR_HEIGHT] = {
    "X...........",
    "XX..........",
    "XWX.........",
    "XWWX........",
    "XWWWX.......",
    "XWWWWX......",
    "XWWWWWX.....",
    "XWWWWWWX....",
    "XWWWWWWWX...",
    "XWWWWWWWWX..",
    "XWWWWWWWWWX.",
    "XWWWWWWWWWWX",
    "XWWWWWWWWXXXX",
    "XWWWWX......",
    "XWWWX.......",
    "XWWX........",
    "XWX.........",
    "XX..........",
    "X...........",
};

enum App : u8 {
    APP_SYSTEM = 0,
    APP_FILES = 1,
    APP_NETWORK = 2,
    APP_CONTROLS = 3,
};

struct Theme {
    const char* name;
    u8 bg_top[3];
    u8 bg_bottom[3];
    u8 panel[3];
    u8 content[3];
    u8 bar[3];
    u8 button[3];
    u8 text[3];
    u8 muted[3];
    u8 border[3];
    u8 shadow[3];
    u8 accent[3];
    u8 tile[3];
    u8 tile_border[3];
};

const Theme THEMES[3] = {
    {"Midnight", {18, 32, 54}, {8, 16, 28}, {30, 40, 54}, {20, 28, 38},
     {12, 20, 32}, {26, 36, 50}, {224, 232, 244}, {142, 162, 184},
     {86, 108, 132}, {4, 8, 14}, {0, 180, 220}, {22, 32, 46}, {52, 72, 94}},
    {"Dawn", {246, 214, 188}, {226, 164, 140}, {252, 244, 236},
     {255, 250, 244}, {244, 230, 216}, {255, 250, 244}, {52, 44, 44},
     {128, 104, 96}, {200, 170, 150}, {80, 40, 24}, {224, 96, 64},
     {255, 236, 222}, {214, 170, 142}},
    {"Forest", {26, 62, 48}, {10, 30, 24}, {34, 72, 58}, {24, 52, 42},
     {14, 38, 30}, {36, 82, 64}, {226, 240, 230}, {150, 180, 164},
     {92, 132, 112}, {4, 16, 12}, {120, 206, 140}, {28, 60, 48},
     {62, 108, 88}},
};

struct Window {
    isize x;
    isize y;
    isize width;
    isize height;
    isize normal_x;
    isize normal_y;
    isize normal_width;
    isize normal_height;
    App app;
    const char* title;
    u32 accent;
    bool visible;
    bool maximized;
};

struct DesktopIcon {
    char label[24];
    u32 accent;
    u8 storage[ICON_MEMBER_BYTES];
    cuic::Icon image;
    bool loaded;
    App app;
};

Window g_windows[WINDOW_COUNT];
u32 g_order[WINDOW_COUNT];
DesktopIcon g_icons[MAX_ICONS];
u32 g_icon_count = 0;
char g_icon_pack[280];
char g_member_buffer[256 * 1024];

char g_line_storage[WINDOW_COUNT][MAX_LINES][LINE_CAPACITY];
const char* g_lines[WINDOW_COUNT][MAX_LINES];
usize g_line_count[WINDOW_COUNT];

u32 g_theme = 0;

cufont::FontData g_font_data;
const cufont::Font* g_font = nullptr;
cufont::FontKind g_font_kind = cufont::FontKind::CuFt;
bool g_font_file_loaded = false;
char g_font_summary[48];

isize g_screen_width = 0;
isize g_screen_height = 0;

i32 g_cursor_x = 0;
i32 g_cursor_y = 0;
bool g_cursor_visible = false;
bool g_pointer_live = false;
u32 g_cursor_saved[CURSOR_WIDTH * CURSOR_HEIGHT];

bool g_start_open = false;
bool g_exit_requested = false;
u64 g_started_ticks = 0;
u64 g_last_second = 0;

bool g_dragging = false;
u32 g_drag_window = 0;
isize g_drag_offset_x = 0;
isize g_drag_offset_y = 0;

char g_display_line[48];
char g_pointer_line[56];
char g_resolution_line[48];

const char* const APP_TITLES[WINDOW_COUNT] = {
    "System", "Files", "Network", "Controls",
};

const char* const APP_ICON_NAMES[WINDOW_COUNT] = {
    "System", "Files", "Network", "Controls",
};

const u8 APP_ACCENTS[WINDOW_COUNT][3] = {
    {0, 152, 206},
    {46, 168, 112},
    {126, 108, 206},
    {212, 122, 46},
};

bool equals_ci(const char* left, const char* right)
{
    while (*left != '\0' && *right != '\0') {
        char a = *left++;
        char b = *right++;
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return *left == '\0' && *right == '\0';
}

isize clamp_value(isize value, isize low, isize high)
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

u32 rgb(const u8 channels[3])
{
    return framebuffer::color(channels[0], channels[1], channels[2]);
}

const Theme& theme()
{
    return THEMES[g_theme];
}

u32 panel_color() { return rgb(theme().panel); }
u32 content_color() { return rgb(theme().content); }
u32 text_color() { return rgb(theme().text); }
u32 muted_color() { return rgb(theme().muted); }
u32 shadow_color() { return rgb(theme().shadow); }
u32 bar_color() { return rgb(theme().bar); }
u32 button_color() { return rgb(theme().button); }
u32 border_color() { return rgb(theme().border); }
u32 accent_color() { return rgb(theme().accent); }
u32 tile_color() { return rgb(theme().tile); }
u32 tile_border_color() { return rgb(theme().tile_border); }
u32 close_color() { return framebuffer::color(196, 66, 66); }
u32 cursor_outline() { return framebuffer::color(8, 10, 14); }
u32 cursor_fill() { return framebuffer::color(246, 248, 252); }

usize append_text(char* buffer, usize capacity, usize position,
                  const char* text)
{
    while (text != nullptr && *text != '\0' && position + 1 < capacity) {
        buffer[position++] = *text++;
    }
    buffer[position] = '\0';
    return position;
}

usize append_u64(char* buffer, usize capacity, usize position, u64 value)
{
    char digits[24];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0 && count < sizeof(digits));
    while (count != 0 && position + 1 < capacity) {
        buffer[position++] = digits[--count];
    }
    buffer[position] = '\0';
    return position;
}

usize append_uint(char* buffer, usize capacity, usize position, u32 value)
{
    return append_u64(buffer, capacity, position, value);
}

usize append_two_digits(char* buffer, usize capacity, usize position, u32 value)
{
    if (position + 2 >= capacity) {
        return position;
    }
    buffer[position++] = static_cast<char>('0' + (value / 10) % 10);
    buffer[position++] = static_cast<char>('0' + value % 10);
    buffer[position] = '\0';
    return position;
}

void line_clear(App app, usize row)
{
    if (row >= MAX_LINES) {
        return;
    }
    g_line_storage[app][row][0] = '\0';
}

void line_set(App app, usize row, const char* text)
{
    if (row >= MAX_LINES) {
        return;
    }
    const usize index = static_cast<usize>(app);
    usize position = 0;
    position = append_text(g_line_storage[index][row], LINE_CAPACITY, position,
                           text);
    (void)position;
}

usize line_append(App app, usize row, const char* text)
{
    if (row >= MAX_LINES) {
        return 0;
    }
    const usize index = static_cast<usize>(app);
    usize position = strlen(g_line_storage[index][row]);
    return append_text(g_line_storage[index][row], LINE_CAPACITY, position,
                       text);
}

void line_append_uint(App app, usize row, u32 value)
{
    if (row >= MAX_LINES) {
        return;
    }
    const usize index = static_cast<usize>(app);
    usize position = strlen(g_line_storage[index][row]);
    (void)append_uint(g_line_storage[index][row], LINE_CAPACITY, position,
                      value);
}

void line_append_u64(App app, usize row, u64 value)
{
    if (row >= MAX_LINES) {
        return;
    }
    const usize index = static_cast<usize>(app);
    usize position = strlen(g_line_storage[index][row]);
    (void)append_u64(g_line_storage[index][row], LINE_CAPACITY, position,
                     value);
}

void finish_lines(App app, usize count)
{
    const usize index = static_cast<usize>(app);
    if (count > MAX_LINES) {
        count = MAX_LINES;
    }
    g_line_count[index] = count;
    for (usize row = 0; row < MAX_LINES; ++row) {
        g_lines[index][row] = g_line_storage[index][row];
    }
}

const char* font_kind_name(cufont::FontKind kind)
{
    switch (kind) {
    case cufont::FontKind::CuFont:
        return "CuFo";
    case cufont::FontKind::CuFt:
        return "CuFt";
    case cufont::FontKind::TrueType:
        return "TTF";
    default:
        return "none";
    }
}

void build_font_summary()
{
    if (g_font == nullptr) {
        g_font_summary[0] = '\0';
        return;
    }
    usize position = 0;
    const char* family = g_font->family != nullptr ? g_font->family : "Font";
    usize limit = 20;
    while (family[position] != '\0' && position < limit &&
           position + 1 < sizeof(g_font_summary)) {
        g_font_summary[position] = family[position];
        ++position;
    }
    g_font_summary[position++] = ' ';
    if (g_font_kind == cufont::FontKind::TrueType) {
        position = append_uint(g_font_summary, sizeof(g_font_summary), position,
                               g_font->cell_height);
        if (position + 3 < sizeof(g_font_summary)) {
            g_font_summary[position++] = 'p';
            g_font_summary[position++] = 'x';
            g_font_summary[position] = '\0';
        }
    } else {
        position = append_uint(g_font_summary, sizeof(g_font_summary), position,
                               g_font->cell_width);
        if (position + 1 < sizeof(g_font_summary)) {
            g_font_summary[position++] = 'x';
        }
        position = append_uint(g_font_summary, sizeof(g_font_summary), position,
                               g_font->cell_height);
    }
    if (position >= sizeof(g_font_summary)) {
        position = sizeof(g_font_summary) - 1;
    }
    g_font_summary[position] = '\0';
}

void log_font(bool embedded)
{
    serial::write("GUI: font ");
    serial::write(g_font != nullptr && g_font->family != nullptr
                      ? g_font->family
                      : "unknown");
    serial::write(" ");
    serial::write(g_font != nullptr && g_font->style != nullptr
                      ? g_font->style
                      : "");
    serial::write(" ");
    char number[16];
    usize position = 0;
    if (g_font != nullptr) {
        position = append_uint(number, sizeof(number), position,
                               g_font->cell_width);
        number[position++] = 'x';
        position = append_uint(number, sizeof(number), position,
                               g_font->cell_height);
        number[position] = '\0';
    } else {
        number[0] = '?';
        number[1] = '\0';
    }
    serial::write(number);
    serial::write(" (");
    serial::write(embedded ? "embedded " : "");
    serial::write(font_kind_name(g_font_kind));
    serial::write(")\n");
}

void load_desktop_font()
{
    g_font = cufont::courier();
    g_font_kind = cufont::FontKind::CuFt;
    g_font_file_loaded = false;
    static const char* const CANDIDATES[] = {
        "/disk1/system/fonts/Courier.CuFt",
        "/disk1/system/fonts/desktop.ttf",
        "/disk1/system/fonts/Desktop.ttf",
        "/disk1/system/fonts/font.ttf",
        "/disk1/fonts/Courier.CuFt",
        "/disk1/fonts/desktop.ttf",
        "/disk1/Courier.CuFt",
        "/disk1/desktop.ttf",
        "/disk1/font.ttf",
    };
    for (usize index = 0; index < sizeof(CANDIDATES) / sizeof(CANDIDATES[0]);
         ++index) {
        cufont::FontData loaded;
        if (cufont::load_file(CANDIDATES[index], loaded, 16)) {
            g_font_data = loaded;
            if (g_font_data.kind == cufont::FontKind::TrueType) {
                g_font_data.font.family = g_font_data.family_storage;
                g_font_data.font.style = g_font_data.style_storage;
            }
            g_font = &g_font_data.font;
            g_font_kind = g_font_data.kind;
            g_font_file_loaded = true;
            serial::write("GUI: loaded ");
            serial::write(CANDIDATES[index]);
            serial::write("\n");
            break;
        }
    }
    build_font_summary();
    log_font(!g_font_file_loaded);
}

void set_icon_label(DesktopIcon& icon, const char* path)
{
    const char* name = path;
    for (const char* scan = path; *scan != '\0'; ++scan) {
        if (*scan == '/') {
            name = scan + 1;
        }
    }
    usize length = 0;
    while (name[length] != '\0' && name[length] != '.') {
        ++length;
    }
    if (length > sizeof(icon.label) - 1) {
        length = sizeof(icon.label) - 1;
    }
    for (usize index = 0; index < length; ++index) {
        char character = name[index];
        if (index == 0 && character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
        icon.label[index] = character;
    }
    icon.label[length] = '\0';
    if (length == 0) {
        const char fallback[] = "Icon";
        for (usize index = 0; index < sizeof(fallback); ++index) {
            icon.label[index] = fallback[index];
        }
    }
}

App app_for_label(const char* label)
{
    if (equals_ci(label, "FILES")) {
        return APP_FILES;
    }
    if (equals_ci(label, "NETWORK")) {
        return APP_NETWORK;
    }
    if (equals_ci(label, "CONTROLS")) {
        return APP_CONTROLS;
    }
    return APP_SYSTEM;
}

struct IconScan {
    const u8* blob;
    usize size;
};

bool icon_visitor(const char* path, u64 member_size, void* context)
{
    (void)member_size;
    auto* scan = static_cast<IconScan*>(context);
    const usize length = strlen(path);
    if (length <= 5 || length >= 64 ||
        !(path[0] == 'r' && path[1] == 'e' && path[2] == 's' &&
          path[3] == 'o' && path[4] == 'u' && path[5] == 'r') ||
        !(path[length - 5] == '.' && path[length - 4] == 'c' &&
          path[length - 3] == 'u' && path[length - 2] == 'i' &&
          path[length - 1] == 'c')) {
        return true;
    }
    if (g_icon_count >= MAX_ICONS) {
        return false;
    }
    usize extracted = 0;
    if (!cuformat::extract_member(scan->blob, scan->size, path,
                                  reinterpret_cast<u8*>(g_member_buffer),
                                  sizeof(g_member_buffer), extracted)) {
        serial::write("GUI: cannot extract ");
        serial::write(path);
        serial::write("\n");
        return true;
    }
    DesktopIcon& icon = g_icons[g_icon_count];
    if (!cuic::load_rgba(reinterpret_cast<const u8*>(g_member_buffer),
                         extracted, ICON_RASTER, icon.storage,
                         sizeof(icon.storage), icon.image)) {
        serial::write("GUI: no raw RGBA in ");
        serial::write(path);
        serial::write("\n");
        return true;
    }
    set_icon_label(icon, path);
    icon.app = app_for_label(icon.label);
    icon.accent = framebuffer::color(
        static_cast<u8>(48 + (g_icon_count * 53) % 160),
        static_cast<u8>(96 + (g_icon_count * 37) % 120),
        static_cast<u8>(160 + (g_icon_count * 29) % 80));
    icon.loaded = true;
    ++g_icon_count;
    return true;
}

void load_icon_pack()
{
    g_icon_count = 0;
    if (g_icon_pack[0] == '\0') {
        return;
    }
    File file(File::DiskFile, g_icon_pack);
    if (!file.open()) {
        return;
    }
    const usize size = file.size();
    if (size == 0 || size > cuformat::MAX_IMAGE_BYTES) {
        file.close();
        return;
    }
    u8* blob = static_cast<u8*>(heap::allocate(size));
    if (blob == nullptr) {
        file.close();
        return;
    }
    const isize read = file.read(blob, size);
    file.close();
    if (read != static_cast<isize>(size)) {
        heap::deallocate(blob);
        return;
    }
    IconScan scan{blob, size};
    (void)cuformat::visit_members(blob, size, icon_visitor, &scan);
    heap::deallocate(blob);
    serial::write(g_icon_count != 0 ? "GUI: icon pack loaded\n"
                                    : "GUI: icon pack has no raw icons\n");
}

void create_fallback_icons()
{
    if (g_icon_count != 0) {
        return;
    }
    for (u32 index = 0; index < WINDOW_COUNT; ++index) {
        DesktopIcon& icon = g_icons[index];
        usize length = 0;
        while (APP_ICON_NAMES[index][length] != '\0' &&
               length + 1 < sizeof(icon.label)) {
            icon.label[length] = APP_ICON_NAMES[index][length];
            ++length;
        }
        icon.label[length] = '\0';
        icon.app = static_cast<App>(index);
        icon.accent = framebuffer::color(APP_ACCENTS[index][0],
                                         APP_ACCENTS[index][1],
                                         APP_ACCENTS[index][2]);
        icon.image.width = 0;
        icon.image.height = 0;
        icon.image.pixels = nullptr;
        icon.loaded = false;
    }
    g_icon_count = WINDOW_COUNT;
}

void sort_icons()
{
    for (u32 index = 1; index < g_icon_count; ++index) {
        DesktopIcon key = g_icons[index];
        u32 position = index;
        while (position > 0 &&
               static_cast<u32>(g_icons[position - 1].app) >
                   static_cast<u32>(key.app)) {
            g_icons[position] = g_icons[position - 1];
            --position;
        }
        g_icons[position] = key;
    }
}

void build_display_lines()
{
    usize position = 0;
    position = append_text(g_display_line, sizeof(g_display_line), position,
                           "Display  : ");
    position = append_uint(g_display_line, sizeof(g_display_line), position,
                           static_cast<u32>(g_screen_width));
    position = append_text(g_display_line, sizeof(g_display_line), position,
                           "x");
    position = append_uint(g_display_line, sizeof(g_display_line), position,
                           static_cast<u32>(g_screen_height));
    append_text(g_display_line, sizeof(g_display_line), position, "x32");

    position = append_text(g_pointer_line, sizeof(g_pointer_line), 0,
                           "Pointer  : ");
    append_text(g_pointer_line, sizeof(g_pointer_line), position,
                platform::pointer_description());

    position = 0;
    position = append_uint(g_resolution_line, sizeof(g_resolution_line),
                           position, static_cast<u32>(g_screen_width));
    position = append_text(g_resolution_line, sizeof(g_resolution_line),
                           position, " x ");
    position = append_uint(g_resolution_line, sizeof(g_resolution_line),
                           position, static_cast<u32>(g_screen_height));
    position = append_text(g_resolution_line, sizeof(g_resolution_line),
                           position, "  ");
    append_text(g_resolution_line, sizeof(g_resolution_line), position,
                platform::framebuffer_label());
}

struct FileScan {
    usize next_row;
};

bool file_scan_entry(const fs::Entry& entry, void* context)
{
    auto* scan = static_cast<FileScan*>(context);
    if (scan->next_row >= MAX_LINES - 1) {
        return false;
    }
    line_clear(APP_FILES, scan->next_row);
    const usize max_name = LINE_CAPACITY - 3;
    char name[LINE_CAPACITY];
    usize length = 0;
    while (entry.name[length] != '\0' && length + 1 < max_name) {
        name[length] = entry.name[length];
        ++length;
    }
    name[length] = '\0';
    line_append(APP_FILES, scan->next_row, name);
    if (entry.directory) {
        line_append(APP_FILES, scan->next_row, "/");
    }
    ++scan->next_row;
    return true;
}

void refresh_system()
{
    line_set(APP_SYSTEM, 0, "Video    : ");
    line_append(APP_SYSTEM, 0, platform::video_line());
    line_set(APP_SYSTEM, 1, g_display_line);
    line_set(APP_SYSTEM, 2, g_pointer_line);
    line_set(APP_SYSTEM, 3, "Font     : ");
    line_append(APP_SYSTEM, 3, g_font_summary);
    line_set(APP_SYSTEM, 4, "Console  : ");
    line_append(APP_SYSTEM, 4, platform::console_line());
    line_set(APP_SYSTEM, 5, "Kernel   : ");
    line_append(APP_SYSTEM, 5, platform::kernel_line());
    line_set(APP_SYSTEM, 6, "Boot ABI : ");
    line_append(APP_SYSTEM, 6, platform::boot_line());
    finish_lines(APP_SYSTEM, 7);
}

void refresh_files()
{
    for (usize row = 0; row < MAX_LINES; ++row) {
        line_clear(APP_FILES, row);
    }
    line_set(APP_FILES, 0, "Mounted volumes");
    if (fs::mounted(0)) {
        line_set(APP_FILES, 1, "/disk1 (");
        line_append(APP_FILES, 1, fs::format_name(0));
        line_append(APP_FILES, 1, ")");
        FileScan scan{2};
        (void)fs::list("/disk1", file_scan_entry, &scan);
        if (scan.next_row == 2) {
            line_set(APP_FILES, 2, "(empty)");
            finish_lines(APP_FILES, 3);
            return;
        }
        if (scan.next_row >= MAX_LINES - 1) {
            line_set(APP_FILES, MAX_LINES - 1, "(more)");
        }
        finish_lines(APP_FILES, scan.next_row + 1 < MAX_LINES
                                    ? scan.next_row
                                    : MAX_LINES - 1);
        return;
    }
    line_set(APP_FILES, 1, "No volume mounted");
    line_set(APP_FILES, 2, "Use Format disk1 in CuShell");
    finish_lines(APP_FILES, 3);
}

void refresh_network()
{
    for (usize row = 0; row < MAX_LINES; ++row) {
        line_clear(APP_NETWORK, row);
    }
    line_set(APP_NETWORK, 0, "Network status");
    line_set(APP_NETWORK, 1, "Device : ");
    line_append(APP_NETWORK, 1, net::has_network_device()
                                    ? net::device_name()
                                    : "none");
    line_set(APP_NETWORK, 2, "IP     : ");
    if (net::has_network_device()) {
        char address[24];
        net::format_ipv4(net::local_ipv4(), address, sizeof(address));
        line_append(APP_NETWORK, 2, address);
    } else {
        line_append(APP_NETWORK, 2, "none");
    }
    line_set(APP_NETWORK, 3, "Links  : ");
    line_append_uint(APP_NETWORK, 3, net::link_count());
    line_append(APP_NETWORK, 3, "  Peers: ");
    line_append_uint(APP_NETWORK, 3, net::connection_count());
    const net::Statistics stats = net::statistics();
    line_set(APP_NETWORK, 4, "RX     : ");
    line_append_u64(APP_NETWORK, 4, stats.rx_frames);
    line_append(APP_NETWORK, 4, " frames");
    line_set(APP_NETWORK, 5, "TX     : ");
    line_append_u64(APP_NETWORK, 5, stats.tx_frames);
    line_append(APP_NETWORK, 5, " frames");
    line_set(APP_NETWORK, 6, "Bytes  : ");
    line_append_u64(APP_NETWORK, 6, stats.rx_bytes + stats.tx_bytes);
    finish_lines(APP_NETWORK, 7);
}

void refresh_controls()
{
    for (usize row = 0; row < MAX_LINES; ++row) {
        line_clear(APP_CONTROLS, row);
    }
    line_set(APP_CONTROLS, 0, "Desktop themes");
    line_set(APP_CONTROLS, 1, "");
    for (u32 index = 0; index < 3; ++index) {
        line_set(APP_CONTROLS, 2 + index,
                 g_theme == index ? "> " : "  ");
        line_append(APP_CONTROLS, 2 + index, THEMES[index].name);
        line_append(APP_CONTROLS, 2 + index,
                    g_theme == index ? "  [active]" : "");
    }
    line_set(APP_CONTROLS, 5, "Click a theme row");
    line_set(APP_CONTROLS, 6, "Esc returns to CuShell");
    finish_lines(APP_CONTROLS, 7);
}

void refresh_app(App app)
{
    switch (app) {
    case APP_SYSTEM:
        refresh_system();
        break;
    case APP_FILES:
        refresh_files();
        break;
    case APP_NETWORK:
        refresh_network();
        break;
    case APP_CONTROLS:
        refresh_controls();
        break;
    }
}

void layout()
{
    g_screen_width = static_cast<isize>(framebuffer::width());
    g_screen_height = static_cast<isize>(framebuffer::height());

    isize margin = g_screen_width / 20;
    if (margin < 16) {
        margin = 16;
    }
    // Leave the left-hand icon column clear.
    isize left = g_screen_width >= 640 ? 112 : margin;
    const isize width_limit = g_screen_width - left - margin;
    isize width1 = g_screen_width * 44 / 100;
    width1 = clamp_value(width1, 300, 460);
    if (width1 > width_limit && width_limit > 0) {
        width1 = width_limit;
    }
    isize height1 = g_screen_height * 34 / 100;
    height1 = clamp_value(height1, 210, 270);
    const isize height_limit =
        g_screen_height - TOP_BAR_HEIGHT - TASK_BAR_HEIGHT - margin * 2;
    if (height1 > height_limit) {
        height1 = height_limit;
    }

    isize width2 = g_screen_width * 34 / 100;
    width2 = clamp_value(width2, 280, 380);
    if (width2 > width_limit) {
        width2 = width_limit;
    }
    isize height2 = g_screen_height * 28 / 100;
    height2 = clamp_value(height2, 170, 220);
    if (height2 > height_limit) {
        height2 = height_limit;
    }

    isize lower = TOP_BAR_HEIGHT + margin + height1 + 16;
    if (lower + height2 > g_screen_height - TASK_BAR_HEIGHT - margin) {
        lower = g_screen_height - TASK_BAR_HEIGHT - margin - height2;
    }

    auto place = [&](App app, isize x, isize y, isize width, isize height,
                     bool visible) {
        Window& window = g_windows[app];
        window.x = x;
        window.y = y;
        window.width = width;
        window.height = height;
        window.normal_x = x;
        window.normal_y = y;
        window.normal_width = width;
        window.normal_height = height;
        window.app = app;
        window.title = APP_TITLES[app];
        window.accent = framebuffer::color(APP_ACCENTS[app][0],
                                           APP_ACCENTS[app][1],
                                           APP_ACCENTS[app][2]);
        window.visible = visible;
        window.maximized = false;
    };

    place(APP_SYSTEM, left, TOP_BAR_HEIGHT + margin, width1, height1, true);
    place(APP_CONTROLS, g_screen_width - margin - width2,
          g_screen_height - TASK_BAR_HEIGHT - margin - height2, width2,
          height2, true);
    place(APP_FILES, left, lower, width2, height2, false);
    place(APP_NETWORK, g_screen_width - margin - width1,
          TOP_BAR_HEIGHT + margin, width1, height1, false);
    for (usize index = 0; index < WINDOW_COUNT; ++index) {
        g_order[index] = static_cast<u32>(index);
    }
}

void paint_desktop()
{
    constexpr isize BANDS = 48;
    const Theme& t = theme();
    for (isize band = 0; band < BANDS; ++band) {
        const isize y0 = band * g_screen_height / BANDS;
        const isize y1 = (band + 1) * g_screen_height / BANDS;
        const u8 red = static_cast<u8>(
            t.bg_top[0] + (static_cast<i32>(t.bg_bottom[0]) - t.bg_top[0]) *
                              band / BANDS);
        const u8 green = static_cast<u8>(
            t.bg_top[1] + (static_cast<i32>(t.bg_bottom[1]) - t.bg_top[1]) *
                              band / BANDS);
        const u8 blue = static_cast<u8>(
            t.bg_top[2] + (static_cast<i32>(t.bg_bottom[2]) - t.bg_top[2]) *
                              band / BANDS);
        framebuffer::fill_rect(0, y0, static_cast<usize>(g_screen_width),
                               static_cast<usize>(y1 - y0),
                               framebuffer::color(red, green, blue));
    }
    // Subtle diagonal accent glow along the lower-right corner.
    const isize glow_x = g_screen_width * 3 / 4;
    const isize glow_y = g_screen_height / 2;
    const isize radius = g_screen_height / 3;
    for (isize row = 0; row < radius; ++row) {
        const isize span =
            radius - row; // triangular gradient without multiplications
        const i32 blend = static_cast<i32>(span) * 14 / radius;
        const isize y = glow_y + row;
        if (y < TOP_BAR_HEIGHT || y >= g_screen_height - TASK_BAR_HEIGHT) {
            continue;
        }
        const usize width = static_cast<usize>(span * 2);
        if (width == 0) {
            continue;
        }
        const u8 red = static_cast<u8>(
            (t.bg_bottom[0] + t.accent[0]) / 2 * blend / 100 +
            t.bg_bottom[0] * (100 - blend) / 100);
        const u8 green = static_cast<u8>(
            (t.bg_bottom[1] + t.accent[1]) / 2 * blend / 100 +
            t.bg_bottom[1] * (100 - blend) / 100);
        const u8 blue = static_cast<u8>(
            (t.bg_bottom[2] + t.accent[2]) / 2 * blend / 100 +
            t.bg_bottom[2] * (100 - blend) / 100);
        framebuffer::fill_rect(glow_x - span, y, width, 1,
                               framebuffer::color(red, green, blue));
    }
    // Watermark in the lower-right corner.
    const char* mark = "CooperOS";
    const usize mark_width = framebuffer::text_width(mark, 2);
    if (mark_width + 24 < static_cast<usize>(g_screen_width)) {
        const u32 mark_color = framebuffer::color(
            static_cast<u8>((t.bg_bottom[0] + t.bg_top[0]) / 2 + 18),
            static_cast<u8>((t.bg_bottom[1] + t.bg_top[1]) / 2 + 18),
            static_cast<u8>((t.bg_bottom[2] + t.bg_top[2]) / 2 + 18));
        framebuffer::draw_text(g_screen_width - static_cast<isize>(mark_width) - 20,
                               g_screen_height - TASK_BAR_HEIGHT - 42, mark,
                               mark_color, 2);
    }
}

bool icon_hover(const DesktopIcon& icon, u32 index)
{
    (void)icon;
    if (!g_pointer_live) {
        return false;
    }
    const isize left = 18;
    const isize top = TOP_BAR_HEIGHT + 18 +
                      static_cast<isize>(index) * ICON_CELL_HEIGHT;
    return g_cursor_x >= left - 6 && g_cursor_x < left + ICON_CELL_WIDTH - 10 &&
           g_cursor_y >= top - 6 && g_cursor_y < top + ICON_CELL_HEIGHT - 10;
}

void paint_icons()
{
    isize x = 18;
    isize y = TOP_BAR_HEIGHT + 18;
    for (u32 index = 0; index < g_icon_count; ++index) {
        DesktopIcon& icon = g_icons[index];
        const bool hover = icon_hover(icon, index);
        framebuffer::fill_rect(x - 6, y - 6,
                               static_cast<usize>(ICON_CELL_WIDTH - 4),
                               static_cast<usize>(ICON_CELL_HEIGHT - 4),
                               tile_color());
        framebuffer::draw_rect(x - 6, y - 6,
                               static_cast<usize>(ICON_CELL_WIDTH - 4),
                               static_cast<usize>(ICON_CELL_HEIGHT - 4),
                               hover ? accent_color() : tile_border_color());
        if (icon.loaded) {
            for (isize row = 0; row < ICON_DRAW_SIZE; ++row) {
                for (isize column = 0; column < ICON_DRAW_SIZE; ++column) {
                    const u32 source_x =
                        static_cast<u32>(column) * ICON_RASTER / ICON_DRAW_SIZE;
                    const u32 source_y =
                        static_cast<u32>(row) * ICON_RASTER / ICON_DRAW_SIZE;
                    const u8* pixel = icon.image.pixels +
                        (source_y * ICON_RASTER + source_x) * 4;
                    framebuffer::pixel(x + column, y + row,
                                       framebuffer::color(pixel[0], pixel[1],
                                                          pixel[2]));
                }
            }
        } else {
            framebuffer::fill_rect(x, y, static_cast<usize>(ICON_DRAW_SIZE),
                                   static_cast<usize>(ICON_DRAW_SIZE),
                                   icon.accent);
            char letter[2] = {icon.label[0], '\0'};
            framebuffer::draw_text(x + 18, y + 16, letter, 0xFFFFFFFFU, 2);
        }
        const usize label_width = framebuffer::text_width(icon.label, 1);
        framebuffer::draw_text(
            x + (ICON_DRAW_SIZE - static_cast<isize>(label_width)) / 2,
            y + ICON_DRAW_SIZE + 4, icon.label, text_color());
        y += ICON_CELL_HEIGHT;
    }
}

i32 icon_at(isize x, isize y)
{
    isize left = 18;
    isize top = TOP_BAR_HEIGHT + 18;
    for (u32 index = 0; index < g_icon_count; ++index) {
        if (x >= left - 6 && x < left + ICON_CELL_WIDTH - 10 &&
            y >= top - 6 && y < top + ICON_CELL_HEIGHT - 10) {
            return static_cast<i32>(index);
        }
        top += ICON_CELL_HEIGHT;
    }
    return -1;
}

void paint_top_bar()
{
    framebuffer::fill_rect(0, 0, static_cast<usize>(g_screen_width),
                           static_cast<usize>(TOP_BAR_HEIGHT), bar_color());
    framebuffer::fill_rect(0, TOP_BAR_HEIGHT - 1,
                           static_cast<usize>(g_screen_width), 1,
                           accent_color());
    framebuffer::draw_text(12, 7, platform::title(), text_color());
    const usize width = framebuffer::text_width(g_resolution_line, 1);
    framebuffer::draw_text(g_screen_width - static_cast<isize>(width) - 12, 7,
                           g_resolution_line, muted_color());
    const char* theme_name = theme().name;
    const usize theme_width = framebuffer::text_width(theme_name, 1);
    framebuffer::draw_text(g_screen_width / 2 -
                               static_cast<isize>(theme_width) / 2,
                           7, theme_name, muted_color());
}

isize start_button_width()
{
    return static_cast<isize>(framebuffer::text_width("Start", 1)) + 34;
}

bool start_button_at(isize x, isize y)
{
    const isize top = g_screen_height - TASK_BAR_HEIGHT;
    return x >= 8 && x < 8 + start_button_width() && y >= top + 5 &&
           y < top + 29;
}

struct TaskButton {
    isize x;
    isize width;
};

TaskButton task_button(u32 app)
{
    const isize top = g_screen_height - TASK_BAR_HEIGHT;
    (void)top;
    isize x = 8 + start_button_width() + 8;
    for (u32 index = 0; index < app; ++index) {
        const usize label_width =
            framebuffer::text_width(APP_TITLES[index], 1);
        x += static_cast<isize>(label_width) + 26 + 6;
    }
    const usize label_width = framebuffer::text_width(APP_TITLES[app], 1);
    return TaskButton{x, static_cast<isize>(label_width) + 26};
}

void clock_text(char* buffer, usize capacity)
{
    u64 ticks = timer::ticks();
    const u32 frequency = timer::frequency();
    if (frequency == 0) {
        buffer[0] = '\0';
        return;
    }
    if (ticks < g_started_ticks) {
        g_started_ticks = ticks;
    }
    const u64 seconds = (ticks - g_started_ticks) / frequency;
    const u32 hours = static_cast<u32>(seconds / 3600);
    const u32 minutes = static_cast<u32>((seconds / 60) % 60);
    const u32 secs = static_cast<u32>(seconds % 60);
    usize position = 0;
    position = append_text(buffer, capacity, position, "Up ");
    position = append_two_digits(buffer, capacity, position, hours);
    if (position + 1 < capacity) {
        buffer[position++] = ':';
        buffer[position] = '\0';
    }
    position = append_two_digits(buffer, capacity, position, minutes);
    if (position + 1 < capacity) {
        buffer[position++] = ':';
        buffer[position] = '\0';
    }
    (void)append_two_digits(buffer, capacity, position, secs);
}

void paint_taskbar()
{
    const isize top = g_screen_height - TASK_BAR_HEIGHT;
    framebuffer::fill_rect(0, top, static_cast<usize>(g_screen_width),
                           static_cast<usize>(TASK_BAR_HEIGHT), bar_color());
    framebuffer::fill_rect(0, top, static_cast<usize>(g_screen_width), 1,
                           accent_color());

    // Start button.
    const isize start_width = start_button_width();
    const u32 start_fill = g_start_open ? accent_color() : button_color();
    framebuffer::fill_rect(8, top + 5, static_cast<usize>(start_width), 24,
                           start_fill);
    framebuffer::draw_rect(8, top + 5, static_cast<usize>(start_width), 24,
                           g_start_open ? text_color() : accent_color());
    framebuffer::fill_rect(13, top + 12, 10, 10,
                           g_start_open ? text_color() : accent_color());
    framebuffer::draw_text(27, top + 9, "Start",
                           g_start_open ? framebuffer::color(12, 20, 32)
                                        : text_color());

    // One task button per open application.
    u32 focused = 0;
    for (usize order = 0; order < WINDOW_COUNT; ++order) {
        const u32 app = g_order[WINDOW_COUNT - 1 - order];
        if (g_windows[app].visible) {
            focused = app;
            break;
        }
    }
    for (u32 app = 0; app < WINDOW_COUNT; ++app) {
        const Window& window = g_windows[app];
        const TaskButton button = task_button(app);
        const isize button_y = top + 5;
        const bool active = window.visible && focused == app;
        const u32 fill = window.visible ? (active ? button_color()
                                                  : framebuffer::color(
                                                        theme().bar[0] + 8,
                                                        theme().bar[1] + 8,
                                                        theme().bar[2] + 8))
                                        : bar_color();
        framebuffer::fill_rect(button.x, button_y,
                               static_cast<usize>(button.width), 24, fill);
        framebuffer::draw_rect(button.x, button_y,
                               static_cast<usize>(button.width), 24,
                               window.visible ? window.accent
                                              : tile_border_color());
        framebuffer::draw_text(button.x + 13, button_y + 4, window.title,
                               window.visible ? text_color() : muted_color());
        if (active) {
            framebuffer::fill_rect(button.x + 4, top + 29,
                                   static_cast<usize>(button.width - 8), 2,
                                   window.accent);
        }
    }

    char clock[24];
    clock_text(clock, sizeof(clock));
    if (clock[0] != '\0') {
        const usize clock_width = framebuffer::text_width(clock, 1);
        framebuffer::draw_text(g_screen_width - static_cast<isize>(clock_width) - 12,
                               top + 9, clock, muted_color());
    }
}

void paint_window(const Window& window, bool active)
{
    framebuffer::fill_rect(window.x + 5, window.y + 5,
                           static_cast<usize>(window.width),
                           static_cast<usize>(window.height), shadow_color());
    framebuffer::fill_rect(window.x, window.y,
                           static_cast<usize>(window.width),
                           static_cast<usize>(window.height), panel_color());
    framebuffer::draw_rect(window.x, window.y,
                           static_cast<usize>(window.width),
                           static_cast<usize>(window.height),
                           active ? window.accent : border_color());
    framebuffer::fill_rect(window.x + 1, window.y + 1,
                           static_cast<usize>(window.width - 2),
                           static_cast<usize>(TITLE_BAR_HEIGHT - 1),
                           window.accent);
    framebuffer::draw_text(window.x + 10, window.y + 6, window.title,
                           framebuffer::color(250, 252, 255));

    // Title-bar buttons: minimize, maximize/restore, close.
    const isize button_y = window.y + 7;
    const isize close_x = window.x + window.width - 20;
    const isize max_x = close_x - 18;
    const isize min_x = max_x - 18;
    const u32 glyph = framebuffer::color(244, 248, 252);

    framebuffer::fill_rect(close_x, button_y, 14, 14, close_color());
    framebuffer::line(close_x + 3, button_y + 3, close_x + 10,
                      button_y + 10, 0xFFFFFFFFU);
    framebuffer::line(close_x + 10, button_y + 3, close_x + 3,
                      button_y + 10, 0xFFFFFFFFU);
    if (window.width > 120) {
        framebuffer::fill_rect(min_x, button_y, 14, 14,
                               framebuffer::color(36, 48, 64));
        framebuffer::fill_rect(min_x + 3, button_y + 9, 8, 2, glyph);
        framebuffer::fill_rect(max_x, button_y, 14, 14,
                               framebuffer::color(36, 48, 64));
        if (window.maximized) {
            framebuffer::draw_rect(max_x + 4, button_y + 3, 6, 6, glyph);
            framebuffer::fill_rect(max_x + 3, button_y + 8, 6, 2, glyph);
        } else {
            framebuffer::draw_rect(max_x + 3, button_y + 3, 8, 8, glyph);
        }
    }

    const isize content_y = window.y + TITLE_BAR_HEIGHT;
    framebuffer::fill_rect(
        window.x + 1, content_y, static_cast<usize>(window.width - 2),
        static_cast<usize>(window.height - TITLE_BAR_HEIGHT - 1),
        content_color());
    framebuffer::fill_rect(window.x + 1, content_y,
                           static_cast<usize>(window.width - 2), 1,
                           window.accent);

    const usize app = static_cast<usize>(window.app);
    const usize line_count = g_line_count[app];
    isize line_y = content_y + CONTENT_PAD;
    for (usize index = 0; index < line_count; ++index) {
        if (line_y + LINE_HEIGHT > window.y + window.height) {
            break;
        }
        const char* text = g_lines[app][index];
        if (window.app == APP_CONTROLS && index >= 2 && index <= 4) {
            const u32 row_fill = g_theme == index - 2 ? accent_color()
                                                      : button_color();
            const u32 row_text =
                g_theme == index - 2 ? framebuffer::color(12, 20, 32)
                                     : text_color();
            framebuffer::fill_rect(window.x + 8, line_y - 2,
                                   static_cast<usize>(window.width - 16), 17,
                                   row_fill);
            framebuffer::draw_rect(window.x + 8, line_y - 2,
                                   static_cast<usize>(window.width - 16), 17,
                                   g_theme == index - 2 ? text_color()
                                                        : border_color());
            framebuffer::draw_text(window.x + 14, line_y, text, row_text);
        } else if (text != nullptr && text[0] != '\0') {
            framebuffer::draw_text(window.x + 12, line_y, text, text_color());
        }
        line_y += LINE_HEIGHT;
    }
}

void start_menu_rect(isize& x, isize& y, isize& width, isize& height)
{
    const isize item_height = 30;
    width = 200;
    height = 4 * item_height + 12 + 10 + item_height;
    x = 8;
    y = g_screen_height - TASK_BAR_HEIGHT - height - 4;
}

i32 start_menu_item_at(isize x, isize y)
{
    if (!g_start_open) {
        return -1;
    }
    isize menu_x = 0;
    isize menu_y = 0;
    isize width = 0;
    isize height = 0;
    start_menu_rect(menu_x, menu_y, width, height);
    if (x < menu_x || x >= menu_x + width || y < menu_y ||
        y >= menu_y + height) {
        return -1;
    }
    const isize item_height = 30;
    const isize first_y = menu_y + 6;
    const isize exit_y = menu_y + 6 + 4 * item_height + 10;
    for (i32 index = 0; index < 4; ++index) {
        const isize top = first_y + static_cast<isize>(index) * item_height;
        if (y >= top && y < top + item_height) {
            return index;
        }
    }
    if (y >= exit_y && y < exit_y + item_height) {
        return 4;
    }
    // Empty separator area still counts as inside the menu.
    return -2;
}

void paint_start_menu()
{
    if (!g_start_open) {
        return;
    }
    isize x = 0;
    isize y = 0;
    isize width = 0;
    isize height = 0;
    start_menu_rect(x, y, width, height);
    framebuffer::fill_rect(x + 4, y + 4, static_cast<usize>(width),
                           static_cast<usize>(height), shadow_color());
    framebuffer::fill_rect(x, y, static_cast<usize>(width),
                           static_cast<usize>(height), panel_color());
    framebuffer::draw_rect(x, y, static_cast<usize>(width),
                           static_cast<usize>(height), accent_color());
    const isize item_height = 30;
    for (i32 index = 0; index < 4; ++index) {
        const isize top = y + 6 + static_cast<isize>(index) * item_height;
        const App app = static_cast<App>(index);
        framebuffer::fill_rect(x + 8, top + 2, 24, 24, tile_color());
        framebuffer::draw_rect(x + 8, top + 2, 24, 24, tile_border_color());
        framebuffer::fill_rect(x + 12, top + 6, 16, 16,
                               framebuffer::color(APP_ACCENTS[index][0],
                                                  APP_ACCENTS[index][1],
                                                  APP_ACCENTS[index][2]));
        framebuffer::draw_text(x + 40, top + 7, APP_TITLES[app], text_color());
    }
    const isize separator_y = y + 6 + 4 * item_height + 4;
    framebuffer::fill_rect(x + 10, separator_y, static_cast<usize>(width - 20),
                           1, border_color());
    const isize exit_top = separator_y + 6;
    framebuffer::draw_text(x + 40, exit_top + 7, "Exit to CuShell",
                           muted_color());
    framebuffer::draw_rect(x + 8, exit_top + 2, 24, 24, border_color());
    framebuffer::line(x + 14, exit_top + 8, x + 26, exit_top + 20,
                      close_color());
    framebuffer::line(x + 26, exit_top + 8, x + 14, exit_top + 20,
                      close_color());
}

void paint_scene()
{
    paint_desktop();
    paint_icons();
    u32 focused = 0;
    bool any_visible = false;
    for (usize order = 0; order < WINDOW_COUNT; ++order) {
        const u32 app = g_order[WINDOW_COUNT - 1 - order];
        if (g_windows[app].visible) {
            focused = app;
            any_visible = true;
            break;
        }
    }
    for (usize order = 0; order < WINDOW_COUNT; ++order) {
        const u32 app = g_order[order];
        const Window& window = g_windows[app];
        if (window.visible) {
            paint_window(window, any_visible && focused == app);
        }
    }
    paint_top_bar();
    paint_taskbar();
    paint_start_menu();
}

void cursor_erase()
{
    if (!g_cursor_visible) {
        return;
    }
    for (usize row = 0; row < CURSOR_HEIGHT; ++row) {
        for (usize column = 0; column < CURSOR_WIDTH; ++column) {
            framebuffer::pixel(
                g_cursor_x + static_cast<isize>(column),
                g_cursor_y + static_cast<isize>(row),
                g_cursor_saved[row * CURSOR_WIDTH + column]);
        }
    }
    g_cursor_visible = false;
}

void cursor_draw()
{
    if (g_cursor_visible || !g_pointer_live) {
        return;
    }
    for (usize row = 0; row < CURSOR_HEIGHT; ++row) {
        const char* shape = CURSOR_ROWS[row];
        for (usize column = 0; column < CURSOR_WIDTH; ++column) {
            const isize x = g_cursor_x + static_cast<isize>(column);
            const isize y = g_cursor_y + static_cast<isize>(row);
            g_cursor_saved[row * CURSOR_WIDTH + column] =
                framebuffer::pixel_at(x, y);
            if (shape[column] == 'X') {
                framebuffer::pixel(x, y, cursor_outline());
            } else if (shape[column] == 'W') {
                framebuffer::pixel(x, y, cursor_fill());
            }
        }
    }
    g_cursor_visible = true;
}

void repaint()
{
    cursor_erase();
    paint_scene();
    cursor_draw();
}

bool point_in_window(const Window& window, isize x, isize y)
{
    return window.visible && x >= window.x && y >= window.y &&
           x < window.x + window.width && y < window.y + window.height;
}

i32 topmost_window(isize x, isize y)
{
    for (usize position = 0; position < WINDOW_COUNT; ++position) {
        const usize index = WINDOW_COUNT - 1 - position;
        const u32 app = g_order[index];
        if (point_in_window(g_windows[app], x, y)) {
            return static_cast<i32>(app);
        }
    }
    return -1;
}

void raise_window(u32 app)
{
    usize position = 0;
    while (position < WINDOW_COUNT && g_order[position] != app) {
        ++position;
    }
    if (position >= WINDOW_COUNT) {
        return;
    }
    for (usize cursor = position; cursor + 1 < WINDOW_COUNT; ++cursor) {
        g_order[cursor] = g_order[cursor + 1];
    }
    g_order[WINDOW_COUNT - 1] = app;
}

void open_app(App app)
{
    refresh_app(app);
    g_windows[app].visible = true;
    raise_window(static_cast<u32>(app));
    g_start_open = false;
}

void toggle_maximize(App app)
{
    Window& window = g_windows[app];
    if (!window.maximized) {
        window.normal_x = window.x;
        window.normal_y = window.y;
        window.normal_width = window.width;
        window.normal_height = window.height;
        window.x = 6;
        window.y = TOP_BAR_HEIGHT + 6;
        window.width = g_screen_width - 12;
        window.height =
            g_screen_height - TOP_BAR_HEIGHT - TASK_BAR_HEIGHT - 12;
        window.maximized = true;
    } else {
        window.x = window.normal_x;
        window.y = window.normal_y;
        window.width = window.normal_width;
        window.height = window.normal_height;
        window.maximized = false;
    }
}

void handle_press()
{
    const isize x = g_cursor_x;
    const isize y = g_cursor_y;

    if (g_start_open) {
        const i32 item = start_menu_item_at(x, y);
        if (item >= 0 && item < 4) {
            open_app(static_cast<App>(item));
        } else if (item == 4) {
            g_exit_requested = true;
        }
        g_start_open = false;
        repaint();
        return;
    }

    if (start_button_at(x, y)) {
        g_start_open = true;
        repaint();
        return;
    }

    // Taskbar buttons.
    const isize taskbar_y = g_screen_height - TASK_BAR_HEIGHT + 4;
    if (y >= taskbar_y) {
        for (u32 app = 0; app < WINDOW_COUNT; ++app) {
            const TaskButton button = task_button(app);
            if (x >= button.x && x < button.x + button.width && y < taskbar_y + 26) {
                if (g_windows[app].visible) {
                    raise_window(app);
                } else {
                    open_app(static_cast<App>(app));
                }
                repaint();
                return;
            }
        }
    }

    const i32 icon = icon_at(x, y);
    if (icon >= 0 && static_cast<u32>(icon) < g_icon_count) {
        open_app(g_icons[icon].app);
        repaint();
        return;
    }

    const i32 hit = topmost_window(x, y);
    if (hit < 0) {
        repaint();
        return;
    }

    const u32 index = static_cast<u32>(hit);
    raise_window(index);
    Window& window = g_windows[index];

    if (y < window.y + TITLE_BAR_HEIGHT) {
        const isize close_x = window.x + window.width - 20;
        const isize max_x = close_x - 18;
        const isize min_x = max_x - 18;
        if (x >= close_x && x < close_x + 16) {
            window.visible = false;
            window.maximized = false;
            repaint();
            return;
        }
        if (window.width > 120 && x >= max_x && x < max_x + 16) {
            toggle_maximize(window.app);
            repaint();
            return;
        }
        if (window.width > 120 && x >= min_x && x < min_x + 16) {
            window.visible = false;
            repaint();
            return;
        }
        if (!window.maximized) {
            g_dragging = true;
            g_drag_window = index;
            g_drag_offset_x = x - window.x;
            g_drag_offset_y = y - window.y;
        }
        repaint();
        return;
    }

    if (window.app == APP_CONTROLS) {
        const isize content_y = window.y + TITLE_BAR_HEIGHT + CONTENT_PAD;
        const isize relative = y - content_y;
        if (relative >= 0) {
            const isize row = relative / LINE_HEIGHT;
            if (row >= 2 && row <= 4 && x >= window.x + 8 &&
                x < window.x + window.width - 8) {
                g_theme = static_cast<u32>(row - 2);
                refresh_controls();
                refresh_system();
                repaint();
                return;
            }
        }
    } else if (window.app == APP_FILES) {
        refresh_files();
    } else if (window.app == APP_NETWORK) {
        refresh_network();
    } else if (window.app == APP_SYSTEM) {
        refresh_system();
    }
    repaint();
}

void drag_to_cursor()
{
    if (!g_dragging || !g_pointer_live) {
        return;
    }
    Window& window = g_windows[g_drag_window];
    if (window.maximized) {
        return;
    }
    isize x = static_cast<isize>(g_cursor_x) - g_drag_offset_x;
    isize y = static_cast<isize>(g_cursor_y) - g_drag_offset_y;
    x = clamp_value(x, 0, g_screen_width - window.width);
    const isize lowest = TOP_BAR_HEIGHT;
    const isize highest = g_screen_height - TASK_BAR_HEIGHT - window.height;
    y = highest < lowest ? lowest : clamp_value(y, lowest, highest);
    if (x == window.x && y == window.y) {
        return;
    }
    window.x = x;
    window.y = y;
    window.normal_x = x;
    window.normal_y = y;
}

} // namespace

void set_icon_pack(const char* path)
{
    usize index = 0;
    if (path != nullptr) {
        while (path[index] != '\0' && index + 1 < sizeof(g_icon_pack)) {
            g_icon_pack[index] = path[index];
            ++index;
        }
    }
    g_icon_pack[index] = '\0';
}

bool available(const BootInfo& boot_info)
{
    return framebuffer::initialize(&boot_info);
}

void run(const BootInfo& boot_info)
{
    if (!framebuffer::initialize(&boot_info)) {
        serial::write("GUI: no linear framebuffer\n");
        return;
    }
    g_theme = 0;
    g_start_open = false;
    g_exit_requested = false;
    g_dragging = false;
    g_cursor_visible = false;
    g_pointer_live = false;

    load_desktop_font();
    framebuffer::set_text_font(g_font);

    layout();
    build_display_lines();
    load_icon_pack();
    create_fallback_icons();
    sort_icons();
    refresh_system();
    refresh_files();
    refresh_network();
    refresh_controls();

    platform::initialize_pointer(static_cast<u32>(framebuffer::width()),
                                 static_cast<u32>(framebuffer::height()));
    g_pointer_live = platform::pointer_available();
    if (g_pointer_live) {
        const PointerState initial = platform::pointer();
        g_cursor_x = initial.x;
        g_cursor_y = initial.y;
        serial::write("GUI: pointer ");
        serial::write(platform::pointer_description());
        serial::write("\n");
    } else {
        g_cursor_x = static_cast<i32>(framebuffer::width() / 2);
        g_cursor_y = static_cast<i32>(framebuffer::height() / 2);
        serial::write("GUI: view-only desktop; Esc on serial exits\n");
    }
    g_started_ticks = timer::ticks();
    g_last_second = 0;

    paint_scene();
    cursor_draw();

    bool previous_left = false;
    u64 last_drag_paint = 0;
    char key = 0;

    for (;;) {
        if (g_exit_requested) {
            break;
        }
        while (keyboard::poll(key)) {
            if (static_cast<u8>(key) == 0x1B) {
                goto finished;
            }
        }
        while (serial::poll(key)) {
            if (static_cast<u8>(key) == 0x1B) {
                goto finished;
            }
        }

        const PointerState pointer =
            g_pointer_live ? platform::pointer()
                           : PointerState{g_cursor_x, g_cursor_y, false};
        const bool moved = pointer.x != g_cursor_x || pointer.y != g_cursor_y;
        if (moved) {
            cursor_erase();
            g_cursor_x = pointer.x;
            g_cursor_y = pointer.y;
            cursor_draw();
        }

        if (pointer.left && !previous_left) {
            handle_press();
        } else if (!pointer.left && previous_left) {
            g_dragging = false;
            repaint();
        }

        if (g_dragging && moved) {
            drag_to_cursor();
            const u64 now = timer::ticks();
            if (now - last_drag_paint >= 2) {
                last_drag_paint = now;
                repaint();
            }
        }
        previous_left = pointer.left;

        const u32 frequency = timer::frequency();
        if (frequency != 0) {
            const u64 second = timer::ticks() / frequency;
            if (second != g_last_second) {
                g_last_second = second;
                if (!g_dragging) {
                    repaint();
                }
            }
        }
        thread::yield();
    }

finished:
    cursor_erase();
    framebuffer::fill_rect(0, 0, framebuffer::width(), framebuffer::height(),
                           0);
    while (keyboard::poll(key)) {
    }
    while (serial::poll(key)) {
    }
    framebuffer::set_text_font(nullptr);
    if (g_font_file_loaded) {
        cufont::release(g_font_data);
        g_font_file_loaded = false;
    }
    g_font = nullptr;
    serial::write("GUI: closed\n");
}

} // namespace gui
} // namespace cu
