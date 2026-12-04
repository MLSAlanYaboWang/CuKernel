#include "console.hpp"
#include "lib.hpp"
#include "net.hpp"
#include "thread.hpp"
#include "timer.hpp"
#include "types.hpp"

namespace cu {
namespace net {

namespace {

constexpr u32 ARP_CACHE_SIZE = 8;
constexpr u32 NEIGHBOR_CACHE_SIZE = 8;
constexpr u32 UDP_QUEUE_DEPTH = 4;
constexpr usize UDP_DATAGRAM_SIZE = 256;
constexpr usize MAX_FRAME = 1514;
constexpr u32 DEFAULT_IP = 0x0A00020FU;      // 10.0.2.15
constexpr u32 DEFAULT_MASK = 0xFFFFFF00U;    // /24
constexpr u32 DEFAULT_GATEWAY = 0x0A000202U; // 10.0.2.2
constexpr u32 BROADCAST_IP = 0xFFFFFFFFU;
constexpr u16 ETH_ARP = 0x0806;
constexpr u16 ETH_IPV4 = 0x0800;
constexpr u16 ETH_IPV6 = 0x86DD;
constexpr u8 PROTO_ICMP = 1;
constexpr u8 PROTO_UDP = 17;

struct ArpEntry {
    bool used;
    u32 address;
    u8 mac[6];
    u64 stamp;
};

struct NeighborEntry {
    bool used;
    u8 address[16];
    u8 mac[6];
    u64 stamp;
};

struct Datagram {
    u8 data[UDP_DATAGRAM_SIZE];
    usize length;
};

struct Connection {
    bool used;
    int id;
    u32 remote_ip;
    u16 remote_port;
    u16 local_port;
    u32 sent;
    u32 received;
    u32 dropped;
    Datagram queue[UDP_QUEUE_DEPTH];
    u32 head;
    u32 tail;
};

struct PingState {
    bool busy;
    u32 id;
    u16 sequence;
    bool replied;
    u32 rtt_ms;
    u64 sent_tick;
};

Link* g_links[MAX_LINKS];
u32 g_link_count = 0;
u32 g_ip = 0;
u32 g_mask = 0;
u32 g_gateway = 0;
bool g_configured = false;
u8 g_ipv6[16];
bool g_ipv6_ready = false;
Statistics g_statistics{};
ArpEntry g_arp[ARP_CACHE_SIZE];
NeighborEntry g_neighbors[NEIGHBOR_CACHE_SIZE];
Connection g_connections[MAX_CONNECTIONS];
int g_next_connection_id = 1;
PingState g_ping{};
u32 g_ping_id = 1;
u16 g_ip_identification = 1;

u16 load_be16(const u8* data)
{
    return static_cast<u16>(static_cast<u16>(data[0]) << 8 | data[1]);
}

u32 load_be32(const u8* data)
{
    return (static_cast<u32>(data[0]) << 24) |
           (static_cast<u32>(data[1]) << 16) |
           (static_cast<u32>(data[2]) << 8) | static_cast<u32>(data[3]);
}

void store_be16(u8* data, u16 value)
{
    data[0] = static_cast<u8>(value >> 8);
    data[1] = static_cast<u8>(value & 0xFF);
}

void store_be32(u8* data, u32 value)
{
    data[0] = static_cast<u8>(value >> 24);
    data[1] = static_cast<u8>((value >> 16) & 0xFF);
    data[2] = static_cast<u8>((value >> 8) & 0xFF);
    data[3] = static_cast<u8>(value & 0xFF);
}

u16 checksum(const u8* data, usize bytes)
{
    u32 sum = 0;
    usize index = 0;
    while (index + 1 < bytes) {
        sum += static_cast<u32>(load_be16(data + index));
        index += 2;
    }
    if (index < bytes) {
        sum += static_cast<u32>(data[index]) << 8;
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return static_cast<u16>(~sum);
}

bool is_loopback(u32 address)
{
    return (address & 0xFF000000U) == 0x7F000000U;
}

bool addresses_equal(const u8* left, const u8* right)
{
    return memcmp(left, right, 16) == 0;
}

bool ipv6_is_loopback(const u8* address)
{
    for (usize index = 0; index < 15; ++index) {
        if (address[index] != 0) {
            return false;
        }
    }
    return address[15] == 1;
}

void compute_link_local()
{
    for (usize index = 0; index < 16; ++index) {
        g_ipv6[index] = 0;
    }
    g_ipv6[0] = 0xFE;
    g_ipv6[1] = 0x80;
    if (g_link_count == 0) {
        g_ipv6_ready = false;
        return;
    }
    const Link* device = g_links[0];
    u8 mac[6];
    memcpy(mac, device->mac, 6);
    mac[0] = static_cast<u8>(mac[0] ^ 0x02);
    g_ipv6[8] = mac[0];
    g_ipv6[9] = mac[1];
    g_ipv6[10] = mac[2];
    g_ipv6[11] = 0xFF;
    g_ipv6[12] = 0xFE;
    g_ipv6[13] = mac[3];
    g_ipv6[14] = mac[4];
    g_ipv6[15] = mac[5];
    g_ipv6_ready = true;
}

u32 next_hop(u32 address)
{
    if ((address & g_mask) == (g_ip & g_mask)) {
        return address;
    }
    return g_gateway;
}

ArpEntry* find_arp(u32 address)
{
    for (u32 index = 0; index < ARP_CACHE_SIZE; ++index) {
        if (g_arp[index].used && g_arp[index].address == address) {
            return &g_arp[index];
        }
    }
    return nullptr;
}

void learn_arp(u32 address, const u8* mac)
{
    ArpEntry* entry = find_arp(address);
    if (entry == nullptr) {
        for (u32 index = 0; index < ARP_CACHE_SIZE; ++index) {
            if (!g_arp[index].used) {
                entry = &g_arp[index];
                break;
            }
        }
    }
    if (entry == nullptr) {
        entry = &g_arp[0];
    }
    entry->used = true;
    entry->address = address;
    memcpy(entry->mac, mac, 6);
    entry->stamp = timer::ticks();
}

NeighborEntry* find_neighbor(const u8* address)
{
    for (u32 index = 0; index < NEIGHBOR_CACHE_SIZE; ++index) {
        if (g_neighbors[index].used &&
            addresses_equal(g_neighbors[index].address, address)) {
            return &g_neighbors[index];
        }
    }
    return nullptr;
}

void learn_neighbor(const u8* address, const u8* mac)
{
    NeighborEntry* entry = find_neighbor(address);
    if (entry == nullptr) {
        for (u32 index = 0; index < NEIGHBOR_CACHE_SIZE; ++index) {
            if (!g_neighbors[index].used) {
                entry = &g_neighbors[index];
                break;
            }
        }
    }
    if (entry == nullptr) {
        entry = &g_neighbors[0];
    }
    entry->used = true;
    memcpy(entry->address, address, 16);
    memcpy(entry->mac, mac, 6);
    entry->stamp = timer::ticks();
}

bool send_frame(const u8* destination, u16 type, const u8* payload,
                usize bytes)
{
    if (g_link_count == 0 || bytes + 14 > MAX_FRAME) {
        return false;
    }
    Link* device = g_links[0];
    if (!device->up) {
        return false;
    }
    u8 frame[MAX_FRAME];
    memcpy(frame, destination, 6);
    memcpy(frame + 6, device->mac, 6);
    store_be16(frame + 12, type);
    if (bytes != 0) {
        memcpy(frame + 14, payload, bytes);
    }
    const usize total = bytes + 14;
    if (!device->transmit(device, frame, total)) {
        return false;
    }
    ++g_statistics.tx_frames;
    g_statistics.tx_bytes += total;
    return true;
}

bool send_ipv4(u32 destination, const u8* destination_mac, u8 protocol,
               const u8* payload, usize bytes)
{
    if (bytes + 20 > 1500) {
        return false;
    }
    u8 packet[1500];
    packet[0] = 0x45;
    packet[1] = 0;
    store_be16(packet + 2, static_cast<u16>(20 + bytes));
    store_be16(packet + 4, g_ip_identification++);
    store_be16(packet + 6, 0);
    packet[8] = 64;
    packet[9] = protocol;
    store_be16(packet + 10, 0);
    store_be32(packet + 12, g_ip);
    store_be32(packet + 16, destination);
    if (bytes != 0) {
        memcpy(packet + 20, payload, bytes);
    }
    store_be16(packet + 10, checksum(packet, 20));
    return send_frame(destination_mac, ETH_IPV4, packet, 20 + bytes);
}

bool send_arp_request(u32 address)
{
    u8 request[28];
    store_be16(request, 1);
    store_be16(request + 2, ETH_IPV4);
    request[4] = 6;
    request[5] = 4;
    store_be16(request + 6, 1);
    const u8* mac = local_mac();
    memcpy(request + 8, mac != nullptr ? mac : g_links[0]->mac, 6);
    store_be32(request + 14, g_ip);
    memset(request + 18, 0, 6);
    store_be32(request + 24, address);
    const u8 broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    return send_frame(broadcast, ETH_ARP, request, sizeof(request));
}

void send_arp_reply(u32 destination, const u8* destination_mac)
{
    u8 reply[28];
    store_be16(reply, 1);
    store_be16(reply + 2, ETH_IPV4);
    reply[4] = 6;
    reply[5] = 4;
    store_be16(reply + 6, 2);
    memcpy(reply + 8, g_links[0]->mac, 6);
    store_be32(reply + 14, g_ip);
    memcpy(reply + 18, destination_mac, 6);
    store_be32(reply + 24, destination);
    send_frame(destination_mac, ETH_ARP, reply, sizeof(reply));
}

bool resolve_ipv4(u32 address, u8 mac[6], u32 timeout_ticks)
{
    ArpEntry* entry = find_arp(address);
    if (entry != nullptr) {
        memcpy(mac, entry->mac, 6);
        return true;
    }
    if (address == g_ip) {
        memcpy(mac, g_links[0]->mac, 6);
        return true;
    }
    if (g_link_count == 0) {
        return false;
    }
    if (!send_arp_request(address)) {
        return false;
    }
    const u64 deadline = timer::ticks() + timeout_ticks;
    while (timer::ticks() < deadline) {
        poll();
        if (g_ping.busy) {
            thread::yield();
        } else {
            thread::sleep_ticks(1);
        }
        entry = find_arp(address);
        if (entry != nullptr) {
            memcpy(mac, entry->mac, 6);
            return true;
        }
    }
    return false;
}

bool send_icmp_echo(u32 destination, const u8* mac, u16 sequence)
{
    u8 packet[8 + 32];
    packet[0] = 8;
    packet[1] = 0;
    store_be16(packet + 2, 0);
    store_be16(packet + 4, static_cast<u16>(g_ping.id));
    store_be16(packet + 6, sequence);
    for (usize index = 0; index < 32; ++index) {
        packet[8 + index] = static_cast<u8>('a' + (index % 26));
    }
    store_be16(packet + 2, checksum(packet, sizeof(packet)));
    return send_ipv4(destination, mac, PROTO_ICMP, packet, sizeof(packet));
}

bool send_icmpv6(const u8* destination, const u8* mac, u8 type, u8 code,
                 const u8* body, usize bytes)
{
    u8 packet[8 + 128];
    if (bytes + 8 > sizeof(packet)) {
        return false;
    }
    packet[0] = type;
    packet[1] = code;
    store_be16(packet + 2, 0);
    if (bytes != 0) {
        memcpy(packet + 8, body, bytes);
    }
    const usize total = 8 + bytes;

    // ICMPv6 pseudo-header: source, destination, length, zeros, next header.
    u8 pseudo[40 + 8 + 128];
    memcpy(pseudo, g_ipv6, 16);
    memcpy(pseudo + 16, destination, 16);
    store_be32(pseudo + 32, static_cast<u32>(total));
    pseudo[36] = 0;
    pseudo[37] = 0;
    pseudo[38] = 0;
    pseudo[39] = 58;
    memcpy(pseudo + 40, packet, total);
    store_be16(packet + 2, checksum(pseudo, 40 + total));

    u8 header[40];
    header[0] = 0x60;
    header[1] = 0;
    header[2] = 0;
    header[3] = 0;
    store_be16(header + 4, static_cast<u16>(total));
    header[6] = 58;
    header[7] = 64;
    memcpy(header + 8, g_ipv6, 16);
    memcpy(header + 24, destination, 16);

    u8 frame[40 + 8 + 128];
    memcpy(frame, header, 40);
    memcpy(frame + 40, packet, total);
    return send_frame(mac, ETH_IPV6, frame, 40 + total);
}

bool send_neighbor_solicitation(const u8* target)
{
    u8 destination[16] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xFF,
                          0, 0, 0};
    destination[13] = target[13];
    destination[14] = target[14];
    destination[15] = target[15];
    u8 mac[6] = {0x33, 0x33, 0xFF, target[13], target[14], target[15]};

    u8 body[4 + 16 + 8];
    memset(body, 0, sizeof(body));
    memcpy(body + 4, target, 16);
    body[20] = 1; // source link-layer address
    body[21] = 1;
    memcpy(body + 22, g_links[0]->mac, 6);
    return send_icmpv6(destination, mac, 135, 0, body, sizeof(body));
}

void send_neighbor_advertisement(const u8* destination, const u8* mac,
                                 const u8* target)
{
    u8 body[4 + 16 + 8];
    memset(body, 0, sizeof(body));
    body[0] = 0x60; // solicited and override
    memcpy(body + 4, target, 16);
    body[20] = 2; // target link-layer address
    body[21] = 1;
    memcpy(body + 22, g_links[0]->mac, 6);
    send_icmpv6(destination, mac, 136, 0, body, sizeof(body));
}

bool resolve_ipv6(const u8* address, u8 mac[6], u32 timeout_ticks)
{
    if (ipv6_is_loopback(address)) {
        return false;
    }
    NeighborEntry* entry = find_neighbor(address);
    if (entry != nullptr) {
        memcpy(mac, entry->mac, 6);
        return true;
    }
    if (g_link_count == 0 || !g_ipv6_ready) {
        return false;
    }
    if (!send_neighbor_solicitation(address)) {
        return false;
    }
    const u64 deadline = timer::ticks() + timeout_ticks;
    while (timer::ticks() < deadline) {
        poll();
        entry = find_neighbor(address);
        if (entry != nullptr) {
            memcpy(mac, entry->mac, 6);
            return true;
        }
        if (g_ping.busy) {
            thread::yield();
        } else {
            thread::sleep_ticks(1);
        }
    }
    return false;
}

void handle_arp(const u8* frame, usize bytes)
{
    if (bytes < 14 + 28) {
        return;
    }
    const u8* request = frame + 14;
    if (load_be16(request) != 1 || load_be16(request + 2) != ETH_IPV4 ||
        request[4] != 6 || request[5] != 4) {
        return;
    }
    const u16 operation = load_be16(request + 6);
    const u8* sender_mac = request + 8;
    const u32 sender_ip = load_be32(request + 14);
    const u32 target_ip = load_be32(request + 24);
    learn_arp(sender_ip, sender_mac);
    if (operation == 1 && target_ip == g_ip) {
        send_arp_reply(sender_ip, sender_mac);
    }
}

void handle_icmp(u32 source, const u8* payload, usize bytes)
{
    if (bytes < 8) {
        return;
    }
    const u8 type = payload[0];
    console::printf("[net] icmp type=%u code=%u bytes=%u\n",
                    static_cast<unsigned int>(type),
                    static_cast<unsigned int>(payload[1]),
                    static_cast<unsigned int>(bytes));
    if (type == 8) {
        u8 reply[8 + 64];
        const usize length = bytes > sizeof(reply) ? sizeof(reply) : bytes;
        memcpy(reply, payload, length);
        reply[0] = 0;
        store_be16(reply + 2, 0);
        store_be16(reply + 2, checksum(reply, length));
        u8 mac[6];
        if (resolve_ipv4(source, mac, 100)) {
            send_ipv4(source, mac, PROTO_ICMP, reply, length);
        }
        return;
    }
    if (type == 0 && g_ping.busy) {
        const u16 id = load_be16(payload + 4);
        const u16 sequence = load_be16(payload + 6);
        if (id == static_cast<u16>(g_ping.id) &&
            sequence == g_ping.sequence) {
            g_ping.replied = true;
            const u64 frequency = timer::frequency();
            const u64 elapsed = timer::ticks() - g_ping.sent_tick;
            g_ping.rtt_ms =
                frequency == 0 ? 0
                               : static_cast<u32>((elapsed * 1000) / frequency);
        }
    }
}

void handle_udp(u32 source, const u8* payload, usize bytes)
{
    if (bytes < 8) {
        return;
    }
    const u16 source_port = load_be16(payload);
    const u16 destination_port = load_be16(payload + 2);
    const usize length = load_be16(payload + 4);
    if (length < 8 || length > bytes) {
        return;
    }
    const u8* data = payload + 8;
    const usize data_bytes = length - 8;
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        Connection& connection = g_connections[index];
        if (!connection.used || connection.remote_ip != source ||
            connection.remote_port != source_port ||
            connection.local_port != destination_port) {
            continue;
        }
        const u32 next = (connection.tail + 1) % UDP_QUEUE_DEPTH;
        if (next == connection.head) {
            ++connection.dropped;
            return;
        }
        Datagram& datagram = connection.queue[connection.tail];
        datagram.length = data_bytes > UDP_DATAGRAM_SIZE
                              ? UDP_DATAGRAM_SIZE
                              : data_bytes;
        memcpy(datagram.data, data, datagram.length);
        connection.tail = next;
        ++connection.received;
        return;
    }
}

void handle_ipv4(const u8* frame, usize bytes)
{
    if (bytes < 14 + 20) {
        return;
    }
    const u8* packet = frame + 14;
    const usize available = bytes - 14;
    if ((packet[0] >> 4) != 4) {
        return;
    }
    const usize header = static_cast<usize>(packet[0] & 0x0F) * 4;
    if (header < 20 || header > available) {
        return;
    }
    const usize total = load_be16(packet + 2);
    if (total < header || total > available) {
        return;
    }
    const u16 original = load_be16(packet + 10);
    store_be16(const_cast<u8*>(packet) + 10, 0);
    const u16 computed = checksum(packet, header);
    store_be16(const_cast<u8*>(packet) + 10, original);
    if (original != computed) {
        return;
    }
    const u32 destination = load_be32(packet + 16);
    if (destination != g_ip && destination != BROADCAST_IP) {
        return;
    }
    const u32 source = load_be32(packet + 12);
    const u8 protocol = packet[9];
    const u8* payload = packet + header;
    const usize payload_bytes = total - header;
    if (protocol == PROTO_ICMP) {
        handle_icmp(source, payload, payload_bytes);
    } else if (protocol == PROTO_UDP) {
        handle_udp(source, payload, payload_bytes);
    }
}

void handle_icmpv6(const u8* source, const u8* destination,
                   const u8* payload, usize bytes)
{
    if (bytes < 4) {
        return;
    }
    const u8 type = payload[0];
    if (type == 135 && bytes >= 24) {
        const u8* target = payload + 8;
        if (!addresses_equal(target, g_ipv6)) {
            return;
        }
        u8 mac[6];
        memcpy(mac, g_links[0]->mac, 6);
        u8 reply_source[16];
        memcpy(reply_source, source, 16);
        send_neighbor_advertisement(reply_source, mac, target);
        return;
    }
    if (type == 136 && bytes >= 24) {
        const u8* target = payload + 8;
        u8 mac[6];
        if (bytes >= 32 && payload[24] == 2) {
            memcpy(mac, payload + 26, 6);
        } else {
            memcpy(mac, g_links[0]->mac, 6);
        }
        learn_neighbor(target, mac);
        (void)destination;
        return;
    }
    if (type == 128 && bytes >= 8) {
        u8 reply[8 + 64];
        const usize length = bytes > sizeof(reply) ? sizeof(reply) : bytes;
        memcpy(reply, payload, length);
        reply[0] = 129;
        u8 mac[6];
        if (resolve_ipv6(source, mac, 100)) {
            send_icmpv6(source, mac, 129, 0, reply + 8, length - 8);
        }
        return;
    }
    if (type == 129 && g_ping.busy) {
        if (bytes >= 8) {
            g_ping.replied = true;
            const u64 frequency = timer::frequency();
            const u64 elapsed = timer::ticks() - g_ping.sent_tick;
            g_ping.rtt_ms =
                frequency == 0 ? 0
                               : static_cast<u32>((elapsed * 1000) / frequency);
        }
    }
}

void handle_ipv6(const u8* frame, usize bytes)
{
    if (bytes < 14 + 40) {
        return;
    }
    const u8* packet = frame + 14;
    if ((packet[0] >> 4) != 6) {
        return;
    }
    const usize payload_length = load_be16(packet + 4);
    if (14 + 40 + payload_length > bytes) {
        return;
    }
    const u8 next_header = packet[6];
    const u8* source = packet + 8;
    const u8* destination = packet + 24;
    if (!addresses_equal(destination, g_ipv6) &&
        !ipv6_is_loopback(destination)) {
        return;
    }
    if (next_header == 58) {
        handle_icmpv6(source, destination, packet + 40, payload_length);
    }
}

void handle_frame(const u8* frame, usize bytes)
{
    if (bytes < 14) {
        return;
    }
    const u16 type = load_be16(frame + 12);
    if (type == ETH_ARP) {
        handle_arp(frame, bytes);
    } else if (type == ETH_IPV4) {
        handle_ipv4(frame, bytes);
    } else if (type == ETH_IPV6) {
        handle_ipv6(frame, bytes);
    }
}

} // namespace

// Implemented by the architecture support file.
void platform_initialize();

bool initialize()
{
    g_link_count = 0;
    g_ip = 0;
    g_mask = 0;
    g_gateway = 0;
    g_configured = false;
    g_ipv6_ready = false;
    g_statistics = Statistics{};
    for (u32 index = 0; index < ARP_CACHE_SIZE; ++index) {
        g_arp[index] = ArpEntry{};
    }
    for (u32 index = 0; index < NEIGHBOR_CACHE_SIZE; ++index) {
        g_neighbors[index] = NeighborEntry{};
    }
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        g_connections[index] = Connection{};
    }
    g_ping = PingState{};
    g_next_connection_id = 1;
    g_ping_id = 1;
    g_ip_identification = 1;
    platform_initialize();
    return true;
}

