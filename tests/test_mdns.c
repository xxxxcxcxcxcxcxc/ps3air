#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "mdns.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define MDNS_PORT 5353
#define RAOP_PORT 7000
#define PACKET_SIZE 1500

enum {
    TEST_PTR = 1,
    TEST_SRV = 2,
    TEST_TXT = 4,
    TEST_A = 8,
    TEST_ALL_RECORDS = TEST_PTR | TEST_SRV | TEST_TXT | TEST_A
};

static const uint8_t service[] = "\005_raop\004_tcp\005local";
static uint8_t instance[] = "\023DEAD00000000@ps3air\005_raop\004_tcp\005local";
static uint8_t hostname[] = "\023ps3air-dead00000000\005local";
static const uint8_t txt_codec[] = "\004cn=1";
static const uint8_t txt_crypto[] = "\006et=0,1";
static const uint8_t txt_transport[] = "\006tp=UDP";
static const uint8_t txt_metadata[] = "\004md=0";
static const uint8_t loopback[] = {127, 0, 0, 1};

static const uint8_t legacy_query[] = {
    0xba, 0xbe, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
    5, '_', 'R', 'A', 'O', 'P', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0,
    0, 12, 0, 1
};

static unsigned read16(const uint8_t *p)
{
    return (unsigned)p[0] << 8 | p[1];
}

static unsigned read32(const uint8_t *p)
{
    return read16(p) << 16 | read16(p + 2);
}

static int contains(const uint8_t *data, size_t size, const uint8_t *value, size_t length)
{
    for (size_t offset = 0; offset + length <= size; ++offset) {
        if (memcmp(data + offset, value, length) == 0)
            return 1;
    }
    return 0;
}

static size_t dns_name_length(const uint8_t *p, size_t len)
{
    size_t offset = 0;
    while (offset < len) {
        unsigned label = p[offset++];
        if (label == 0)
            return offset;
        assert(label <= 63 && offset + label < len);
        offset += label;
    }
    assert(!"unterminated DNS name");
    return 0;
}

static void check_records(const uint8_t *packet, size_t size, int legacy, int goodbye,
                          unsigned answer_count, unsigned additional_count, unsigned expected)
{
    assert(size > sizeof(legacy_query));
    assert(read16(packet) == (legacy ? 0xbabe : 0));
    assert(read16(packet + 2) == 0x8400);
    assert(read16(packet + 4) == (legacy ? 1U : 0U));
    assert(read16(packet + 6) == answer_count);
    assert(read16(packet + 8) == 0);
    assert(read16(packet + 10) == additional_count);

    size_t offset = 12;
    if (legacy) {
        assert(memcmp(packet + offset, legacy_query + offset, sizeof(legacy_query) - offset) == 0);
        offset = sizeof(legacy_query);
    }

    unsigned seen = 0;
    for (unsigned record = 0; record < answer_count + additional_count; ++record) {
        const uint8_t *owner = packet + offset;
        size_t namelen = dns_name_length(owner, size - offset);
        offset += namelen;
        assert(size - offset >= 10);
        unsigned type = read16(packet + offset);
        assert(read16(packet + offset + 2) == ((legacy || type == 12) ? 1U : 0x8001U));
        unsigned ttl = read32(packet + offset + 4);
        if (goodbye)
            assert(ttl == 0);
        else if (legacy)
            assert(ttl > 0 && ttl <= 10);
        else
            assert(ttl >= 120);
        unsigned len = read16(packet + offset + 8);
        offset += 10;
        assert(size - offset >= len);

        const uint8_t *data = packet + offset;
        switch (type) {
        case 12:
            assert(namelen == sizeof(service) && memcmp(owner, service, namelen) == 0);
            assert(len == sizeof(instance) && memcmp(data, instance, len) == 0);
            seen |= TEST_PTR;
            break;
        case 33:
            assert(namelen == sizeof(instance) && memcmp(owner, instance, namelen) == 0);
            assert(len == 6 + sizeof(hostname) && read32(data) == 0);
            assert(read16(data + 4) == RAOP_PORT);
            assert(memcmp(data + 6, hostname, sizeof(hostname)) == 0);
            seen |= TEST_SRV;
            break;
        case 16:
            assert(namelen == sizeof(instance) && memcmp(owner, instance, namelen) == 0);
            assert(contains(data, len, txt_codec, sizeof(txt_codec) - 1));
            assert(contains(data, len, txt_crypto, sizeof(txt_crypto) - 1));
            assert(contains(data, len, txt_transport, sizeof(txt_transport) - 1));
            assert(contains(data, len, txt_metadata, sizeof(txt_metadata) - 1));
            seen |= TEST_TXT;
            break;
        case 1:
            assert(namelen == sizeof(hostname) && memcmp(owner, hostname, namelen) == 0);
            assert(len == sizeof(loopback) && memcmp(data, loopback, len) == 0);
            seen |= TEST_A;
            break;
        default:
            assert(!"unexpected DNS record type");
        }
        offset += len;
    }
    assert(seen == expected && offset == size);
}

static int open_client(int listen_for_multicast, struct sockaddr_in *group)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(fd >= 0);
    struct timeval timeout = {0, 50000};
    assert(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    struct in_addr iface;
    memcpy(&iface.s_addr, loopback, sizeof(loopback));
    assert(setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface)) == 0);

    memset(group, 0, sizeof(*group));
    group->sin_family = AF_INET;
    group->sin_port = htons(MDNS_PORT);
    assert(inet_pton(AF_INET, "224.0.0.251", &group->sin_addr) == 1);
    if (listen_for_multicast) {
        int one = 1;
        assert(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) == 0);
