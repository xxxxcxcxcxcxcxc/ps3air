/**
 *  Copyright (C) 2011-2012  Juho Vähä-Herttua
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 */

#include <stdlib.h>
#include <string.h>

#include "compat.h"
#include "raop_buffer.h"
#include "raop_rtp.h"

#define NO_FLUSH (-2)
#define MAX_SENDER_BYTES 127

#define METADATA_QUEUE_SIZE 4
#define METADATA_MAX_BYTES (64 * 1024)

struct metadata_update {
    char *data;
    int size;
};

struct raop_rtp_s {
    raop_callbacks_t callbacks;
    raop_buffer_t *buffer;
    uint32_t peer_ip;
    struct sockaddr_in peer_control;
    struct sockaddr_in peer_timing;
    uint16_t local_control, local_timing, local_data;
    int control, timing, data;
    int running;
    thread_handle_t worker;
    mutex_handle_t mutex;

    int flush;
    float volume;
    int volume_changed;
    char sender[MAX_SENDER_BYTES + 1];
    int sender_changed;
    struct metadata_update metadata[METADATA_QUEUE_SIZE];
    unsigned metadata_count;
    int metadata_bytes;
};

static void close_sockets(raop_rtp_t *rtp)
{
    if (rtp->control >= 0)
        closesocket(rtp->control);
    if (rtp->timing >= 0)
        closesocket(rtp->timing);
    if (rtp->data >= 0)
        closesocket(rtp->data);
    rtp->control = rtp->timing = rtp->data = -1;
}

raop_rtp_t *raop_rtp_init(const raop_callbacks_t *callbacks, uint32_t peer,
                          const char *rtpmap, const char *fmtp,
                          const unsigned char *key, const unsigned char *iv)
{
    raop_rtp_t *rtp = calloc(1, sizeof(*rtp));
    if (!rtp)
        return NULL;
    rtp->buffer = raop_buffer_init(rtpmap, fmtp, key, iv);
    if (!rtp->buffer || mutex_init(&rtp->mutex)) {
        raop_buffer_destroy(rtp->buffer);
        free(rtp);
        return NULL;
    }
    rtp->callbacks = *callbacks;
    rtp->peer_ip = peer;
    rtp->control = rtp->timing = rtp->data = -1;
    rtp->flush = NO_FLUSH;
    return rtp;
}

int raop_rtp_setup(raop_rtp_t *rtp, uint16_t *control, uint16_t *timing, uint16_t *data,
                   uint16_t peer_control, uint16_t peer_timing)
{
    if (rtp->data < 0) {
        rtp->local_control = rtp->local_timing = rtp->local_data = 0;
        rtp->control = bound_socket(SOCK_DGRAM, &rtp->local_control);
        rtp->timing = bound_socket(SOCK_DGRAM, &rtp->local_timing);
        rtp->data = bound_socket(SOCK_DGRAM, &rtp->local_data);
        if (rtp->control < 0 || rtp->timing < 0 || rtp->data < 0) {
            close_sockets(rtp);
            return -1;
        }
        ipv4_address(&rtp->peer_control, rtp->peer_ip, peer_control);
        ipv4_address(&rtp->peer_timing, rtp->peer_ip, peer_timing);
    }
    *control = rtp->local_control;
    *timing = rtp->local_timing;
    *data = rtp->local_data;
    return 0;
}

static void write_timestamp(unsigned char *target, uint64_t timestamp)
{
    for (unsigned index = 0; index < 8; index++)
        target[index] = (unsigned char)(timestamp >> (56 - 8 * index));
}

static void send_timing_query(raop_rtp_t *rtp, uint64_t now)
{
    unsigned char packet[32] = { 0x80, 0xd2, 0, 7 };
    write_timestamp(packet + 24, now);
    sendto(rtp->timing, packet, sizeof(packet), MSG_DONTWAIT,
           (struct sockaddr *)&rtp->peer_timing, sizeof(rtp->peer_timing));
}

static int receive_peer(raop_rtp_t *rtp, int fd, unsigned char *packet, size_t capacity,
                        struct sockaddr_in *peer)
{
    socklen_t address_length = sizeof(*peer);
    int bytes = recvfrom(fd, packet, capacity, MSG_DONTWAIT, (struct sockaddr *)peer, &address_length);
    if (bytes < 0 || peer->sin_family != AF_INET || peer->sin_addr.s_addr != rtp->peer_ip)
        return -1;
    return bytes;
}