bool register_link(Link* device)
{
    if (device == nullptr || g_link_count >= MAX_LINKS) {
        return false;
    }
    g_links[g_link_count++] = device;
    if (!g_configured) {
        g_ip = DEFAULT_IP;
        g_mask = DEFAULT_MASK;
        g_gateway = DEFAULT_GATEWAY;
        g_configured = true;
    }
    compute_link_local();
    return true;
}

u32 link_count()
{
    return g_link_count;
}

Link* link(u32 index)
{
    if (index >= g_link_count) {
        return nullptr;
    }
    return g_links[index];
}

void poll()
{
    for (u32 index = 0; index < g_link_count; ++index) {
        Link* device = g_links[index];
        if (device == nullptr || !device->up || device->receive == nullptr) {
            continue;
        }
        for (u32 frame_index = 0; frame_index < 8; ++frame_index) {
            u8 frame[MAX_FRAME];
            const usize bytes = device->receive(device, frame, sizeof(frame));
            if (bytes == 0) {
                break;
            }
            ++g_statistics.rx_frames;
            g_statistics.rx_bytes += bytes;
            handle_frame(frame, bytes);
        }
    }
}

Statistics statistics()
{
    return g_statistics;
}

bool has_network_device()
{
    return g_link_count != 0;
}

u32 local_ipv4()
{
    return g_ip;
}

