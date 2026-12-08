/* A loopback RAOP sender with a deterministic lossless stereo frame. */
#include "receiver.h"

#include <arpa/inet.h>
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct events {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    unsigned started, stopped, flushed;
    size_t frames;
    int16_t pcm[4];
    float volume;
    char title[64], artist[64], sender[64];
};

static void started(void *context)
{
    struct events *events = context;
    pthread_mutex_lock(&events->mutex);
    events->started++;
    pthread_cond_signal(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

static void stopped(void *context)
{
    struct events *events = context;
    pthread_mutex_lock(&events->mutex);
    events->stopped++;
    pthread_cond_signal(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

static void flushed(void *context)
{
    struct events *events = context;
    pthread_mutex_lock(&events->mutex);
    events->flushed++;
    pthread_cond_signal(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

static void pcm(void *context, const int16_t *samples, size_t frames)
{
    struct events *events = context;
    pthread_mutex_lock(&events->mutex);
    assert(frames == 2);
    memcpy(events->pcm, samples, sizeof(events->pcm));
    events->frames += frames;
    pthread_cond_signal(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

static void metadata(void *context, const char *title, const char *artist, const char *sender)
{
    struct events *events = context;
    pthread_mutex_lock(&events->mutex);
    if (title) snprintf(events->title, sizeof(events->title), "%s", title);
    if (artist) snprintf(events->artist, sizeof(events->artist), "%s", artist);
    if (sender) snprintf(events->sender, sizeof(events->sender), "%s", sender);
    pthread_cond_signal(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

static void volume(void *context, float value)
{
    struct events *events = context;
    pthread_mutex_lock(&events->mutex);
    events->volume = value;
    pthread_cond_signal(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

static struct sockaddr_in loopback(uint16_t port)
{
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(port) };
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return addr;
}

static void exchange(int socket_fd, unsigned sequence, const char *command,
                     const char *fields, const void *body, size_t body_length,
                     char response[1024])
{
    char request[512];
    size_t used = 0;
    int length = snprintf(request, sizeof(request),
                          "%s rtsp://127.0.0.1/1 RTSP/1.0\r\nCSeq: %u\r\n%sContent-Length: %zu\r\n\r\n",
                          command, sequence, fields, body_length);
    assert(length > 0 && (size_t)length < sizeof(request));
    assert(send(socket_fd, request, (size_t)length, 0) == length);
    if (body_length) assert(send(socket_fd, body, body_length, 0) == (ssize_t)body_length);
    do {
        ssize_t received = recv(socket_fd, response+used, 1023-used, 0);
        assert(received > 0);
        used += (size_t)received;
        response[used] = '\0';
    } while (!strstr(response, "\r\n\r\n"));
    assert(strstr(response, "RTSP/1.0 200 OK\r\n"));
}

static void add_bits(unsigned char *data, size_t *position, uint32_t value, unsigned width)
{
    while (width) {
        size_t offset = (*position)++;
        data[offset/8] |= ((value >> --width) & 1u) << (7-offset%8);
    }
}

int main(void)
{
    static const receiver_callbacks_t callbacks = {
        .stream_start = started, .stream_stop = stopped, .stream_flush = flushed,
        .pcm = pcm, .metadata = metadata, .volume = volume,
    };
    static const uint8_t mac[6] = { 2, 0, 0, 0, 0, 1 };
    static const char sdp[] =
        "v=0\r\no=iTunes 1 0 IN IP4 127.0.0.1\r\ns=iTunes\r\nc=IN IP4 127.0.0.1\r\n"
        "t=0 0\r\nm=audio 0 RTP/AVP 96\r\na=rtpmap:96 AppleLossless\r\n"
        "a=fmtp:96 352 0 16 40 10 14 2 255 0 0 44100\r\n";
    static const unsigned char track[] = {
        'm','l','i','t', 0,0,0,25,
        'm','i','n','m', 0,0,0,5, 'T','r','a','c','k',
        'a','s','a','r', 0,0,0,4, 'B','a','n','d',
    };
    static const unsigned char track_without_title[] = {'m','l','i','t', 0,0,0,0};
    static const unsigned char next_track[] = {
        'm','l','i','t', 0,0,0,12,
        'm','i','n','m', 0,0,0,4, 'N','e','x','t',
    };
    static const char level[] = "volume: -8.5\r\n";
    struct events events = { .mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };
    struct timespec deadline;
    struct timeval timeout = { .tv_sec = 5 };
    char response[1024];
    const char *port_header;
    unsigned data_port;
    unsigned char packet[32] = { 0x80, 0xe0, 0, 1 };
    size_t position = 12 * 8;
    int control, data;
    struct sockaddr_in addr;
    receiver_t *receiver = receiver_start(0, mac, &callbacks, &events);

    assert(receiver);
    assert(receiver_port(receiver) != 0);
    addr = loopback(receiver_port(receiver));
    control = socket(AF_INET, SOCK_STREAM, 0);
    assert(control >= 0);
    assert(setsockopt(control, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    assert(connect(control, (const struct sockaddr *)&addr, sizeof(addr)) == 0);
    exchange(control, 1, "OPTIONS", "Apple-Challenge: AAAAAAAAAAAAAAAAAAAAAA\r\n", NULL, 0, response);
    assert(strstr(response, "Apple-Response: "));
    exchange(control, 2, "ANNOUNCE", "Content-Type: application/sdp\r\nX-Apple-Device-Name: Test phone\r\n",
             sdp, sizeof(sdp)-1, response);
    exchange(control, 3, "SETUP", "Transport: RTP/AVP/UDP;unicast;mode=record;control_port=0;timing_port=0\r\n",
             NULL, 0, response);
    port_header = strstr(response, "server_port=");
    assert(port_header && sscanf(port_header, "server_port=%u", &data_port) == 1);
    assert(data_port > 0 && data_port <= UINT16_MAX);
    pthread_mutex_lock(&events.mutex);
    assert(events.started == 0);
    pthread_mutex_unlock(&events.mutex);
    exchange(control, 4, "SET_PARAMETER", "Content-Type: application/x-dmap-tagged; charset=utf-8\r\n",
             track, sizeof(track), response);
    exchange(control, 5, "SET_PARAMETER", "Content-Type: application/x-dmap-tagged\r\n",
             track_without_title, sizeof(track_without_title), response);
    exchange(control, 6, "RECORD", "Session: DEADBEEF\r\nRTP-Info: seq=1;rtptime=0\r\n", NULL, 0, response);
    exchange(control, 7, "SET_PARAMETER", "Content-Type: text/parameters\r\n", level, sizeof(level)-1, response);

    add_bits(packet, &position, 1, 3); /* stereo */
    add_bits(packet, &position, 0, 16);
    add_bits(packet, &position, 1, 1); /* explicit sample count */
    add_bits(packet, &position, 0, 2);
    add_bits(packet, &position, 1, 1); /* verbatim samples */
    add_bits(packet, &position, 2, 32);
    add_bits(packet, &position, 0x1234, 16);
    add_bits(packet, &position, 0x5678, 16);
    add_bits(packet, &position, 0x8000, 16);
    add_bits(packet, &position, 0xffff, 16);
    addr = loopback((uint16_t)data_port);
    data = socket(AF_INET, SOCK_DGRAM, 0);
    assert(data >= 0);
    assert(sendto(data, packet, (position+7)/8, 0, (struct sockaddr *)&addr, sizeof(addr)) == (ssize_t)((position+7)/8));
    close(data);

    assert(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    deadline.tv_sec += 5;
    pthread_mutex_lock(&events.mutex);
    while (!events.started || !events.frames || !events.title[0] || events.volume == 0)
        assert(pthread_cond_timedwait(&events.changed, &events.mutex, &deadline) == 0);
    assert(events.started == 1 && events.frames == 2);
    assert(events.volume == -8.5f);
    assert(!strcmp(events.title, "Track") && !strcmp(events.artist, "Band") && !strcmp(events.sender, "Test phone"));
    assert(events.pcm[0] == 0x1234 && events.pcm[1] == 0x5678 && events.pcm[2] == INT16_MIN && events.pcm[3] == -1);
    pthread_mutex_unlock(&events.mutex);

    exchange(control, 8, "SET_PARAMETER", "Content-Type: application/x-dmap-tagged\r\n",
             next_track, sizeof(next_track), response);
    exchange(control, 9, "SET_PARAMETER", "Content-Type: application/x-dmap-tagged\r\n",
             track_without_title, sizeof(track_without_title), response);
    pthread_mutex_lock(&events.mutex);
    while (strcmp(events.title, "Next"))
        assert(pthread_cond_timedwait(&events.changed, &events.mutex, &deadline) == 0);
    assert(events.started == 1 && events.stopped == 0);
    pthread_mutex_unlock(&events.mutex);

    exchange(control, 10, "FLUSH", "RTP-Info: seq=2;rtptime=0\r\n", NULL, 0, response);
    pthread_mutex_lock(&events.mutex);
    while (!events.flushed) assert(pthread_cond_timedwait(&events.changed, &events.mutex, &deadline) == 0);
    pthread_mutex_unlock(&events.mutex);
    exchange(control, 11, "TEARDOWN", "Session: DEADBEEF\r\n", NULL, 0, response);
    uint16_t port = receiver_port(receiver);
    receiver_stop(receiver);
    assert(events.stopped == 1);
    close(control);

    receiver = receiver_start(port, mac, &callbacks, &events);
    assert(receiver);
    receiver_stop(receiver);
    pthread_cond_destroy(&events.changed);
    pthread_mutex_destroy(&events.mutex);
    puts("receiver: RSA challenge, UDP stereo PCM, metadata, flush and restart OK");
    return 0;
}
