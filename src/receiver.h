#ifndef PS3AIR_RECEIVER_H
#define PS3AIR_RECEIVER_H

#include <stddef.h>
#include <stdint.h>

typedef struct receiver receiver_t;

/* A single active stream. Callbacks run on its worker thread; callback data
 * is borrowed until return. PCM is native-endian, 16-bit stereo at 44.1 kHz.
 * NULL metadata fields indicate that an update did not supply that field. */
typedef struct {
    void (*stream_start)(void *ctx);
    void (*stream_stop)(void *ctx);
    void (*stream_flush)(void *ctx);
    void (*pcm)(void *ctx, const int16_t *interleaved, size_t frames);
    void (*metadata)(void *ctx, const char *title, const char *artist, const char *sender);
    void (*volume)(void *ctx, float db);
} receiver_callbacks_t;

/* Port zero selects an available port. The caller owns PS3 network setup. */
receiver_t *receiver_start(uint16_t port, const uint8_t mac[6],
                           const receiver_callbacks_t *callbacks, void *ctx);
uint16_t receiver_port(const receiver_t *receiver);
/* Call on the controlling thread. All callbacks have returned on completion. */
void receiver_stop(receiver_t *receiver);

#endif
