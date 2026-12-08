#include "audio_ps3.h"
#include "ps3air_import.h"

#include <stddef.h>
#include <string.h>

#define BLOCKS CELL_AUDIO_BLOCK_8
#define BLOCK_MASK (BLOCKS - 1)
#define BLOCK_FLOATS (CELL_AUDIO_BLOCK_SAMPLES * 2)
#define STALLED_AFTER_MS 250

PS3AIR_DECLARE_IMPORT(cellAudioGetPortConfig);
PS3AIR_DECLARE_IMPORT(cellAudioInit);
PS3AIR_DECLARE_IMPORT(cellAudioPortClose);
PS3AIR_DECLARE_IMPORT(cellAudioPortOpen);
PS3AIR_DECLARE_IMPORT(cellAudioPortStart);
PS3AIR_DECLARE_IMPORT(cellAudioPortStop);

/* VSH loads sys_audio.sprx, which exposes these functions as _cellAudio. */
static bool audio_imports_bound(void)
{
    return PS3AIR_IMPORT_BOUND(cellAudioGetPortConfig) &&
           PS3AIR_IMPORT_BOUND(cellAudioInit) &&
           PS3AIR_IMPORT_BOUND(cellAudioPortClose) &&
           PS3AIR_IMPORT_BOUND(cellAudioPortOpen) &&
           PS3AIR_IMPORT_BOUND(cellAudioPortStart) &&
           PS3AIR_IMPORT_BOUND(cellAudioPortStop);
}

static bool port_buffer_valid(const CellAudioPortConfig *config)
{
    return config->readIndexAddr != 0 && config->portAddr != 0 &&
           config->readIndexAddr % sizeof(uint64_t) == 0 &&
           config->portAddr % sizeof(float) == 0 &&
           config->nChannel == 2 && config->nBlock == BLOCKS &&
           config->portSize >= BLOCKS * BLOCK_FLOATS * sizeof(float);
}

static unsigned read_index(const CellAudioPortConfig *config)
{
    const volatile uint64_t *index = (const volatile uint64_t *)(uintptr_t)config->readIndexAddr;
    return (unsigned)(*index & BLOCK_MASK);
}

bool ps3air_audio_open(struct ps3air_audio *audio, uint64_t now_ms)
{
    if (!audio_imports_bound())
        return false;

    CellAudioPortParam param = { .nChannel = CELL_AUDIO_PORT_2CH, .nBlock = BLOCKS };
    CellAudioPortConfig config;
    int rc = cellAudioPortOpen(&param, &audio->port);
    if ((uint32_t)rc == CELL_AUDIO_ERROR_NOT_INIT) {
        /* VSH and its plugins share the audio service. Leave its lifetime to VSH. */
        rc = cellAudioInit();
        if (rc == 0 || (uint32_t)rc == CELL_AUDIO_ERROR_ALREADY_INIT)
            rc = cellAudioPortOpen(&param, &audio->port);
    }
    if (rc != 0)
        return false;

    if (cellAudioGetPortConfig(audio->port, &config) != 0 || !port_buffer_valid(&config)) {
        cellAudioPortClose(audio->port);
        return false;
    }
    memset((void *)(uintptr_t)config.portAddr, 0, BLOCKS * BLOCK_FLOATS * sizeof(float));
    __sync_synchronize();
    if (cellAudioPortStart(audio->port) != 0) {
        cellAudioPortClose(audio->port);
        return false;
    }
    audio->read_block = read_index(&config);
    audio->next_block = audio->read_block + 2;
    audio->last_change_ms = now_ms;
    audio->open = true;
    return true;
}

void ps3air_audio_close(struct ps3air_audio *audio)
{
    if (audio->open) {
        cellAudioPortStop(audio->port);
        cellAudioPortClose(audio->port);
        audio->open = false;
    }
}

bool ps3air_audio_poll(struct ps3air_audio *audio, uint64_t now_ms,
                       void (*render)(float *samples, size_t frames))
{
    CellAudioPortConfig config;
    if (cellAudioGetPortConfig(audio->port, &config) != 0 ||
        config.status != CELL_AUDIO_STATUS_RUN || !port_buffer_valid(&config))
        return false;

    unsigned index = read_index(&config);
    uint64_t passed = (index - audio->read_block) & BLOCK_MASK;
    if (passed) {
        audio->read_block += passed;
        audio->last_change_ms = now_ms;
    } else if (now_ms - audio->last_change_ms >= STALLED_AFTER_MS) {
        return false;
    }

    /* Leave one complete block between the mixer and the write cursor. */
    if (audio->next_block < audio->read_block + 2)
        audio->next_block = audio->read_block + 2;
    float *port_buffer = (float *)(uintptr_t)config.portAddr;
    while (audio->next_block <= audio->read_block + 4) {
        float samples[BLOCK_FLOATS];
        render(samples, CELL_AUDIO_BLOCK_SAMPLES);
        unsigned moved = (read_index(&config) - index) & BLOCK_MASK;
        if (audio->next_block <= audio->read_block + moved + 1)
            break;
        size_t offset = (audio->next_block & BLOCK_MASK) * BLOCK_FLOATS;
        memcpy(port_buffer + offset, samples, sizeof(samples));
        __sync_synchronize();
        ++audio->next_block;
    }
    return true;
}