static void handle_timing(raop_rtp_t *rtp)
{
    struct sockaddr_in peer;
    unsigned char packet[33];
    int bytes = receive_peer(rtp, rtp->timing, packet, sizeof(packet), &peer);
    if (bytes != 32 || (packet[1] & 0x7f) != 0x52)
        return;
    uint64_t now = ntp_now();
    packet[1] = 0xd3;
    memcpy(packet + 8, packet + 24, 8);
    write_timestamp(packet + 16, now);
    write_timestamp(packet + 24, ntp_now());
    sendto(rtp->timing, packet, 32, MSG_DONTWAIT, (struct sockaddr *)&peer, sizeof(peer));
}

static int request_resend(void *opaque, unsigned short sequence, unsigned short count)
{
    raop_rtp_t *rtp = opaque;
    const unsigned char packet[] = { 0x80, 0xd5, 0, 1, sequence >> 8, sequence & 0xff,
                                     count >> 8, count & 0xff };
    return sendto(rtp->control, packet, sizeof(packet), MSG_DONTWAIT,
                  (struct sockaddr *)&rtp->peer_control, sizeof(rtp->peer_control));
}

static int process_events(raop_rtp_t *rtp)
{
    char sender[MAX_SENDER_BYTES + 1];

    MUTEX_LOCK(rtp->mutex);
    if (!rtp->running) {
        MUTEX_UNLOCK(rtp->mutex);
        return 0;
    }
    int flush = rtp->flush;
    rtp->flush = NO_FLUSH;
    float volume = rtp->volume;
    int volume_changed = rtp->volume_changed;
    rtp->volume_changed = 0;
    struct metadata_update metadata[METADATA_QUEUE_SIZE];
    unsigned metadata_count = rtp->metadata_count;
    memcpy(metadata, rtp->metadata, metadata_count * sizeof(metadata[0]));
    rtp->metadata_count = 0;
    rtp->metadata_bytes = 0;
    int sender_changed = rtp->sender_changed;
    rtp->sender_changed = 0;
    memcpy(sender, rtp->sender, sizeof(sender));
    MUTEX_UNLOCK(rtp->mutex);

    void *ctx = rtp->callbacks.ctx;
    if (flush != NO_FLUSH) {
        raop_buffer_flush(rtp->buffer, flush);
        rtp->callbacks.flush(ctx);
    }
    if (volume_changed)
        rtp->callbacks.volume(ctx, volume);
    if (sender_changed && !metadata_count)
        rtp->callbacks.metadata(ctx, NULL, 0, sender);
    for (unsigned i = 0; i < metadata_count; i++) {
        rtp->callbacks.metadata(ctx, metadata[i].data, metadata[i].size,
                                i == 0 && sender_changed ? sender : NULL);
        free(metadata[i].data);
    }
    return 1;
}

static void handle_audio(raop_rtp_t *rtp, int sock, int resend)
{
    unsigned char packet[RAOP_PACKET_LEN + 5];
    struct sockaddr_in peer;
    int bytes = receive_peer(rtp, sock, packet, sizeof(packet), &peer);
    int offset = 0;
    if (resend) {
        if (bytes <= 16 || (packet[1] & 0x7f) != 0x56)
            return;
        offset = 4;
    }
    bytes -= offset;
    if (bytes <= 12 || bytes > RAOP_PACKET_LEN || (packet[offset] & 0xe0) != 0x80 ||
        (packet[offset+1] & 0x7f) != 96)
        return;

    if (raop_buffer_queue(rtp->buffer, packet + offset, (unsigned short)bytes, 1) < 0)
        return;
    int length;
    const void *audio;
    int no_resend = rtp->peer_control.sin_port == 0;
    while ((audio = raop_buffer_dequeue(rtp->buffer, &length, no_resend)) != NULL)
        rtp->callbacks.pcm(rtp->callbacks.ctx, audio, length);
    if (!no_resend)
        raop_buffer_handle_resends(rtp->buffer, request_resend, rtp);
}

