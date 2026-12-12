#include "console.hpp"
#include "cpu.hpp"
#include "heap.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"

namespace cu {
namespace thread {

extern "C" void thread_switch(u64* from_sp, u64 to_sp);
extern "C" u64 arch_thread_prepare(void* stack_top, Entry entry,
                                   void* argument);

namespace {

constexpr int MAX_THREADS = 32;

struct Thread {
    u64 rsp;
    u8* stack;
    usize stack_bytes;
    const char* name;
    State state;
    bool used;
    bool is_suspended;
    u64 wake_tick;
    Sink sink;
    void* sink_context;
};

Thread g_threads[MAX_THREADS];
int g_current = -1;
int g_used_count = 0;
bool g_initialized = false;

void idle_entry(void*)
{
    for (;;) {
        yield();
        cpu_halt();
    }
}

void reap_dead(int current)
{
    for (int id = 0; id < MAX_THREADS; ++id) {
        Thread& candidate = g_threads[id];
        if (!candidate.used || id == current ||
            candidate.state != State::Dead) {
            continue;
        }
        if (candidate.stack != nullptr) {
            heap::deallocate(candidate.stack);
        }
        candidate = Thread{};
    }
}

void wake_sleepers()
{
    const u64 now = timer::ticks();
    for (int id = 0; id < MAX_THREADS; ++id) {
        Thread& candidate = g_threads[id];
        if (candidate.used && candidate.state == State::Blocked &&
            candidate.wake_tick != 0 && now >= candidate.wake_tick) {
            candidate.wake_tick = 0;
            candidate.state = State::Ready;
        }
    }
}

bool runnable(const Thread& candidate, int current)
{
    if (!candidate.used || candidate.state == State::Unused ||
        candidate.state == State::Dead || candidate.state == State::Blocked ||
        candidate.is_suspended) {
        return false;
    }
    (void)current;
    return true;
}

int pick_next(int current)
{
    wake_sleepers();

    for (int offset = 1; offset <= MAX_THREADS; ++offset) {
        const int id = (current + offset) % MAX_THREADS;
        if (runnable(g_threads[id], current)) {
            return id;
        }
    }

    if (current >= 0 && current < MAX_THREADS &&
        runnable(g_threads[current], current)) {
        return current;
    }
    return -1;
}

int allocate_slot()
{
    for (int id = 0; id < MAX_THREADS; ++id) {
        if (!g_threads[id].used) {
            return id;
        }
    }
    return -1;
}

} // namespace

extern "C" [[noreturn]] void thread_exit()
{
    thread::exit();
}

bool initialize()
{
    for (int id = 0; id < MAX_THREADS; ++id) {
        g_threads[id] = Thread{};
    }
    g_current = 0;
    g_used_count = 1;
    g_initialized = true;

    Thread& main_thread = g_threads[0];
    main_thread.used = true;
    main_thread.name = "main";
    main_thread.state = State::Running;

    console::set_sink(nullptr, nullptr);

    const int idle = spawn("idle", idle_entry, nullptr, 8192);
    if (idle < 0) {
        g_initialized = false;
        return false;
    }
    return true;
}

int spawn(const char* name, Entry entry, void* argument, usize stack_bytes)
{
    if (!g_initialized || entry == nullptr) {
        return -1;
    }
    const int id = allocate_slot();
    if (id < 0) {
        return -1;
    }
    if (stack_bytes < 4096) {
        stack_bytes = 4096;
    }
    stack_bytes = (stack_bytes + 15) & ~static_cast<usize>(15);
    u8* stack = static_cast<u8*>(heap::allocate(stack_bytes));
    if (stack == nullptr) {
        return -1;
    }

    Thread& created = g_threads[id];
    created = Thread{};
    created.used = true;
    created.stack = stack;
    created.stack_bytes = stack_bytes;
    created.name = name;
    created.state = State::Ready;
    created.rsp = arch_thread_prepare(stack + stack_bytes, entry, argument);

    if (id + 1 > g_used_count) {
        g_used_count = id + 1;
    }
    return id;
}

void yield()
{
    if (!g_initialized || g_current < 0) {
        return;
    }

    const u64 flags = cpu_save_flags();
    cpu_cli();

    reap_dead(g_current);

    Thread& from = g_threads[g_current];
    if (from.state == State::Running) {
        from.state = State::Ready;
    }

    const int next = pick_next(g_current);
    if (next < 0) {
        from.state = State::Running;
        cpu_restore_flags(flags);
        return;
    }
    if (next == g_current) {
        from.state = State::Running;
        cpu_restore_flags(flags);
        return;
    }

    Thread& to = g_threads[next];
    to.state = State::Running;
    g_current = next;
    console::set_sink(to.sink, to.sink_context);
    thread_switch(&from.rsp, to.rsp);

    // The scheduler restored this thread's saved context. Its sink and
    // running state were installed by whichever thread switched back to it.
    cpu_restore_flags(flags);
}

void sleep_ticks(u64 ticks)
{
    if (!g_initialized || g_current < 0) {
        return;
    }
    if (ticks == 0 || timer::frequency() == 0) {
        yield();
        return;
    }
    const u64 wake = timer::ticks() + ticks;
    g_threads[g_current].wake_tick = wake;
    g_threads[g_current].state = State::Blocked;
    for (;;) {
        yield();
        if (timer::ticks() >= wake) {
            break;
        }
    }
    g_threads[g_current].wake_tick = 0;
}

[[noreturn]] void exit()
{
    if (!g_initialized || g_current < 0) {
        cpu_halt_forever();
    }

    const u64 flags = cpu_save_flags();
    cpu_cli();

    Thread& from = g_threads[g_current];
    from.state = State::Dead;
    from.is_suspended = false;
    from.wake_tick = 0;

    int next = pick_next(g_current);
    if (next < 0 || next == g_current) {
        cpu_halt_forever();
    }
    Thread& to = g_threads[next];
    to.state = State::Running;
    g_current = next;
    console::set_sink(to.sink, to.sink_context);
    thread_switch(&from.rsp, to.rsp);
    (void)flags;

    cpu_halt_forever();
}

int current_id()
{
    return g_current;
}

u32 thread_count()
{
    return static_cast<u32>(g_used_count);
}

bool info(int id, Info& out)
{
    if (id < 0 || id >= MAX_THREADS || !g_threads[id].used) {
        return false;
    }
    out.name = g_threads[id].name;
    out.state = g_threads[id].state;
    out.stack_bytes = g_threads[id].stack_bytes;
    out.wake_tick = g_threads[id].wake_tick;
    return true;
}

bool set_suspended(int id, bool state)
{
    if (id < 0 || id >= MAX_THREADS || !g_threads[id].used ||
        g_threads[id].state == State::Dead) {
        return false;
    }
    g_threads[id].is_suspended = state;
    if (!state && g_threads[id].state == State::Blocked &&
        g_threads[id].wake_tick == 0) {
        g_threads[id].state = State::Ready;
    }
    if (id == g_current) {
        yield();
    }
    return true;
}

bool suspended(int id)
{
    if (id < 0 || id >= MAX_THREADS || !g_threads[id].used) {
        return false;
    }
    return g_threads[id].is_suspended;
}

bool alive(int id)
{
    if (id < 0 || id >= MAX_THREADS || !g_threads[id].used) {
        return false;
    }
    return g_threads[id].state != State::Dead &&
           g_threads[id].state != State::Unused;
}

bool terminate(int id)
{
    if (id < 0 || id >= MAX_THREADS || !g_threads[id].used) {
        return false;
    }
    if (id == g_current) {
        thread::exit();
    }
    if (g_threads[id].state == State::Dead ||
        g_threads[id].state == State::Unused) {
        return false;
    }
    g_threads[id].state = State::Dead;
    g_threads[id].is_suspended = false;
    g_threads[id].wake_tick = 0;
    return true;
}

void set_sink(Sink sink, void* context)
{
    if (g_current < 0 || g_current >= MAX_THREADS) {
        console::set_sink(sink, context);
        return;
    }
    g_threads[g_current].sink = sink;
    g_threads[g_current].sink_context = context;
    console::set_sink(sink, context);
}

} // namespace thread
} // namespace cu