u32 netmask_ipv4()
{
    return g_mask;
}

u32 gateway_ipv4()
{
    return g_gateway;
}

const u8* local_mac()
{
    if (g_link_count == 0) {
        return nullptr;
    }
    return g_links[0]->mac;
}

const char* device_name()
{
    if (g_link_count == 0) {
        return "none";
    }
    return g_links[0]->name;
}

bool set_ipv4(u32 address, u32 netmask, u32 gateway)
{
    g_ip = address;
    g_mask = netmask;
    g_gateway = gateway;
    g_configured = address != 0;
    return g_configured;
}

bool local_ipv6(u8 address[16])
{
    if (!g_ipv6_ready) {
        return false;
    }
    memcpy(address, g_ipv6, 16);
    return true;
}

namespace {

bool parse_octet(const char*& cursor, u32& value)
{
    value = 0;
    u32 digits = 0;
    while (*cursor >= '0' && *cursor <= '9') {
        value = value * 10 + static_cast<u32>(*cursor - '0');
        if (value > 255) {
            return false;
        }
        ++cursor;
        ++digits;
    }
    return digits != 0;
}

u32 hex_value(char value)
{
    if (value >= '0' && value <= '9') {
        return static_cast<u32>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<u32>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<u32>(value - 'A' + 10);
    }
    return 0xFFFFFFFFU;
}

void append_uint(char* output, usize capacity, usize& position, u32 value)
{
    char digits[12];
    u32 count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0);
    while (count != 0 && position + 1 < capacity) {
        output[position++] = digits[--count];
    }
    output[position < capacity ? position : capacity - 1] = '\0';
}

