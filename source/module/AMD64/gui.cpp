#include "gui.hpp"
#include "AMD64/framebuffer.hpp"
#include "AMD64/keyboard.hpp"
#include "AMD64/mouse.hpp"
#include "AMD64/serial.hpp"
#include "AMD64/types.hpp"
#include "thread.hpp"
#include "timer.hpp"

namespace cu {
namespace gui {

namespace {

constexpr usize WINDOW_COUNT = 2;
constexpr isize TOP_BAR_HEIGHT = 30;
constexpr isize TASK_BAR_HEIGHT = 34;
constexpr isize TITLE_BAR_HEIGHT = 28;
constexpr isize LINE_HEIGHT = 18;
constexpr isize CONTENT_PAD = 10;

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
    "XWWWWWWXXXXX",
    "XWWWWX......",
    "XWWWX.......",
    "XWWX........",
    "XWX.........",
    "XX..........",
    "X...........",
};

struct Window {
    isize x;
    isize y;
    isize width;
    isize height;
    const char* title;
    const char* const* lines;
    usize line_count;
    u32 accent;
    bool visible;
};

Window g_windows[WINDOW_COUNT];
u32 g_order[WINDOW_COUNT];

isize g_screen_width = 0;
isize g_screen_height = 0;

i32 g_cursor_x = 0;
i32 g_cursor_y = 0;
bool g_cursor_visible = false;
u32 g_cursor_saved[CURSOR_WIDTH * CURSOR_HEIGHT];

bool g_dragging = false;
u32 g_drag_window = 0;
isize g_drag_offset_x = 0;
isize g_drag_offset_y = 0;

const char* g_system_lines[6];
const char* const CONTROL_LINES[7] = {
    "Desktop demo",
    "",
    "Drag a title bar",
    "Click to raise",
    "Close with the red [x]",
    "Taskbar restores windows",
    "Esc returns to CuShell",
};

char g_display_line[48];
char g_pointer_line[48];
char g_resolution_line[48];

u32 panel_color() { return framebuffer::color(30, 40, 54); }
u32 content_color() { return framebuffer::color(20, 28, 38); }
u32 text_color() { return framebuffer::color(224, 232, 244); }
u32 muted_color() { return framebuffer::color(142, 162, 184); }
u32 shadow_color() { return framebuffer::color(4, 8, 14); }
u32 bar_color() { return framebuffer::color(12, 20, 32); }
u32 button_color() { return framebuffer::color(26, 36, 50); }
u32 close_color() { return framebuffer::color(190, 66, 66); }
u32 cursor_outline() { return framebuffer::color(8, 10, 14); }
u32 cursor_fill() { return framebuffer::color(246, 248, 252); }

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

usize append_text(char* buffer, usize capacity, usize position,
                  const char* text)
{
    while (text != nullptr && *text != '\0' && position + 1 < capacity) {
        buffer[position++] = *text++;
    }
    buffer[position] = '\0';
    return position;
}

usize append_uint(char* buffer, usize capacity, usize position, u32 value)
{
    char digits[12];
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

void build_labels()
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

    usize pointer_position =
        append_text(g_pointer_line, sizeof(g_pointer_line), 0,
                    "Pointer  : ");
    append_text(g_pointer_line, sizeof(g_pointer_line), pointer_position,
                mouse::description());

    position = 0;
    position = append_uint(g_resolution_line, sizeof(g_resolution_line),
                           position, static_cast<u32>(g_screen_width));
    position = append_text(g_resolution_line, sizeof(g_resolution_line),
                           position, " x ");
    position = append_uint(g_resolution_line, sizeof(g_resolution_line),
                           position, static_cast<u32>(g_screen_height));
    append_text(g_resolution_line, sizeof(g_resolution_line), position,
                "  LFB");

    g_system_lines[0] = "Video    : linear framebuffer";
    g_system_lines[1] = g_display_line;
    g_system_lines[2] = g_pointer_line;
    g_system_lines[3] = "Console  : text over framebuffer";
    g_system_lines[4] = "Kernel   : stage 2, higher half";
    g_system_lines[5] = "Boot ABI : CuK1 v2";
}

void layout()
{
    g_screen_width = static_cast<isize>(framebuffer::width());
    g_screen_height = static_cast<isize>(framebuffer::height());

    isize margin = g_screen_width / 20;
    if (margin < 16) {
        margin = 16;
    }

    isize width1 = g_screen_width * 44 / 100;
    width1 = clamp_value(width1, 300, 460);
    isize width_limit = g_screen_width - margin * 2;
    if (width1 > width_limit) {
        width1 = width_limit;
    }
    isize height1 = g_screen_height * 34 / 100;
    height1 = clamp_value(height1, 210, 270);
    isize height_limit =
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

    g_windows[0] = {margin, TOP_BAR_HEIGHT + margin, width1, height1, "System",
                    g_system_lines, 6, framebuffer::color(0, 152, 206), true};
    g_windows[1] = {g_screen_width - margin - width2,
                    g_screen_height - TASK_BAR_HEIGHT - margin - height2,
                    width2, height2, "Controls", CONTROL_LINES, 7,
                    framebuffer::color(212, 122, 46), true};
    g_order[0] = 0;
    g_order[1] = 1;
}

void paint_desktop()
{
    constexpr isize BANDS = 48;
    for (isize band = 0; band < BANDS; ++band) {
        const isize y0 = band * g_screen_height / BANDS;
        const isize y1 = (band + 1) * g_screen_height / BANDS;
        const u8 red = static_cast<u8>(18 - 10 * band / BANDS);
        const u8 green = static_cast<u8>(32 - 16 * band / BANDS);
        const u8 blue = static_cast<u8>(54 - 26 * band / BANDS);
        framebuffer::fill_rect(0, y0, static_cast<usize>(g_screen_width),
                               static_cast<usize>(y1 - y0),
                               framebuffer::color(red, green, blue));
    }
}

void paint_top_bar()
{
    framebuffer::fill_rect(0, 0, static_cast<usize>(g_screen_width),
                           static_cast<usize>(TOP_BAR_HEIGHT), bar_color());
    framebuffer::fill_rect(0, TOP_BAR_HEIGHT - 1,
                           static_cast<usize>(g_screen_width), 1,
                           framebuffer::color(0, 180, 220));
    framebuffer::draw_text(12, 7, "CuKernel GUI", text_color());
    const usize width = framebuffer::text_width(g_resolution_line, 1);
    framebuffer::draw_text(g_screen_width - static_cast<isize>(width) - 12, 7,
                           g_resolution_line, muted_color());
}

void paint_taskbar()
{
    const isize top = g_screen_height - TASK_BAR_HEIGHT;
    framebuffer::fill_rect(0, top, static_cast<usize>(g_screen_width),
                           static_cast<usize>(TASK_BAR_HEIGHT), bar_color());
    framebuffer::fill_rect(0, top, static_cast<usize>(g_screen_width), 1,
                           framebuffer::color(0, 180, 220));

    isize x = 12;
    for (usize index = 0; index < WINDOW_COUNT; ++index) {
        const Window& window = g_windows[index];
        const usize label_width = framebuffer::text_width(window.title, 1);
        const isize button_width = static_cast<isize>(label_width) + 28;
        const isize button_height = 22;
        const isize button_y = g_screen_height - TASK_BAR_HEIGHT + 6;
        const u32 fill = window.visible ? button_color()
                                        : framebuffer::color(18, 26, 38);
        framebuffer::fill_rect(x, button_y,
                               static_cast<usize>(button_width),
                               static_cast<usize>(button_height), fill);
        framebuffer::draw_rect(x, button_y,
                               static_cast<usize>(button_width),
                               static_cast<usize>(button_height),
                               window.visible ? window.accent
                                              : framebuffer::color(60, 76, 94));
        framebuffer::draw_text(x + 10, button_y + 3, window.title,
                               window.visible ? text_color() : muted_color());
        x += button_width + 10;
    }
}

void paint_window(const Window& window)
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
                           framebuffer::color(86, 108, 132));
    framebuffer::fill_rect(window.x + 1, window.y + 1,
                           static_cast<usize>(window.width - 2),
                           static_cast<usize>(TITLE_BAR_HEIGHT - 1),
                           window.accent);
    framebuffer::draw_text(window.x + 10, window.y + 6, window.title,
                           text_color());

