#include "player.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void fill(int16_t *samples, int16_t left, int16_t right)
{
    for (size_t i = 0; i < 4096; ++i) {
        samples[2 * i] = left;
        samples[2 * i + 1] = right;
    }
}

int main(void)
{
    static struct ps3air_player player;
    static int16_t input[4096 * 2];
    float output[256 * 2];
    char notice[PS3AIR_NOTICE_SIZE];

    ps3air_player_init(&player);
    ps3air_player_begin(&player);
    ps3air_player_metadata(&player, "Song", "Artist", "iPhone");
    assert(!ps3air_player_notice(&player, 100, notice));
    fill(input, 12000, -12000);
    ps3air_player_push(&player, input, 4096);
    assert(!ps3air_player_notice(&player, 100, notice));
    assert(ps3air_player_notice(&player, 650, notice));
    assert(!strcmp(notice, "ps3air: Song - Artist (iPhone)"));
    assert(!ps3air_player_notice(&player, 700, notice));

    ps3air_player_set_output(&player, true);
    assert(!ps3air_player_render(&player, output, 256));
    assert(output[0] == 0.0f && output[511] == 0.0f);
    fill(input, 16384, -8192);
    ps3air_player_push(&player, input, 4096);
    assert(ps3air_player_render(&player, output, 256));
    assert(fabsf(output[0] - 0.5f) < 0.001f);
    assert(fabsf(output[1] + 0.25f) < 0.001f);
    assert(player.queued == 4096 - 235);

    ps3air_player_set_output(&player, false);
    assert(player.queued == 0);
    ps3air_player_metadata(&player, "Next", "Artist", NULL);
    ps3air_player_push(&player, input, 4096);
    assert(!ps3air_player_notice(&player, 1000, notice));
    assert(ps3air_player_notice(&player, 1550, notice));
    assert(strstr(notice, "iPhone") && strstr(notice, "Next"));
    ps3air_player_set_output(&player, true);
    assert(!ps3air_player_render(&player, output, 256));
    ps3air_player_set_gain(&player, 0.0f);
    ps3air_player_push(&player, input, 4096);
    assert(ps3air_player_render(&player, output, 256));
    assert(output[0] == 0.0f);
    ps3air_player_flush(&player);
    assert(player.queued == 0);

    ps3air_player_end(&player);
    ps3air_player_begin(&player);
    ps3air_player_push(&player, input, 4096);
    assert(!ps3air_player_notice(&player, 2000, notice));
    assert(!ps3air_player_notice(&player, 2550, notice));
    ps3air_player_metadata(&player, "Поздний трек", NULL, NULL);
    ps3air_player_push(&player, input, 4096);
    assert(ps3air_player_notice(&player, 3500, notice));
    assert(!strcmp(notice, "ps3air: Поздний трек"));
    assert(!ps3air_player_notice(&player, 3600, notice));

    ps3air_player_begin(&player);
    ps3air_player_push(&player, input, 4096);
    assert(!ps3air_player_notice(&player, 4000, notice));
    assert(!ps3air_player_notice(&player, 5499, notice));
    assert(ps3air_player_notice(&player, 5500, notice));
    assert(strstr(notice, "Playback started") && !strchr(notice, '\n'));
    ps3air_player_metadata(&player, NULL, "Artist only", NULL);
    ps3air_player_push(&player, input, 4096);
    assert(!ps3air_player_notice(&player, 5600, notice));
    assert(ps3air_player_notice(&player, 6100, notice));
    assert(strstr(notice, "Artist only"));
    puts("player: pause, live resume, PCM conversion and notifications OK");
}
