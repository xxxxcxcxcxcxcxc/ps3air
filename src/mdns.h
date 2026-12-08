#ifndef PS3AIR_MDNS_H
#define PS3AIR_MDNS_H

#include <stdint.h>

struct ps3air_mdns {
    int socket_fd;
    uint64_t next_announce_ms;
    uint64_t last_announce_ms;
    uint8_t ipv4[4];
    uint8_t instance[38];
    uint8_t hostname[27];
    uint16_t port;
    int announce_pending;
};

void ps3air_mdns_init(struct ps3air_mdns *mdns);

/* Pass the active interface's address and MAC as octets, and port in host order. */
int ps3air_mdns_start(struct ps3air_mdns *mdns, const uint8_t ipv4[4],
                     const uint8_t mac[6], uint16_t port, uint64_t now_ms);

/* Call from the supervisor with a monotonic clock. Each poll is nonblocking. */
void ps3air_mdns_poll(struct ps3air_mdns *mdns, uint64_t now_ms);
void ps3air_mdns_stop(struct ps3air_mdns *mdns);

#endif
