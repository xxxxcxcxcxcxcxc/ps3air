#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include "mdns.h"

#include <stddef.h>
#include <string.h>

#if defined(PS3AIR_PS3) || defined(__CELLOS_LV2__)
#include <net/net.h>
#define udp_socket netSocket
#define udp_close netClose
#define udp_bind netBind
#define udp_setsockopt netSetSockOpt
#define udp_sendto netSendTo
#define udp_recvfrom netRecvFrom
#else
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#define udp_socket socket
#define udp_close close
#define udp_bind bind
#define udp_setsockopt setsockopt
#define udp_sendto sendto
#define udp_recvfrom recvfrom
#endif

#define MDNS_PORT 5353
#define DNS_HEADER_LEN 12
#define DNS_NAME_LEN 255
#define DNS_REPLY_LEN 1232
#define DNS_QUERY_LEN 1500
#define MAX_PACKETS_PER_POLL 8

enum {
    DNS_A = 1,
    DNS_PTR = 12,
    DNS_TXT = 16,
    DNS_SRV = 33,
    DNS_ANY = 255,
    DNS_IN = 1,
    DNS_CLASS_FLAG = 0x8000
};

enum {
    RECORD_PTR = 1,
    RECORD_SRV = 2,
    RECORD_TXT = 4,
    RECORD_A = 8,
    RECORD_ENUM = 16,
    RECORD_RAOP = RECORD_PTR | RECORD_SRV | RECORD_TXT | RECORD_A
};

static const uint8_t multicast_ip[] = {224, 0, 0, 251};
static const uint8_t service_name[] = "\005_raop\004_tcp\005local";
static const uint8_t enumeration_name[] = "\011_services\007_dns-sd\004_udp\005local";
static const uint8_t local_name[] = "\005local";
static const uint8_t raop_txt[] =
    "\011txtvers=1\004ch=2\004cn=1\006et=0,1\004ek=1\007da=true\010sr=44100"
    "\005ss=16\010pw=false\006tp=UDP\004md=0\010vn=65537\010vs=105.1\011am=ps3air\006sf=0x4";

struct dns_name {
    uint8_t bytes[DNS_NAME_LEN];
    size_t length;
};

struct dns_query {
    unsigned answers;
    unsigned known;
    unsigned has_multicast_question;
    size_t questions_end;
};

struct dns_writer {
    uint8_t data[DNS_REPLY_LEN];
    size_t length;
};

struct dns_record {
    unsigned mask;
    uint16_t type;
    uint32_t ttl;
};

static const struct dns_record records[] = {
    {RECORD_PTR, DNS_PTR, 4500},
    {RECORD_SRV, DNS_SRV, 120},
    {RECORD_TXT, DNS_TXT, 4500},
    {RECORD_A, DNS_A, 120},
    {RECORD_ENUM, DNS_PTR, 4500}
};

static uint16_t read16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] << 8 | data[1]);
}

static uint32_t read32(const uint8_t *data)
{
    return (uint32_t)read16(data) << 16 | read16(data + 2);
}

static void write16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
}

static void write32(uint8_t *data, uint32_t value)
{
    write16(data, (uint16_t)(value >> 16));
    write16(data + 2, (uint16_t)value);
}

static uint8_t ascii_lower(uint8_t value)
{
    return value >= 'A' && value <= 'Z' ? (uint8_t)(value + ('a' - 'A')) : value;
}

/* DNS pointers refer to earlier bytes. Bound both the expanded size and pointer hops. */
static int read_name(struct dns_name *name, const uint8_t *data, size_t len, size_t *offset)
{
    size_t cursor = *offset;
    unsigned hops = 0;
    name->length = 0;
    while (cursor < len) {
        unsigned label = data[cursor++];
        if ((label & 0xc0) == 0xc0) {
            if (cursor >= len || hops == 16)
                return -1;
            size_t target = ((label & 0x3f) << 8) | data[cursor];
            if (target < DNS_HEADER_LEN || target >= cursor - 1)
                return -1;
            if (hops++ == 0)
                *offset = cursor + 1;
            cursor = target;
            continue;
        }
        if (label > 63 || cursor + label > len || name->length + label + 1 > sizeof(name->bytes))
            return -1;
        name->bytes[name->length++] = (uint8_t)label;
        memcpy(name->bytes + name->length, data + cursor, label);
        name->length += label;
        cursor += label;
        if (label == 0) {
            if (hops == 0)
                *offset = cursor;
            return 0;
        }
    }
    return -1;
}

static int name_matches(const struct dns_name *name, const uint8_t *expected, size_t length)
{
    if (name->length != length)
        return 0;
    for (size_t i = 0; i < length; ++i) {
        if (ascii_lower(name->bytes[i]) != ascii_lower(expected[i]))
            return 0;
    }
    return 1;
}

