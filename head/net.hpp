#pragma once

#include "types.hpp"

// A small IPv4/IPv6 stack with ARP, ICMP, ICMPv6 neighbor discovery, and UDP
// datagram "connections". There is no TCP yet; CreateConnect establishes a
// UDP session. Drivers register a Link and call net::poll() from the shell.
namespace cu {
namespace net {

constexpr u32 MAX_LINKS = 4;
constexpr u32 MAX_CONNECTIONS = 8;

struct Link {
    char name[12];
    u8 mac[6];
    u32 mtu;
    bool up;
    void* context;
    bool (*transmit)(Link*, const void*, usize);
    // Returns the number of bytes of one received frame, or 0.
    usize (*receive)(Link*, void*, usize);
};

struct Statistics {
    u64 rx_frames;
    u64 tx_frames;
    u64 rx_bytes;
    u64 tx_bytes;
};

struct ConnectionInfo {
    int id;
    u32 remote_ip;
    u16 remote_port;
    u16 local_port;
    u32 sent;
    u32 received;
    u32 dropped;
    bool used;
};

struct PingStats {
    u32 sent;
    u32 received;
    u32 min_ms;
    u32 max_ms;
    u32 total_ms;
};

// Called once for every echo attempt. `reply` is false on timeout.
using PingCallback = void (*)(void*, u32 sequence, u32 rtt_ms, bool reply);

bool initialize();
bool register_link(Link*);
u32 link_count();
Link* link(u32 index);
void poll();
Statistics statistics();

// Local configuration. Addresses are host-order 32-bit values.
bool has_network_device();
u32 local_ipv4();
u32 netmask_ipv4();
u32 gateway_ipv4();
const u8* local_mac();
const char* device_name();
bool set_ipv4(u32 address, u32 netmask, u32 gateway);
bool local_ipv6(u8 address[16]);

bool parse_ipv4(const char*, u32&);
void format_ipv4(u32, char*, usize);
bool parse_ipv6(const char*, u8 address[16]);
void format_ipv6(const u8 address[16], char*, usize);

bool ping_ipv4(u32 address, u32 count, u32 timeout_ms, PingCallback,
               void* context, PingStats& stats);
bool ping_ipv6(const u8 address[16], u32 count, u32 timeout_ms,
               PingCallback, void* context, PingStats& stats);

int create_connection(u32 remote_ip, u16 remote_port);
bool destroy_connection(int id);
bool send_connection(int id, const void*, usize);
usize receive_connection(int id, void*, usize);
bool connection_info(int id, ConnectionInfo&);
bool connection_at(u32 index, ConnectionInfo&);
u32 connection_count();

} // namespace net
} // namespace cu