THREAD_ENTRY(rtp_worker)
{
    THREAD_ARGUMENT(raop_rtp_t, rtp);
    uint64_t next_timing = 0;
    int max_fd = rtp->data;
    if (rtp->control > max_fd)
        max_fd = rtp->control;
    if (rtp->timing > max_fd)
        max_fd = rtp->timing;

    rtp->callbacks.start(rtp->callbacks.ctx);
    while (process_events(rtp)) {
        if (rtp->peer_timing.sin_port != 0) {
            uint64_t now = ntp_now();
            if (now >= next_timing) {
                send_timing_query(rtp, now);
                next_timing = now + (UINT64_C(3) << 32);
            }
        }
        fd_set readable;
        struct timeval timeout = { .tv_sec = 0, .tv_usec = 10000 };
        FD_ZERO(&readable);
        FD_SET(rtp->data, &readable);
        FD_SET(rtp->control, &readable);
        FD_SET(rtp->timing, &readable);
        int ready = select(max_fd + 1, &readable, NULL, NULL, &timeout);
        if (ready < 0) {
            socket_retry_delay();
            continue;
        }
        if (!ready)
            continue;
        if (FD_ISSET(rtp->control, &readable))
            handle_audio(rtp, rtp->control, 1);
        if (FD_ISSET(rtp->timing, &readable))
            handle_timing(rtp);
        if (FD_ISSET(rtp->data, &readable))
            handle_audio(rtp, rtp->data, 0);
    }
    rtp->callbacks.stop(rtp->callbacks.ctx);
    THREAD_EXIT();
}

int raop_rtp_record(raop_rtp_t *rtp, int sequence)
{
    if (rtp->data < 0)
        return -1;
    if (rtp->running)
        return 0;
    raop_buffer_flush(rtp->buffer, sequence);
    rtp->running = 1;
    if (THREAD_CREATE(rtp->worker, rtp_worker, rtp) == 0)
        return 0;
    rtp->running = 0;
    return -1;
}

void raop_rtp_flush(raop_rtp_t *rtp, int sequence)
{
    MUTEX_LOCK(rtp->mutex);
    rtp->flush = sequence;
    MUTEX_UNLOCK(rtp->mutex);
}

void raop_rtp_set_volume(raop_rtp_t *rtp, float volume)
{
    MUTEX_LOCK(rtp->mutex);
    rtp->volume = volume;
    rtp->volume_changed = 1;
    MUTEX_UNLOCK(rtp->mutex);
}

void raop_rtp_set_metadata(raop_rtp_t *rtp, const char *data, int size)
{
    if (size <= 0 || size > METADATA_MAX_BYTES)
        return;
    char *copy = malloc(size);
    if (!copy)
        return;
    memcpy(copy, data, size);
    MUTEX_LOCK(rtp->mutex);
    /* A partial update can arrive before the previous update was delivered. */
    while (rtp->metadata_count == METADATA_QUEUE_SIZE ||
           rtp->metadata_bytes > METADATA_MAX_BYTES - size) {
        rtp->metadata_bytes -= rtp->metadata[0].size;
        free(rtp->metadata[0].data);
        --rtp->metadata_count;
        memmove(rtp->metadata, rtp->metadata + 1,
                rtp->metadata_count * sizeof(rtp->metadata[0]));
    }
    rtp->metadata[rtp->metadata_count++] = (struct metadata_update){copy, size};
    rtp->metadata_bytes += size;
    MUTEX_UNLOCK(rtp->mutex);
}

void raop_rtp_set_sender(raop_rtp_t *rtp, const char *sender)
{
    size_t bytes = strlen(sender);
    if (bytes > MAX_SENDER_BYTES) {
        bytes = MAX_SENDER_BYTES;
        while (bytes && ((unsigned char)sender[bytes] & 0xc0u) == 0x80u)
            bytes--;
    }
    MUTEX_LOCK(rtp->mutex);
    if (strlen(rtp->sender) != bytes || memcmp(rtp->sender, sender, bytes)) {
        memcpy(rtp->sender, sender, bytes);
        rtp->sender[bytes] = '\0';
        rtp->sender_changed = 1;
    }
    MUTEX_UNLOCK(rtp->mutex);
}

void raop_rtp_destroy(raop_rtp_t *rtp)
{
    if (!rtp)
        return;

    if (rtp->running) {
        MUTEX_LOCK(rtp->mutex);
        rtp->running = 0;
        MUTEX_UNLOCK(rtp->mutex);
        thread_join(rtp->worker);
    }
    close_sockets(rtp);
    MUTEX_DESTROY(rtp->mutex);
    raop_buffer_destroy(rtp->buffer);
    for (unsigned i = 0; i < rtp->metadata_count; i++)
        free(rtp->metadata[i].data);
    free(rtp);
}