#ifdef SO_REUSEPORT
        assert(setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one)) == 0);
#endif
        struct sockaddr_in any = *group;
        any.sin_addr.s_addr = htonl(INADDR_ANY);
        assert(bind(fd, (const struct sockaddr *)&any, sizeof(any)) == 0);
        struct ip_mreq membership = {group->sin_addr, iface};
        assert(setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)) == 0);
    }
    return fd;
}

static size_t receive_records(int fd, uint8_t packet[PACKET_SIZE])
{
    for (int i = 0; i < 8; ++i) {
        ssize_t bytes = recv(fd, packet, PACKET_SIZE, 0);
        if (bytes < 0)
            return 0;
        if (bytes >= 12 && (packet[2] & 0x80) &&
            contains(packet, (size_t)bytes, instance, sizeof(instance)))
            return (size_t)bytes;
    }
    return 0;
}

static size_t poll_for_records(struct ps3air_mdns *mdns, uint64_t now_ms, int fd,
                               uint8_t packet[PACKET_SIZE])
{
    for (int i = 0; i < 5; ++i) {
        ps3air_mdns_poll(mdns, now_ms);
        size_t bytes = receive_records(fd, packet);
        if (bytes > 0)
            return bytes;
    }
    return 0;
}

int main(void)
{
    unsigned pid = (unsigned)getpid();
    uint8_t mac[] = {0xde, 0xad, (uint8_t)(pid >> 24), (uint8_t)(pid >> 16),
                     (uint8_t)(pid >> 8), (uint8_t)pid};
    char suffix[9];
    assert(snprintf(suffix, sizeof(suffix), "%08X", pid) == 8);
    memcpy(instance + 5, suffix, 8);
    assert(snprintf(suffix, sizeof(suffix), "%08x", pid) == 8);
    memcpy(hostname + 12, suffix, 8);

    struct sockaddr_in group;
    int multicast = open_client(1, &group);
    int unicast = open_client(0, &group);
    uint8_t packet[PACKET_SIZE];
    struct ps3air_mdns mdns;
    ps3air_mdns_init(&mdns);
    assert(ps3air_mdns_start(&mdns, loopback, mac, RAOP_PORT, 0) == 0);
    check_records(packet, receive_records(multicast, packet), 0, 0, 4, 0, TEST_ALL_RECORDS);

    ps3air_mdns_poll(&mdns, 999);
    assert(receive_records(multicast, packet) == 0);
    ps3air_mdns_poll(&mdns, 1000);
    check_records(packet, receive_records(multicast, packet), 0, 0, 4, 0, TEST_ALL_RECORDS);

    assert(sendto(unicast, legacy_query, sizeof(legacy_query), 0,
                  (const struct sockaddr *)&group, sizeof(group)) == sizeof(legacy_query));
    check_records(packet, poll_for_records(&mdns, 1500, unicast, packet), 1, 0, 1, 3, TEST_ALL_RECORDS);

    uint8_t multicast_query[12 + sizeof(instance) + 4] = {0, 0, 0, 0, 0, 1};
    memcpy(multicast_query + 12, instance, sizeof(instance));
    multicast_query[sizeof(multicast_query) - 3] = 33;
    multicast_query[sizeof(multicast_query) - 1] = 1;
    assert(sendto(multicast, multicast_query, sizeof(multicast_query), 0,
                  (const struct sockaddr *)&group, sizeof(group)) == sizeof(multicast_query));
    check_records(packet, poll_for_records(&mdns, 2500, multicast, packet), 0, 0, 1, 1, TEST_SRV | TEST_A);

    uint8_t known_query[sizeof(multicast_query) + 2 + 10 + 28];
    memcpy(known_query, multicast_query, sizeof(multicast_query));
    known_query[7] = 1;
    uint8_t *answer = known_query + sizeof(multicast_query);
    const uint8_t answer_header[] = {0xc0, 0x0c, 0, 33, 0, 1, 0, 0, 0, 120, 0, 28,
                                     0, 0, 0, 0, RAOP_PORT >> 8, RAOP_PORT & 0xff};
    memcpy(answer, answer_header, sizeof(answer_header));
    memcpy(answer + sizeof(answer_header), hostname, 20);
    /* The question's local label begins 31 bytes after the DNS header. */
    answer[38] = 0xc0;
    answer[39] = 12 + 31;
    assert(sendto(multicast, known_query, sizeof(known_query), 0,
                  (const struct sockaddr *)&group, sizeof(group)) == sizeof(known_query));
    assert(poll_for_records(&mdns, 3500, multicast, packet) == 0);

    answer[9] = 1;
    assert(sendto(multicast, known_query, sizeof(known_query), 0,
                  (const struct sockaddr *)&group, sizeof(group)) == sizeof(known_query));
    check_records(packet, poll_for_records(&mdns, 4500, multicast, packet), 0, 0, 1, 1, TEST_SRV | TEST_A);

    ps3air_mdns_stop(&mdns);
    check_records(packet, receive_records(multicast, packet), 0, 1, 4, 0, TEST_ALL_RECORDS);
    ps3air_mdns_poll(&mdns, 5000);
    assert(receive_records(multicast, packet) == 0);
    assert(close(unicast) == 0);
    assert(close(multicast) == 0);
    puts("mDNS tests passed");
    return 0;
}