void append_group(char* output, usize capacity, usize& position, u32 value)
{
    const char* text = "0123456789abcdef";
    char digits[4];
    u32 count = 0;
    if (value == 0) {
        if (position + 1 < capacity) {
            output[position++] = '0';
        }
        output[position < capacity ? position : capacity - 1] = '\0';
        return;
    }
    while (value != 0 && count < 4) {
        digits[count++] = text[value & 0xF];
        value >>= 4;
    }
    while (count != 0 && position + 1 < capacity) {
        output[position++] = digits[--count];
    }
    output[position < capacity ? position : capacity - 1] = '\0';
}

} // namespace

bool parse_ipv4(const char* text, u32& address)
{
    if (text == nullptr) {
        return false;
    }
    const char* cursor = text;
    u32 parts[4];
    for (u32 index = 0; index < 4; ++index) {
        if (!parse_octet(cursor, parts[index])) {
            return false;
        }
        if (index != 3) {
            if (*cursor != '.') {
                return false;
            }
            ++cursor;
        }
    }
    if (*cursor != '\0') {
        return false;
    }
    address = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return true;
}

void format_ipv4(u32 address, char* output, usize capacity)
{
    if (output == nullptr || capacity == 0) {
        return;
    }
    usize position = 0;
    for (u32 index = 0; index < 4; ++index) {
        append_uint(output, capacity, position,
                    (address >> (24 - index * 8)) & 0xFF);
        if (index != 3 && position + 1 < capacity) {
            output[position++] = '.';
            output[position] = '\0';
        }
    }
}

