/*
 * ALAC (Apple Lossless Audio Codec) decoder
 * Copyright (c) 2005 David Hammerton
 * All rights reserved.
 *
 * This is the actual decoder.
 *
 * http://crazney.net/programs/itunes/alac.html
 *
 * Permission is hereby granted, free of charge, to any person
 * obtaining a copy of this software and associated documentation
 * files (the "Software"), to deal in the Software without
 * restriction, including without limitation the rights to use,
 * copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
 * OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
 * HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "alac.h"

void alac_free(alac_file *alac)
{
    if (alac) {
        free(alac->predicterror_buffer_a);
        free(alac->predicterror_buffer_b);
        free(alac->outputsamples_buffer_a);
        free(alac->outputsamples_buffer_b);
        free(alac);
    }
}

alac_file *alac_create(unsigned frames, unsigned history_multiplier,
                       unsigned initial_history, unsigned rice_limit)
{
    alac_file *alac = calloc(1, sizeof(*alac));
    if (!alac)
        return NULL;
    alac->max_frames = frames;
    alac->history_multiplier = history_multiplier;
    alac->initial_history = initial_history;
    alac->rice_limit = rice_limit;
    size_t bytes = frames * sizeof(int32_t);
    alac->predicterror_buffer_a = malloc(bytes);
    alac->predicterror_buffer_b = malloc(bytes);
    alac->outputsamples_buffer_a = malloc(bytes);
    alac->outputsamples_buffer_b = malloc(bytes);
    if (!alac->predicterror_buffer_a || !alac->predicterror_buffer_b ||
        !alac->outputsamples_buffer_a || !alac->outputsamples_buffer_b) {
        alac_free(alac);
        return NULL;
    }
    return alac;
}

/* stream reading */

static uint32_t readbits(alac_file *alac, int bits)
{
    if (bits < 0 || bits > 32 || (size_t)bits > alac->input_bits - alac->input_offset) {
        alac->failed = 1;
        return 0;
    }

    uint32_t result = 0;
    while (bits > 0) {
        unsigned remaining = 8 - (alac->input_offset & 7);
        unsigned count = (unsigned)bits < remaining ? (unsigned)bits : remaining;
        unsigned byte = alac->input_buffer[alac->input_offset / 8];
        result = (result << count) | ((byte >> (remaining - count)) & ((1u << count) - 1));
        alac->input_offset += count;
        bits -= count;
    }
    return result;
}

static int readbit(alac_file *alac)
{
    return (int)readbits(alac, 1);
}

static void unreadbits(alac_file *alac, unsigned bits)
{
    if (bits > alac->input_offset)
        alac->failed = 1;
    else
        alac->input_offset -= bits;
}

static int count_leading_zeros(uint32_t input)
{
    return input ? __builtin_clz(input) : 32;
}

#define RICE_THRESHOLD 8 // maximum number of bits for a rice prefix.

static int32_t entropy_decode_value(alac_file* alac,
                             int readSampleSize,
                             int k,
                             int rice_kmodifier_mask)
{
    int32_t x = 0; // decoded value
    if (k < 0 || k > 16) {
        alac->failed = 1;
        return 0;
    }

    // read x, number of 1s before 0 represent the rice value.
    while (x <= RICE_THRESHOLD && readbit(alac))
    {
        x++;
    }

    if (x > RICE_THRESHOLD)
    {
        // read the number from the bit stream (raw value)
        int32_t value;

        value = readbits(alac, readSampleSize);

        // mask value
        value &= (((uint32_t)0xffffffff) >> (32 - readSampleSize));

        x = value;
    }
    else
    {
        if (k != 1)
        {
            int extraBits = readbits(alac, k);

            // x = x * (2^k - 1)
            x *= (((1 << k) - 1) & rice_kmodifier_mask);

            if (extraBits > 1)
                x += extraBits - 1;
            else
                unreadbits(alac, 1);
        }
    }

    return x;
}