static const uint8_t *record_owner(const struct ps3air_mdns *mdns, unsigned mask, size_t *length)
{
    switch (mask) {
    case RECORD_PTR:
        *length = sizeof(service_name);
        return service_name;
    case RECORD_ENUM:
        *length = sizeof(enumeration_name);
        return enumeration_name;
    case RECORD_A:
        *length = sizeof(mdns->hostname);
        return mdns->hostname;
    default:
        *length = sizeof(mdns->instance);
        return mdns->instance;
    }
}

static unsigned matching_records(const struct ps3air_mdns *mdns, const struct dns_name *name,
                                 uint16_t type)
{
    unsigned mask = 0;
    for (size_t i = 0; i < sizeof(records) / sizeof(records[0]); ++i) {
        const struct dns_record *record = &records[i];
        if (type == record->type || type == DNS_ANY) {
            size_t length;
            const uint8_t *owner = record_owner(mdns, record->mask, &length);
            if (name_matches(name, owner, length))
                mask |= record->mask;
        }
    }
    return mask;
}

static size_t record_data(const struct ps3air_mdns *mdns, unsigned mask, uint8_t *data)
{
    switch (mask) {
    case RECORD_PTR:
        memcpy(data, mdns->instance, sizeof(mdns->instance));
        return sizeof(mdns->instance);
    case RECORD_ENUM:
        memcpy(data, service_name, sizeof(service_name));
        return sizeof(service_name);
    case RECORD_SRV:
        memset(data, 0, 4);
        write16(data + 4, mdns->port);
        memcpy(data + 6, mdns->hostname, sizeof(mdns->hostname));
        return 6 + sizeof(mdns->hostname);
    case RECORD_TXT:
        memcpy(data, raop_txt, sizeof(raop_txt) - 1);
        return sizeof(raop_txt) - 1;
    default:
        memcpy(data, mdns->ipv4, sizeof(mdns->ipv4));
        return sizeof(mdns->ipv4);
    }
}

static int known_data_matches(const struct ps3air_mdns *mdns, const struct dns_record *record,
                              const uint8_t *data, size_t len, size_t start, size_t end)
{
    uint8_t expected[DNS_NAME_LEN];
    size_t expected_len = record_data(mdns, record->mask, expected);
    if (record->type == DNS_SRV) {
        if (end - start < 6 || memcmp(data + start, expected, 6) != 0)
            return 0;
        start += 6;
        expected_len -= 6;
    }
    if (record->type == DNS_PTR || record->type == DNS_SRV) {
        struct dns_name name;
        size_t offset = start;
        const uint8_t *expected_name = expected + (record->type == DNS_SRV ? 6 : 0);
        return read_name(&name, data, len, &offset) == 0 && offset == end &&
               name_matches(&name, expected_name, expected_len);
    }
    return end - start == expected_len && memcmp(data + start, expected, expected_len) == 0;
}

static int parse_query(const struct ps3air_mdns *mdns, struct dns_query *query,
                       const uint8_t *data, size_t len, int legacy)
{
    if (len < DNS_HEADER_LEN || (read16(data + 2) & 0xf800) != 0)
        return -1;

    struct dns_name name;
    size_t offset = DNS_HEADER_LEN;
    memset(query, 0, sizeof(*query));
    unsigned questions = read16(data + 4);
    for (unsigned i = 0; i < questions; ++i) {
        if (read_name(&name, data, len, &offset) < 0 || len - offset < 4)
            return -1;
        uint16_t type = read16(data + offset);
        uint16_t class = read16(data + offset + 2);
        offset += 4;
        if ((class & 0x7fff) == DNS_IN || (class & 0x7fff) == DNS_ANY) {
            unsigned matches = matching_records(mdns, &name, type);
            query->answers |= matches;
            if (matches != 0 && !(class & DNS_CLASS_FLAG))
                query->has_multicast_question = 1;
        }
    }
    query->questions_end = offset;
    if (legacy || !query->answers)
        return 0;

    unsigned known_answers = read16(data + 6);
    for (unsigned i = 0; i < known_answers; ++i) {
        if (read_name(&name, data, len, &offset) < 0 || len - offset < 10)
            return -1;
        uint16_t type = read16(data + offset);
        uint16_t class = read16(data + offset + 2);
        uint32_t ttl = read32(data + offset + 4);
        uint16_t rdata_len = read16(data + offset + 8);
        offset += 10;
        if (len - offset < rdata_len)
            return -1;
        if ((class & 0x7fff) == DNS_IN) {
            unsigned mask = matching_records(mdns, &name, type);
            for (size_t j = 0; j < sizeof(records) / sizeof(records[0]); ++j) {
                const struct dns_record *record = &records[j];
                if ((mask & record->mask) && ttl >= record->ttl / 2 &&
                    known_data_matches(mdns, record, data, len, offset, offset + rdata_len))
                    query->known |= record->mask;
            }
        }
        offset += rdata_len;
    }
    return 0;
}