bool parse_ipv6(const char* text, u8 address[16])
{
    if (text == nullptr) {
        return false;
    }
    u8 temporary[16] = {0};
    u32 count = 0;
    int compression = -1;
    const char* cursor = text;

    if (*cursor == ':') {
        if (cursor[1] != ':') {
            return false;
        }
        compression = 0;
        cursor += 2;
    }

    while (*cursor != '\0') {
        if (count >= 16) {
            return false;
        }
        u32 value = 0;
        u32 digits = 0;
        for (;;) {
            const u32 digit = hex_value(*cursor);
            if (digit == 0xFFFFFFFFU) {
                break;
            }
            value = value * 16 + digit;
            if (value > 0xFFFF) {
                return false;
            }
            ++cursor;
            ++digits;
        }
        if (digits == 0) {
            return false;
        }
        temporary[count++] = static_cast<u8>(value >> 8);
        temporary[count++] = static_cast<u8>(value & 0xFF);
        if (*cursor == '\0') {
            break;
        }
        if (*cursor != ':') {
            return false;
        }
        ++cursor;
        if (*cursor == ':') {
            if (compression >= 0) {
                return false;
            }
            compression = static_cast<int>(count);
            ++cursor;
            if (*cursor == '\0') {
                break;
            }
        } else if (*cursor == '\0') {
            return false;
        }
    }

    if (compression < 0) {
        if (count != 16) {
            return false;
        }
        memcpy(address, temporary, 16);
        return true;
    }
    if (count > 16) {
        return false;
    }
    const u32 tail = count - static_cast<u32>(compression);
    const u32 zeros = 16 - count;
    for (u32 index = 0; index < static_cast<u32>(compression); ++index) {
        address[index] = temporary[index];
    }
    for (u32 index = 0; index < zeros; ++index) {
        address[static_cast<u32>(compression) + index] = 0;
    }
    for (u32 index = 0; index < tail; ++index) {
        address[static_cast<u32>(compression) + zeros + index] =
            temporary[static_cast<u32>(compression) + index];
    }
    return true;
}

