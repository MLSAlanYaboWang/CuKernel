#pragma once

#include "types.hpp"

// Kernel process table.  A process is one CuEx/PoEx image running in a kernel
// thread with its own user address space.  The cooperative scheduler and the
// single-user-space loader serialize ring-3 execution, so wait() blocks by
// yielding until the target thread records its exit status.
namespace cu {
namespace process {

constexpr u32 MAX_PROCESSES = 16;
constexpr u32 MAX_NAME = 64;
constexpr u32 MAX_ARGUMENTS = 512;

enum class State : u32 {
    Unused = 0,
    Running,
    Done,
};

struct Info {
    u32 id;
    u32 pid;
    u32 thread_id;
    State state;
    i32 exit_code;
    const char* name;
};

bool initialize();
bool available();

// Loads `path` and runs it on a new kernel thread.  `arguments` are joined
// with spaces and exposed through the CuSyscall ARGS call.
bool spawn(const char* path, const char* const* arguments, u32 argument_count,
           u32& id);
bool wait(u32 id, i32& status);
bool exit_status(u32 id, i32& status);
bool kill(u32 id);
u32 current_pid();
u32 count();
bool info(u32 index, Info& out);

} // namespace process
} // namespace cu
