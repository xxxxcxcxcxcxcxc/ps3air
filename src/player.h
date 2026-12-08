#ifndef PS3AIR_PLAYER_H
#define PS3AIR_PLAYER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PS3AIR_PCM_CAPACITY 8192
#define PS3AIR_NOTICE_SIZE 256

/* The caller serializes access. Input and output are interleaved stereo. */
struct ps3air_player {
    int16_t pcm[PS3AIR_PCM_CAPACITY][2];
    size_t read_pos;
    size_t queued;
    unsigned phase;
    float gain;
    bool active;
    bool output;
    bool buffering;
    bool notice_pending;
    bool notice_waiting;
    uint64_t notice_at;
    char title[80];
    char artist[64];
    char sender[48];
};

void ps3air_player_init(struct ps3air_player *player);
void ps3air_player_begin(struct ps3air_player *player);
void ps3air_player_end(struct ps3air_player *player);
void ps3air_player_flush(struct ps3air_player *player);
void ps3air_player_set_output(struct ps3air_player *player, bool enabled);
void ps3air_player_set_gain(struct ps3air_player *player, float gain);
void ps3air_player_metadata(struct ps3air_player *player, const char *title,
                            const char *artist, const char *sender);
void ps3air_player_push(struct ps3air_player *player, const int16_t *samples, size_t frames);
bool ps3air_player_render(struct ps3air_player *player, float *samples, size_t frames);
bool ps3air_player_notice(struct ps3air_player *player, uint64_t now_ms,
                           char notice[PS3AIR_NOTICE_SIZE]);

#endif
