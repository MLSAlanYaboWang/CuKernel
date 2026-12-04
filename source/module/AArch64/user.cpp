#include "user.hpp"
#include "console.hpp"
#include "types.hpp"

namespace cu {
namespace user {

bool run(const char*)
{
    console::write("run: user mode is not implemented on AArch64\n");
    return false;
}

} // namespace user
} // namespace cu
