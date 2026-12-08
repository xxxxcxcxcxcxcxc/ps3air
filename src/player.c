#include "player.h"

#include <stdio.h>
#include <string.h>

#define PCM_MASK (PS3AIR_PCM_CAPACITY - 1)
#define BUFFER_TARGET 3520
#define NOTICE_DELAY_MS 500
#define TRACK_METADATA_DELAY_MS 1500
/* 44100 / 48000 in lowest terms. */
#define SOURCE_STEP 147
#define PHASES 160

void ps3air_player_flush(struct ps3air_player *player)
{
    player->read_pos = 0;
    player->queued = 0;
    player->phase = 0;
    player->buffering = true;
}

void ps3air_player_init(struct ps3air_player *player)
{
    memset(player, 0, sizeof(*player));
    player->gain = 1.0f;
    ps3air_player_flush(player);
}

void ps3air_player_end(struct ps3air_player *player)
{
    player->active = false;
    player->notice_pending = false;
    player->notice_waiting = false;
    player->title[0] = '\0';
    player->artist[0] = '\0';
    player->sender[0] = '\0';
    ps3air_player_flush(player);
}

void ps3air_player_begin(struct ps3air_player *player)
{
    ps3air_player_end(player);
    player->active = true;
    player->gain = 1.0f;
    player->notice_pending = true;
}

void ps3air_player_set_output(struct ps3air_player *player, bool enabled)
{
    if (player->output != enabled) {
        player->output = enabled;
        ps3air_player_flush(player);
    }
}

void ps3air_player_set_gain(struct ps3air_player *player, float gain)
{
    if (!(gain > 0.0f))
        gain = 0.0f;
    if (gain > 1.0f)
        gain = 1.0f;
    player->gain = gain;
}

static bool update_field(char *field, size_t size, const char *value)
{
    char clean[80];
    size_t len = 0;
    if (!value)
        return false;

    while (*value) {
        unsigned char lead = (unsigned char)*value;
        size_t bytes = 1;
        if (lead >= 0xc2 && lead <= 0xdf)
            bytes = 2;
        else if (lead >= 0xe0 && lead <= 0xef)
            bytes = 3;
        else if (lead >= 0xf0 && lead <= 0xf4)
            bytes = 4;
        else if (lead >= 0x80) {
            ++value;
            continue;
        }
        if (len + bytes >= size)
            break;
        size_t valid = 1;
        while (valid < bytes && ((unsigned char)value[valid] & 0xc0) == 0x80)
            ++valid;
        if (valid != bytes) {
            value += valid;
            continue;
        }
        if (lead < 0x20 || lead == 0x7f)
            clean[len] = ' ';
        else
            memcpy(clean + len, value, bytes);
        len += bytes;
        value += bytes;
    }
    clean[len] = '\0';
    if (strcmp(field, clean) == 0)
        return false;
    memcpy(field, clean, len + 1);
    return true;
}

void ps3air_player_metadata(struct ps3air_player *player, const char *title,
                            const char *artist, const char *sender)
{
    bool title_changed = update_field(player->title, sizeof(player->title), title);
    bool artist_changed = update_field(player->artist, sizeof(player->artist), artist);
    update_field(player->sender, sizeof(player->sender), sender);
    if ((title_changed || artist_changed) && !player->notice_waiting)
        player->notice_pending = true;
}

void ps3air_player_push(struct ps3air_player *player, const int16_t *samples, size_t frames)
{
    if (!frames || !player->active)
        return;
    if (player->notice_pending) {
        player->notice_pending = false;
        player->notice_waiting = true;
        player->notice_at = 0;
    }
    if (!player->output)
        return;

    if (frames > PS3AIR_PCM_CAPACITY) {
        samples += 2 * (frames - PS3AIR_PCM_CAPACITY);
        frames = PS3AIR_PCM_CAPACITY;
    }
    size_t available = PS3AIR_PCM_CAPACITY - player->queued;
    if (frames > available) {
        size_t drop = frames - available;
        player->read_pos = (player->read_pos + drop) & PCM_MASK;
        player->queued -= drop;
        player->phase = 0;
    }
    size_t write_pos = (player->read_pos + player->queued) & PCM_MASK;
    size_t first = PS3AIR_PCM_CAPACITY - write_pos;
    if (first > frames)
        first = frames;
    memcpy(player->pcm + write_pos, samples, first * sizeof(player->pcm[0]));
    memcpy(player->pcm, samples + 2 * first, (frames - first) * sizeof(player->pcm[0]));
    player->queued += frames;
}

bool ps3air_player_render(struct ps3air_player *player, float *samples, size_t frames)
{
    size_t needed = (player->phase + frames * SOURCE_STEP) / PHASES + 2;
    if (!player->output || !player->active || player->queued < needed ||
        (player->buffering && player->queued < BUFFER_TARGET)) {
        memset(samples, 0, 2 * frames * sizeof(*samples));
        player->buffering = true;
        return false;
    }

    player->buffering = false;
    size_t pos = player->read_pos;
    unsigned phase = player->phase;
    float scale = player->gain / 32768.0f;
    for (size_t i = 0; i < frames; ++i) {
        size_t next = (pos + 1) & PCM_MASK;
        for (size_t channel = 0; channel < 2; ++channel) {
            float a = player->pcm[pos][channel];
            float b = player->pcm[next][channel];
            samples[2 * i + channel] = (a + (b - a) * (phase * (1.0f / PHASES))) * scale;
        }
        phase += SOURCE_STEP;
        if (phase >= PHASES) {
            phase -= PHASES;
            pos = next;
            --player->queued;
        }
    }
    player->read_pos = pos;
    player->phase = phase;
    return true;
}

bool ps3air_player_notice(struct ps3air_player *player, uint64_t now_ms,
                           char notice[PS3AIR_NOTICE_SIZE])
{
    if (!player->notice_waiting)
        return false;
    if (player->notice_at == 0)
        player->notice_at = now_ms + (player->title[0] || player->artist[0] ?
                                      NOTICE_DELAY_MS : TRACK_METADATA_DELAY_MS);
    if (now_ms < player->notice_at)
        return false;

    player->notice_waiting = false;
    const char *track = player->title[0] ? player->title : player->artist;
    if (!track[0]) {
        const char *sender = player->sender[0] ? player->sender : "AirPlay";
        snprintf(notice, PS3AIR_NOTICE_SIZE, "ps3air: %s - Playback started", sender);
        return true;
    }

    const char *artist = player->title[0] ? player->artist : "";
    bool has_sender = player->sender[0] != '\0';
    snprintf(notice, PS3AIR_NOTICE_SIZE, "ps3air: %s%s%s%s%s%s", track,
             artist[0] ? " - " : "", artist,
             has_sender ? " (" : "", player->sender, has_sender ? ")" : "");
    return true;
}
