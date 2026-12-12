#include "user.hpp"
#include "console.hpp"
#include "types.hpp"

namespace cu {
namespace user {

bool run_image(const u8*, usize)
{
    console::write("run: user mode is not implemented on AArch64 yet\n");
    return false;
}

bool run(const char*)
{
    console::write("run: user mode is not implemented on AArch64\n");
    return false;
}

} // namespace user
} // namespace cu