void format_ipv6(const u8 address[16], char* output, usize capacity)
{
    if (output == nullptr || capacity == 0) {
        return;
    }
    u16 groups[8];
    for (u32 index = 0; index < 8; ++index) {
        groups[index] = static_cast<u16>(
            (static_cast<u16>(address[index * 2]) << 8) |
            address[index * 2 + 1]);
    }

    int best_start = -1;
    int best_length = 0;
    for (int index = 0; index < 8; ++index) {
        if (groups[index] != 0) {
            continue;
        }
        int length = 0;
        while (index + length < 8 && groups[index + length] == 0) {
            ++length;
        }
        if (length > best_length) {
            best_length = length;
            best_start = index;
        }
        index += length - 1;
    }
    if (best_length < 2) {
        best_start = -1;
        best_length = 0;
    }

    usize position = 0;
    u32 index = 0;
    while (index < 8) {
        if (best_start >= 0 && static_cast<int>(index) == best_start) {
            if (position + 1 < capacity) {
                output[position++] = ':';
            }
            if (position + 1 < capacity) {
                output[position++] = ':';
            }
            index += static_cast<u32>(best_length);
            continue;
        }
        if (position != 0 && (position < capacity && output[position - 1] != ':')) {
            if (position + 1 < capacity) {
                output[position++] = ':';
            }
        }
        append_group(output, capacity, position, groups[index]);
        ++index;
    }
    output[position < capacity ? position : capacity - 1] = '\0';
}

