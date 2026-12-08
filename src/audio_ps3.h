#ifndef PS3AIR_AUDIO_PS3_H
#define PS3AIR_AUDIO_PS3_H

#include <stdbool.h>
#include <stddef.h>

#include <stdint.h>

#include <cell/audio.h>

struct ps3air_audio {
    bool open;
    uint32_t port;
    uint64_t read_block;
    uint64_t next_block;
    uint64_t last_change_ms;
};

bool ps3air_audio_open(struct ps3air_audio *audio, uint64_t now_ms);
void ps3air_audio_close(struct ps3air_audio *audio);
bool ps3air_audio_poll(struct ps3air_audio *audio, uint64_t now_ms,
                       void (*render)(float *samples, size_t frames));

#endif
