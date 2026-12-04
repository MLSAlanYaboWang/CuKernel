#include "module.hpp"

#include "console.hpp"

namespace cu {
namespace module {

// The AArch64 CuKM loader lands with the AArch64 module window in B1.  Keep
// the shared shell/API surface buildable in the meantime.
bool initialize()
{
    console::write("[warn] CuKM loader is not implemented for AArch64 yet\n");
    return true;
}

u32 count()
{
    return 0;
}

const Info* info(u32)
{
    return nullptr;
}

void list()
{
    console::write("loaded modules: 0\n");
}

} // namespace module
} // namespace cu