bool ping_ipv4(u32 address, u32 count, u32 timeout_ms, PingCallback callback,
               void* context, PingStats& stats)
{
    stats = PingStats{};
    if (count == 0) {
        return false;
    }
    if (is_loopback(address)) {
        for (u32 sequence = 0; sequence < count; ++sequence) {
            ++stats.sent;
            ++stats.received;
            if (callback != nullptr) {
                callback(context, sequence, 0, true);
            }
        }
        return true;
    }
    if (g_link_count == 0 || !g_configured) {
        return false;
    }

    u8 mac[6];
    if (!resolve_ipv4(next_hop(address), mac, 200)) {
        return false;
    }

    while (g_ping.busy) {
        thread::yield();
    }
    g_ping.busy = true;
    g_ping.id = g_ping_id++;

    const u64 frequency = timer::frequency();
    u64 timeout_ticks =
        frequency == 0 ? 10
                       : (static_cast<u64>(timeout_ms) * frequency) / 1000;
    if (timeout_ticks == 0) {
        timeout_ticks = 1;
    }
    stats.min_ms = 0xFFFFFFFFU;

    for (u32 sequence = 0; sequence < count; ++sequence) {
        g_ping.sequence = static_cast<u16>(sequence);
        g_ping.replied = false;
        g_ping.sent_tick = timer::ticks();
        if (!send_icmp_echo(address, mac, static_cast<u16>(sequence))) {
            break;
        }
        ++stats.sent;

        const u64 deadline = timer::ticks() + timeout_ticks;
        while (timer::ticks() < deadline) {
            poll();
            if (g_ping.replied) {
                break;
            }
            thread::sleep_ticks(1);
        }

        if (g_ping.replied) {
            ++stats.received;
            stats.total_ms += g_ping.rtt_ms;
            if (g_ping.rtt_ms < stats.min_ms) {
                stats.min_ms = g_ping.rtt_ms;
            }
            if (g_ping.rtt_ms > stats.max_ms) {
                stats.max_ms = g_ping.rtt_ms;
            }
            if (callback != nullptr) {
                callback(context, sequence, g_ping.rtt_ms, true);
            }
        } else if (callback != nullptr) {
            callback(context, sequence, 0, false);
        }
        if (sequence + 1 < count) {
            thread::sleep_ticks(frequency == 0 ? 1 : frequency / 10);
        }
    }

    g_ping.busy = false;
    if (stats.received == 0) {
        stats.min_ms = 0;
    }
    return stats.received != 0;
}