    const isize close_x = window.x + window.width - 22;
    const isize close_y = window.y + 7;
    framebuffer::fill_rect(close_x, close_y, 14, 14, close_color());
    framebuffer::line(close_x + 3, close_y + 3, close_x + 10, close_y + 10,
                      0xFFFFFFFFU);
    framebuffer::line(close_x + 10, close_y + 3, close_x + 3, close_y + 10,
                      0xFFFFFFFFU);

    const isize content_y = window.y + TITLE_BAR_HEIGHT;
    framebuffer::fill_rect(
        window.x + 1, content_y, static_cast<usize>(window.width - 2),
        static_cast<usize>(window.height - TITLE_BAR_HEIGHT - 1),
        content_color());
    framebuffer::fill_rect(window.x + 1, content_y,
                           static_cast<usize>(window.width - 2), 1,
                           window.accent);

    isize line_y = content_y + CONTENT_PAD;
    for (usize index = 0; index < window.line_count; ++index) {
        if (line_y + 16 > window.y + window.height) {
            break;
        }
        const char* text = window.lines[index];
        if (text != nullptr && text[0] != '\0') {
            framebuffer::draw_text(window.x + 12, line_y, text, text_color());
        }
        line_y += LINE_HEIGHT;
    }
}

void paint_scene()
{
    paint_desktop();
    for (usize order = 0; order < WINDOW_COUNT; ++order) {
        const Window& window = g_windows[g_order[order]];
        if (window.visible) {
            paint_window(window);
        }
    }
    paint_top_bar();
    paint_taskbar();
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
    if (g_cursor_visible) {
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
        const u32 window_index = g_order[index];
        if (point_in_window(g_windows[window_index], x, y)) {
            return static_cast<i32>(window_index);
        }
    }
    return -1;
}

