#include "net.hpp"

namespace cu {
namespace net {

// The AArch64 port currently has no network device driver. The loopback paths
// in net.cpp remain available for IP/Ping/PingIPv6 and UDP session tests.
void platform_initialize()
{
}

} // namespace net
} // namespace cu