bool ping_ipv6(const u8 address[16], u32 count, u32 timeout_ms,
               PingCallback callback, void* context, PingStats& stats)
{
    stats = PingStats{};
    if (count == 0) {
        return false;
    }
    if (ipv6_is_loopback(address)) {
        for (u32 sequence = 0; sequence < count; ++sequence) {
            ++stats.sent;
            ++stats.received;
            if (callback != nullptr) {
                callback(context, sequence, 0, true);
            }
        }
        return true;
    }
    if (g_link_count == 0 || !g_ipv6_ready) {
        return false;
    }

    u8 mac[6];
    if (!resolve_ipv6(address, mac, 200)) {
        return false;
    }

    while (g_ping.busy) {
        thread::yield();
    }
    g_ping.busy = true;
    g_ping.id = g_ping_id++;

    const u64 frequency = timer::frequency();
    u64 timeout_ticks =
        frequency == 0 ? 10
                       : (static_cast<u64>(timeout_ms) * frequency) / 1000;
    if (timeout_ticks == 0) {
        timeout_ticks = 1;
    }
    stats.min_ms = 0xFFFFFFFFU;

    for (u32 sequence = 0; sequence < count; ++sequence) {
        g_ping.sequence = static_cast<u16>(sequence);
        g_ping.replied = false;
        g_ping.sent_tick = timer::ticks();

        u8 body[4 + 32];
        store_be16(body, static_cast<u16>(g_ping.id));
        store_be16(body + 2, static_cast<u16>(sequence));
        for (usize index = 0; index < 32; ++index) {
            body[4 + index] = static_cast<u8>('a' + (index % 26));
        }
        if (!send_icmpv6(address, mac, 128, 0, body, sizeof(body))) {
            break;
        }
        ++stats.sent;

        const u64 deadline = timer::ticks() + timeout_ticks;
        while (timer::ticks() < deadline) {
            poll();
            if (g_ping.replied) {
                break;
            }
            thread::sleep_ticks(1);
        }

        if (g_ping.replied) {
            ++stats.received;
            stats.total_ms += g_ping.rtt_ms;
            if (g_ping.rtt_ms < stats.min_ms) {
                stats.min_ms = g_ping.rtt_ms;
            }
            if (g_ping.rtt_ms > stats.max_ms) {
                stats.max_ms = g_ping.rtt_ms;
            }
            if (callback != nullptr) {
                callback(context, sequence, g_ping.rtt_ms, true);
            }
        } else if (callback != nullptr) {
            callback(context, sequence, 0, false);
        }
        if (sequence + 1 < count) {
            thread::sleep_ticks(frequency == 0 ? 1 : frequency / 10);
        }
    }

    g_ping.busy = false;
    if (stats.received == 0) {
        stats.min_ms = 0;
    }
    return stats.received != 0;
}

int create_connection(u32 remote_ip, u16 remote_port)
{
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        if (g_connections[index].used) {
            continue;
        }
        Connection& connection = g_connections[index];
        connection = Connection{};
        connection.used = true;
        connection.id = g_next_connection_id++;
        connection.remote_ip = remote_ip;
        connection.remote_port = remote_port;
        connection.local_port =
            static_cast<u16>(49152 + (connection.id % 16000));
        return connection.id;
    }
    return 0;
}

bool destroy_connection(int id)
{
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        if (g_connections[index].used && g_connections[index].id == id) {
            g_connections[index] = Connection{};
            return true;
        }
    }
    return false;
}

bool send_connection(int id, const void* data, usize bytes)
{
    if (bytes > 1400) {
        return false;
    }
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        Connection& connection = g_connections[index];
        if (!connection.used || connection.id != id) {
            continue;
        }
        if (is_loopback(connection.remote_ip)) {
            ++connection.sent;
            return true;
        }
        u8 mac[6];
        if (!resolve_ipv4(next_hop(connection.remote_ip), mac, 200)) {
            return false;
        }
        u8 packet[8 + 1400];
        store_be16(packet, connection.local_port);
        store_be16(packet + 2, connection.remote_port);
        store_be16(packet + 4, static_cast<u16>(8 + bytes));
        store_be16(packet + 6, 0);
        if (bytes != 0) {
            memcpy(packet + 8, data, bytes);
        }
        if (!send_ipv4(connection.remote_ip, mac, PROTO_UDP, packet,
                       8 + bytes)) {
            return false;
        }
        ++connection.sent;
        return true;
    }
    return false;
}

usize receive_connection(int id, void* data, usize capacity)
{
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        Connection& connection = g_connections[index];
        if (!connection.used || connection.id != id) {
            continue;
        }
        if (connection.head == connection.tail || data == nullptr) {
            return 0;
        }
        Datagram& datagram = connection.queue[connection.head];
        usize copied = datagram.length;
        if (copied > capacity) {
            copied = capacity;
        }
        memcpy(data, datagram.data, copied);
        connection.head = (connection.head + 1) % UDP_QUEUE_DEPTH;
        return copied;
    }
    return 0;
}

bool connection_info(int id, ConnectionInfo& out)
{
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        const Connection& connection = g_connections[index];
        if (!connection.used || connection.id != id) {
            continue;
        }
        out.id = connection.id;
        out.remote_ip = connection.remote_ip;
        out.remote_port = connection.remote_port;
        out.local_port = connection.local_port;
        out.sent = connection.sent;
        out.received = connection.received;
        out.dropped = connection.dropped;
        out.used = true;
        return true;
    }
    return false;
}

bool connection_at(u32 index, ConnectionInfo& out)
{
    if (index >= MAX_CONNECTIONS || !g_connections[index].used) {
        return false;
    }
    const Connection& connection = g_connections[index];
    out.id = connection.id;
    out.remote_ip = connection.remote_ip;
    out.remote_port = connection.remote_port;
    out.local_port = connection.local_port;
    out.sent = connection.sent;
    out.received = connection.received;
    out.dropped = connection.dropped;
    out.used = true;
    return true;
}

u32 connection_count()
{
    u32 count = 0;
    for (u32 index = 0; index < MAX_CONNECTIONS; ++index) {
        if (g_connections[index].used) {
            ++count;
        }
    }
    return count;
}

} // namespace net
} // namespace cu
