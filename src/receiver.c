#include "receiver.h"

#include <stdlib.h>
#include <string.h>

#include "airport_key.h"
#include "raop.h"

#define TEXT_CAPACITY 128
#define DMAP_MAX_DEPTH 4

struct receiver {
    raop_t *raop;
    receiver_callbacks_t callbacks;
    void *ctx;
    uint16_t port;
};

static void stream_start(void *opaque)
{
    receiver_t *receiver = opaque;
    if (receiver->callbacks.stream_start)
        receiver->callbacks.stream_start(receiver->ctx);
}

static void stream_stop(void *opaque)
{
    receiver_t *receiver = opaque;
    if (receiver->callbacks.stream_stop)
        receiver->callbacks.stream_stop(receiver->ctx);
}

static void stream_flush(void *opaque)
{
    receiver_t *receiver = opaque;
    if (receiver->callbacks.stream_flush)
        receiver->callbacks.stream_flush(receiver->ctx);
}

static void stream_pcm(void *opaque, const void *data, int bytes)
{
    receiver_t *receiver = opaque;
    if (receiver->callbacks.pcm)
        receiver->callbacks.pcm(receiver->ctx, data, (size_t)bytes / (2 * sizeof(int16_t)));
}

static void stream_volume(void *opaque, float value)
{
    receiver_t *receiver = opaque;
    if (receiver->callbacks.volume)
        receiver->callbacks.volume(receiver->ctx, value);
}

struct track {
    char title[TEXT_CAPACITY];
    char artist[TEXT_CAPACITY];
    int has_title;
    int has_artist;
};

static void copy_text(char *target, const uint8_t *data, size_t length)
{
    size_t count = length < TEXT_CAPACITY ? length : TEXT_CAPACITY - 1;
    size_t index;
    if (count < length) {
        while (count && (data[count] & 0xc0u) == 0x80u)
            count--;
    }
    for (index = 0; index < count && data[index]; index++) {
        uint8_t byte = data[index];
        target[index] = byte < 0x20 || byte == 0x7f ? ' ' : (char)byte;
    }
    target[index] = '\0';
}

static int decode_dmap(struct track *track, const uint8_t *data, size_t length, unsigned depth)
{
    while (length >= 8) {
        size_t field_length = (uint32_t)data[4] << 24 | (uint32_t)data[5] << 16 |
                              (uint32_t)data[6] << 8 | data[7];
        const uint8_t *value = data + 8;
        if (field_length > length - 8)
            return 0;
        if (!memcmp(data, "minm", 4)) {
            copy_text(track->title, value, field_length);
            track->has_title = 1;
        } else if (!memcmp(data, "asar", 4)) {
            copy_text(track->artist, value, field_length);
            track->has_artist = 1;
        } else if (depth < DMAP_MAX_DEPTH &&
                   (!memcmp(data, "mlit", 4) || !memcmp(data, "mlcl", 4) || !memcmp(data, "mdcl", 4))) {
            if (!decode_dmap(track, value, field_length, depth + 1))
                return 0;
        }
        data = value + field_length;
        length -= 8 + field_length;
    }
    return length == 0;
}

static void stream_metadata(void *opaque, const void *data, int bytes, const char *sender)
{
    receiver_t *receiver = opaque;
    struct track track = {0};
    char name[TEXT_CAPACITY];

    if (!receiver->callbacks.metadata || !decode_dmap(&track, data, (size_t)bytes, 0))
        return;
    if (sender)
        copy_text(name, (const uint8_t *)sender, strlen(sender));
    if (track.has_title || track.has_artist || sender) {
        receiver->callbacks.metadata(receiver->ctx, track.has_title ? track.title : NULL,
                                     track.has_artist ? track.artist : NULL, sender ? name : NULL);
    }
}

receiver_t *receiver_start(uint16_t port, const uint8_t mac[6],
                           const receiver_callbacks_t *callbacks, void *ctx)
{
    if (!mac || !callbacks)
        return NULL;

    receiver_t *receiver = calloc(1, sizeof(*receiver));
    if (!receiver)
        return NULL;

    receiver->callbacks = *callbacks;
    receiver->ctx = ctx;
    receiver->port = port;
    const raop_callbacks_t handler = {
        .ctx = receiver,
        .start = stream_start,
        .stop = stream_stop,
        .flush = stream_flush,
        .pcm = stream_pcm,
        .volume = stream_volume,
        .metadata = stream_metadata,
    };

    receiver->raop = raop_init(&handler, airport_private_key);
    if (!receiver->raop || raop_start(receiver->raop, &receiver->port, mac) < 0) {
        receiver_stop(receiver);
        return NULL;
    }
    return receiver;
}

uint16_t receiver_port(const receiver_t *receiver)
{
    return receiver ? receiver->port : 0;
}

void receiver_stop(receiver_t *receiver)
{
    if (receiver) {
        raop_destroy(receiver->raop);
        free(receiver);
    }
}
