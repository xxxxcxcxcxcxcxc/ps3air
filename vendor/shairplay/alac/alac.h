#ifndef SHAIRPLAY_ALAC_H
#define SHAIRPLAY_ALAC_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const unsigned char *input_buffer;
    size_t input_bits;
    size_t input_offset;
    int failed;
    unsigned max_frames;
    unsigned history_multiplier;
    unsigned initial_history;
    unsigned rice_limit;
    int32_t *predicterror_buffer_a;
    int32_t *predicterror_buffer_b;
    int32_t *outputsamples_buffer_a;
    int32_t *outputsamples_buffer_b;
} alac_file;

alac_file *alac_create(unsigned frames, unsigned history_multiplier,
                       unsigned initial_history, unsigned rice_limit);
int alac_decode_frame(alac_file *alac, const unsigned char *input, size_t input_bytes,
                      void *output, size_t output_capacity);
void alac_free(alac_file *alac);

#endif