void raise_window(u32 index)
{
    usize position = 0;
    while (position < WINDOW_COUNT && g_order[position] != index) {
        ++position;
    }
    if (position >= WINDOW_COUNT) {
        return;
    }
    for (usize cursor = position; cursor + 1 < WINDOW_COUNT; ++cursor) {
        g_order[cursor] = g_order[cursor + 1];
    }
    g_order[WINDOW_COUNT - 1] = index;
}

i32 taskbar_button(isize x, isize y)
{
    if (y < g_screen_height - TASK_BAR_HEIGHT + 4) {
        return -1;
    }
    isize left = 12;
    for (usize index = 0; index < WINDOW_COUNT; ++index) {
        const isize width =
            static_cast<isize>(
                framebuffer::text_width(g_windows[index].title, 1)) +
            28;
        if (x >= left && x < left + width) {
            return static_cast<i32>(index);
        }
        left += width + 10;
    }
    return -1;
}

void handle_press()
{
    const isize x = g_cursor_x;
    const isize y = g_cursor_y;

    const i32 button = taskbar_button(x, y);
    if (button >= 0) {
        const u32 index = static_cast<u32>(button);
        g_windows[index].visible = true;
        raise_window(index);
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

    if (x >= window.x + window.width - 24 && y < window.y + 24) {
        window.visible = false;
        repaint();
        return;
    }

    if (y < window.y + TITLE_BAR_HEIGHT) {
        g_dragging = true;
        g_drag_window = index;
        g_drag_offset_x = x - window.x;
        g_drag_offset_y = y - window.y;
    }
    repaint();
}

void drag_to_cursor()
{
    if (!g_dragging) {
        return;
    }
    Window& window = g_windows[g_drag_window];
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
}

} // namespace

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

    // The kernel initializes the pointer during boot. Re-running the 8042
    // handshake with interrupts enabled would race with the packet stream.
    if (!mouse::available()) {
        mouse::initialize();
    }
    mouse::set_bounds(static_cast<u32>(framebuffer::width()),
                      static_cast<u32>(framebuffer::height()));
    mouse::warp(static_cast<i32>(framebuffer::width() / 2),
                static_cast<i32>(framebuffer::height() / 2));

    layout();
    build_labels();

    const mouse::State initial = mouse::state();
    g_cursor_x = initial.x;
    g_cursor_y = initial.y;
    g_cursor_visible = false;
    g_dragging = false;

    serial::write("GUI: pointer ");
    serial::write(mouse::description());
    serial::write("\n");

    paint_scene();
    cursor_draw();

    bool previous_left = false;
    u64 last_drag_paint = 0;
    char key = 0;

    for (;;) {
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

        const mouse::State pointer = mouse::state();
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
    serial::write("GUI: closed\n");
}

} // namespace gui
} // namespace cu