static int append_record(struct dns_writer *writer, const struct ps3air_mdns *mdns,
                         const struct dns_record *record, int goodbye, int legacy)
{
    uint8_t data[DNS_NAME_LEN];
    size_t owner_len;
    const uint8_t *owner = record_owner(mdns, record->mask, &owner_len);
    size_t data_len = record_data(mdns, record->mask, data);
    if (owner_len + 10 + data_len > sizeof(writer->data) - writer->length)
        return -1;

    uint8_t *out = writer->data + writer->length;
    memcpy(out, owner, owner_len);
    out += owner_len;
    write16(out, record->type);
    write16(out + 2, (record->type == DNS_PTR || legacy) ? DNS_IN : DNS_IN | DNS_CLASS_FLAG);
    uint32_t ttl = legacy ? 10 : record->ttl;
    write32(out + 4, goodbye ? 0 : ttl);
    write16(out + 8, (uint16_t)data_len);
    memcpy(out + 10, data, data_len);
    writer->length += owner_len + 10 + data_len;
    return 0;
}

static void set_address(struct sockaddr_in *address, const uint8_t ipv4[4], uint16_t port)
{
    memset(address, 0, sizeof(*address));
#if defined(__APPLE__) || defined(PS3AIR_PS3) || defined(__CELLOS_LV2__)
    address->sin_len = sizeof(*address);
#endif
    address->sin_family = AF_INET;
    write16((uint8_t *)&address->sin_port, port);
    if (ipv4 != NULL)
        memcpy(&address->sin_addr.s_addr, ipv4, 4);
}

static void send_response(const struct ps3air_mdns *mdns, unsigned answers, unsigned additional,
                          int goodbye, const struct sockaddr_in *unicast,
                          const uint8_t *legacy_query, size_t questions_end)
{
    struct dns_writer writer;
    memset(writer.data, 0, DNS_HEADER_LEN);
    writer.length = DNS_HEADER_LEN;
    write16(writer.data + 2, 0x8400);
    if (legacy_query != NULL) {
        if (questions_end > sizeof(writer.data))
            return;
        memcpy(writer.data, legacy_query, 2);
        memcpy(writer.data + 4, legacy_query + 4, 2);
        memcpy(writer.data + DNS_HEADER_LEN, legacy_query + DNS_HEADER_LEN,
               questions_end - DNS_HEADER_LEN);
        writer.length = questions_end;
    }

    /* Serialize answer RRs first, followed by any service resolution records. */
    unsigned masks[] = {answers, additional & ~answers};
    for (size_t section = 0; section < sizeof(masks) / sizeof(masks[0]); ++section) {
        unsigned count = 0;
        for (size_t i = 0; i < sizeof(records) / sizeof(records[0]); ++i) {
            if (masks[section] & records[i].mask) {
                if (append_record(&writer, mdns, &records[i], goodbye, legacy_query != NULL) < 0)
                    return;
                ++count;
            }
        }
        write16(writer.data + (section == 0 ? 6 : 10), (uint16_t)count);
    }

    struct sockaddr_in multicast;
    if (unicast == NULL) {
        set_address(&multicast, multicast_ip, MDNS_PORT);
        unicast = &multicast;
    }
    (void)udp_sendto(mdns->socket_fd, writer.data, writer.length, 0,
                     (const struct sockaddr *)unicast, sizeof(*unicast));
}

static int configure_socket(int fd, const uint8_t ipv4[4])
{
    int one = 1;
    int unicast_ttl = 255;
    unsigned char multicast_ttl = 255;
    struct sockaddr_in any;
    struct ip_mreq membership;
    set_address(&any, NULL, MDNS_PORT);
    memcpy(&membership.imr_multiaddr.s_addr, multicast_ip, 4);
    memcpy(&membership.imr_interface.s_addr, ipv4, 4);

#if defined(PS3AIR_PS3) || defined(__CELLOS_LV2__)
    if (udp_setsockopt(fd, SOL_SOCKET, SO_NBIO, &one, sizeof(one)) < 0)
        return -1;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
#endif
    if (udp_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0)
        return -1;
#ifdef SO_REUSEPORT
    (void)udp_setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    if (udp_bind(fd, (const struct sockaddr *)&any, sizeof(any)) < 0 ||
        udp_setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)) < 0 ||
        udp_setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &membership.imr_interface,
                       sizeof(membership.imr_interface)) < 0 ||
        udp_setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &multicast_ttl, sizeof(multicast_ttl)) < 0 ||
        udp_setsockopt(fd, IPPROTO_IP, IP_TTL, &unicast_ttl, sizeof(unicast_ttl)) < 0)
        return -1;
    return 0;
}