static void entropy_rice_decode(alac_file* alac,
                         int32_t* outputBuffer,
                         int outputSize,
                         int readSampleSize,
                         int rice_initialhistory,
                         int rice_kmodifier,
                         int rice_historymult,
                         int rice_kmodifier_mask)
{
    int             outputCount;
    int             history = rice_initialhistory;
    int             signModifier = 0;

    for (outputCount = 0; outputCount < outputSize && !alac->failed; outputCount++)
    {
        int32_t     decodedValue;
        int32_t     finalValue;
        int32_t     k;

        k = 31 - rice_kmodifier - count_leading_zeros((history >> 9) + 3);

        if (k < 0) k += rice_kmodifier;
        else k = rice_kmodifier;

        // note: don't use rice_kmodifier_mask here (set mask to 0xFFFFFFFF)
        decodedValue = entropy_decode_value(alac, readSampleSize, k, 0xFFFFFFFF);

        decodedValue += signModifier;
        finalValue = (decodedValue + 1) / 2; // inc by 1 and shift out sign bit
        if (decodedValue & 1) // the sign is stored in the low bit
            finalValue *= -1;

        outputBuffer[outputCount] = finalValue;

        signModifier = 0;

        // update history
        if (decodedValue > 0xFFFF) {
            history = 0xFFFF;
        } else {
            history += decodedValue * rice_historymult
                     - (int)(((int64_t)history * rice_historymult) >> 9);
        }

        // special case, for compressed blocks of 0
        if ((history < 128) && (outputCount + 1 < outputSize))
        {
            int32_t     blockSize;

            signModifier = 1;

            k = count_leading_zeros(history) + ((history + 16) / 64) - 24;

            // note: blockSize is always 16bit
            blockSize = entropy_decode_value(alac, 16, k, rice_kmodifier_mask);

            // got blockSize 0s
            if (blockSize > outputSize - outputCount - 1) {
                alac->failed = 1;
                return;
            }
            if (blockSize > 0)
            {
                memset(&outputBuffer[outputCount + 1], 0, blockSize * sizeof(*outputBuffer));
                outputCount += blockSize;
            }

            if (blockSize > 0xFFFF)
                signModifier = 0;

            history = 0;
        }
    }
}

#define SIGN_EXTENDED32(val, bits) ((int32_t)((uint32_t)(val) << (32 - (bits))) >> (32 - (bits)))

#define SIGN_ONLY(v) \
                     ((v < 0) ? (-1) : \
                                ((v > 0) ? (1) : \
                                           (0)))

static void predictor_decompress_fir_adapt(int32_t *error_buffer,
                                           int32_t *buffer_out,
                                           int output_size,
                                           int readsamplesize,
                                           int16_t *predictor_coef_table,
                                           int predictor_coef_num,
                                           int predictor_quantitization)
{
    int i;

    /* first sample always copies */
    *buffer_out = *error_buffer;

    if (!predictor_coef_num)
    {
        if (output_size <= 1) return;
        memcpy(buffer_out+1, error_buffer+1, (output_size-1) * 4);
        return;
    }

    if (predictor_coef_num == 0x1f) /* 11111 - max value of predictor_coef_num */
    { /* second-best case scenario for fir decompression,
       * error describes a small difference from the previous sample only
       */
        if (output_size <= 1) return;
        for (i = 0; i < output_size - 1; i++)
        {
            int32_t prev_value;
            int32_t error_value;

            prev_value = buffer_out[i];
            error_value = error_buffer[i+1];
            buffer_out[i+1] = SIGN_EXTENDED32((prev_value + error_value), readsamplesize);
        }
        return;
    }

    /* read warm-up samples */
    if (predictor_coef_num > 0)
    {
        int i;
        for (i = 0; i < predictor_coef_num; i++)
        {
            int32_t val;

            val = buffer_out[i] + error_buffer[i+1];

            val = SIGN_EXTENDED32(val, readsamplesize);

            buffer_out[i+1] = val;
        }
    }

#if 0
    /* 4 and 8 are very common cases (the only ones i've seen). these
     * should be unrolled and optimised
     */
    if (predictor_coef_num == 4)
    {
        /* FIXME: optimised general case */
        return;
    }

    if (predictor_coef_table == 8)
    {
        /* FIXME: optimised general case */
        return;
    }
#endif


    /* general case */
    if (predictor_coef_num > 0)
    {
        for (i = predictor_coef_num + 1;
             i < output_size;
             i++)
        {
            int j;
            int64_t sum = 0;
            int64_t outval;
            int error_val = error_buffer[i];

            for (j = 0; j < predictor_coef_num; j++)
            {
                sum += (buffer_out[predictor_coef_num-j] - buffer_out[0]) *
                       predictor_coef_table[j];
            }

            outval = (1 << (predictor_quantitization-1)) + sum;
            outval = outval >> predictor_quantitization;
            outval = outval + buffer_out[0] + error_val;
            outval = SIGN_EXTENDED32(outval, readsamplesize);

            buffer_out[predictor_coef_num+1] = outval;

            if (error_val > 0)
            {
                int predictor_num = predictor_coef_num - 1;

                while (predictor_num >= 0 && error_val > 0)
                {
                    int val = buffer_out[0] - buffer_out[predictor_coef_num - predictor_num];
                    int sign = SIGN_ONLY(val);

                    predictor_coef_table[predictor_num] -= sign;

                    val *= sign; /* absolute value */

                    error_val -= ((val >> predictor_quantitization) *
                                  (predictor_coef_num - predictor_num));

                    predictor_num--;
                }
            }
            else if (error_val < 0)
            {
                int predictor_num = predictor_coef_num - 1;

                while (predictor_num >= 0 && error_val < 0)
                {
                    int val = buffer_out[0] - buffer_out[predictor_coef_num - predictor_num];
                    int sign = - SIGN_ONLY(val);

                    predictor_coef_table[predictor_num] -= sign;

                    val *= sign; /* neg value */

                    error_val -= ((val >> predictor_quantitization) *
                                  (predictor_coef_num - predictor_num));

                    predictor_num--;
                }
            }

            buffer_out++;
        }
    }
}

