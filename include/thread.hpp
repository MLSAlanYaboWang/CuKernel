#pragma once

#include "types.hpp"

// Cooperative kernel threads. The shell runs one thread per terminal and the
// boot thread keeps the input loop responsive while long I/O commands run in
// the background. Context switches happen only at explicit yield points
// (scheduler::yield and the block-I/O loops), so shared state needs no atomics;
// interrupt handlers must not call into this API.
namespace cu {
namespace thread {

using Entry = void (*)(void*);
using Sink = void (*)(void*, char, u8);

enum class State : u32 {
    Unused = 0,
    Ready,
    Running,
    Blocked,
    Dead,
};

struct Info {
    const char* name;
    State state;
    usize stack_bytes;
    u64 wake_tick;
};

// Registers the boot thread and creates the idle thread. Call after the heap
// and timer are initialized.
bool initialize();

// Creates a thread that starts at `entry(arg)`. Returns the thread id, or -1.
int spawn(const char* name, Entry entry, void* argument,
          usize stack_bytes = 16384);

// Switches to the next runnable thread. Safe to call with interrupts enabled.
void yield();

// Blocks for at least `ticks` timer ticks.
void sleep_ticks(u64 ticks);

// Terminates the current thread and never returns.
[[noreturn]] void exit();

int current_id();
u32 thread_count();
bool info(int id, Info& out);

// Stop/resume support used by the task commands. A suspended thread is not
// scheduled until it is resumed.
bool set_suspended(int id, bool suspended);
bool suspended(int id);
bool alive(int id);

// Marks a thread dead. A running target is killed at its next yield; the
// scheduler reclaims its stack later.
bool terminate(int id);

// Routes console output from this thread into a sink while a command runs.
void set_sink(Sink sink, void* context);

} // namespace thread
} // namespace cu