static void set_names(struct ps3air_mdns *mdns, const uint8_t mac[6])
{
    static const uint8_t hex[] = "0123456789ABCDEF";
    uint8_t identifier[12];
    for (size_t i = 0; i < 6; ++i) {
        identifier[2 * i] = hex[mac[i] >> 4];
        identifier[2 * i + 1] = hex[mac[i] & 0xf];
    }

    mdns->instance[0] = 19;
    memcpy(mdns->instance + 1, identifier, sizeof(identifier));
    memcpy(mdns->instance + 13, "@ps3air", 7);
    memcpy(mdns->instance + 20, service_name, sizeof(service_name));

    mdns->hostname[0] = 19;
    memcpy(mdns->hostname + 1, "ps3air-", 7);
    for (size_t i = 0; i < sizeof(identifier); ++i)
        mdns->hostname[8 + i] = ascii_lower(identifier[i]);
    memcpy(mdns->hostname + 20, local_name, sizeof(local_name));
}

void ps3air_mdns_init(struct ps3air_mdns *mdns)
{
    memset(mdns, 0, sizeof(*mdns));
    mdns->socket_fd = -1;
}

int ps3air_mdns_start(struct ps3air_mdns *mdns, const uint8_t ipv4[4],
                     const uint8_t mac[6], uint16_t port, uint64_t now_ms)
{
    ps3air_mdns_stop(mdns);
    if (ipv4[0] == 0 || ipv4[0] >= 224 || port == 0)
        return -1;

    int fd = udp_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0)
        return -1;
    if (configure_socket(fd, ipv4) < 0) {
        (void)udp_close(fd);
        return -1;
    }

    mdns->socket_fd = fd;
    mdns->port = port;
    memcpy(mdns->ipv4, ipv4, sizeof(mdns->ipv4));
    set_names(mdns, mac);
    send_response(mdns, RECORD_RAOP, 0, 0, NULL, NULL, 0);
    mdns->last_announce_ms = now_ms;
    mdns->next_announce_ms = now_ms + 1000;
    mdns->announce_pending = 1;
    return 0;
}

void ps3air_mdns_poll(struct ps3air_mdns *mdns, uint64_t now_ms)
{
    if (mdns->socket_fd < 0)
        return;
    if (mdns->announce_pending && now_ms >= mdns->next_announce_ms) {
        send_response(mdns, RECORD_RAOP, 0, 0, NULL, NULL, 0);
        mdns->last_announce_ms = now_ms;
        mdns->announce_pending = 0;
    }

    unsigned multicast_answers = 0;
    unsigned multicast_additional = 0;
    for (unsigned i = 0; i < MAX_PACKETS_PER_POLL; ++i) {
        uint8_t data[DNS_QUERY_LEN + 1];
        struct sockaddr_in source;
        socklen_t source_len = sizeof(source);
        ssize_t bytes = udp_recvfrom(mdns->socket_fd, data, sizeof(data), 0,
                                     (struct sockaddr *)&source, &source_len);
        if (bytes < 0)
            break;
        if (bytes > DNS_QUERY_LEN || source_len < sizeof(source) || source.sin_family != AF_INET)
            continue;

        int legacy = read16((const uint8_t *)&source.sin_port) != MDNS_PORT;
        struct dns_query query;
        if (parse_query(mdns, &query, data, (size_t)bytes, legacy) < 0)
            continue;
        unsigned answers = query.answers & ~query.known;
        if (answers == 0)
            continue;

        unsigned additional = 0;
        if (answers & RECORD_PTR)
            additional |= RECORD_SRV | RECORD_TXT | RECORD_A;
        if (answers & RECORD_SRV)
            additional |= RECORD_A;
        additional &= ~query.known;

        /* QU requests can use the recent announcement to keep peer caches current. */
        if (legacy || (!query.has_multicast_question && now_ms - mdns->last_announce_ms < 30000)) {
            send_response(mdns, answers, additional, 0, &source,
                          legacy ? data : NULL, query.questions_end);
        } else {
            multicast_answers |= answers;
            multicast_additional |= additional;
        }
    }

    if (multicast_answers != 0)
        send_response(mdns, multicast_answers, multicast_additional, 0, NULL, NULL, 0);
}

void ps3air_mdns_stop(struct ps3air_mdns *mdns)
{
    if (mdns->socket_fd < 0)
        return;
    send_response(mdns, RECORD_RAOP, 0, 1, NULL, NULL, 0);
    (void)udp_close(mdns->socket_fd);
    mdns->socket_fd = -1;
    mdns->announce_pending = 0;
}