/* RAOP carries two signed 16-bit channels. */
static void deinterlace_16(const int32_t *a, const int32_t *b, int16_t *output,
                           unsigned frames, unsigned shift, unsigned weight)
{
    for (unsigned i = 0; i < frames; i++) {
        if (weight) {
            int32_t right = a[i] - ((b[i] * (int32_t)weight) >> shift);
            output[2*i] = (int16_t)(right + b[i]);
            output[2*i+1] = (int16_t)right;
        } else {
            output[2*i] = (int16_t)a[i];
            output[2*i+1] = (int16_t)b[i];
        }
    }
}

struct predictor {
    int16_t table[32];
    unsigned coefficients;
    unsigned quantization;
    unsigned modifier;
};

static int read_predictor(alac_file *alac, struct predictor *predictor, unsigned frames)
{
    unsigned prediction_type = readbits(alac, 4);
    predictor->quantization = readbits(alac, 4);
    predictor->modifier = readbits(alac, 3);
    predictor->coefficients = readbits(alac, 5);
    unsigned count = predictor->coefficients;
    if (alac->failed || prediction_type != 0 ||
        (count != 0 && count != 31 && (predictor->quantization == 0 || count >= frames)))
        return 0;

    for (unsigned i = 0; i < count; i++)
        predictor->table[i] = (int16_t)readbits(alac, 16);
    return !alac->failed;
}

static int decode_channel(alac_file *alac, unsigned frames, int32_t *errors, int32_t *samples,
                          struct predictor *predictor)
{
    unsigned history_multiplier = predictor->modifier * alac->history_multiplier / 4;
    entropy_rice_decode(alac, errors, (int)frames, 17, (int)alac->initial_history,
                        (int)alac->rice_limit, (int)history_multiplier, (1 << alac->rice_limit) - 1);
    if (alac->failed)
        return 0;
    predictor_decompress_fir_adapt(errors, samples, (int)frames, 17, predictor->table,
                                   (int)predictor->coefficients, (int)predictor->quantization);
    return 1;
}

int alac_decode_frame(alac_file *alac, const unsigned char *input, size_t input_bytes,
                      void *output, size_t output_capacity)
{
    alac->input_buffer = input;
    alac->input_offset = 0;
    alac->input_bits = input_bytes * 8;
    alac->failed = 0;

    if (readbits(alac, 3) != 1)
        return -1;
    readbits(alac, 16);
    unsigned explicit_frames = readbit(alac);
    unsigned extra_bytes = readbits(alac, 2);
    unsigned uncompressed = readbit(alac);
    unsigned frames = explicit_frames ? readbits(alac, 32) : alac->max_frames;
    if (alac->failed || extra_bytes != 0 || !frames || frames > alac->max_frames ||
        frames > output_capacity / (2 * sizeof(int16_t)))
        return -1;

    unsigned shift = 0, weight = 0;
    if (uncompressed) {
        for (unsigned i = 0; i < frames; i++) {
            alac->outputsamples_buffer_a[i] = (int16_t)readbits(alac, 16);
            alac->outputsamples_buffer_b[i] = (int16_t)readbits(alac, 16);
        }
        if (alac->failed)
            return -1;
    } else {
        struct predictor a, b;
        shift = readbits(alac, 8);
        weight = readbits(alac, 8);
        if ((weight && shift >= 32) || !read_predictor(alac, &a, frames) ||
            !read_predictor(alac, &b, frames) ||
            !decode_channel(alac, frames, alac->predicterror_buffer_a, alac->outputsamples_buffer_a, &a) ||
            !decode_channel(alac, frames, alac->predicterror_buffer_b, alac->outputsamples_buffer_b, &b))
            return -1;
    }
    deinterlace_16(alac->outputsamples_buffer_a, alac->outputsamples_buffer_b, output, frames, shift, weight);
    return (int)(frames * 2 * sizeof(int16_t));
}
