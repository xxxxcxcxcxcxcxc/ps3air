/**
 *  Copyright (C) 2011-2012  Juho Vähä-Herttua
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 */

#ifndef RAOP_RTP_H
#define RAOP_RTP_H

#include <stdint.h>
#include "raop.h"

#define RAOP_AESKEY_LEN 16
#define RAOP_AESIV_LEN 16
#define RAOP_PACKET_LEN 16416

typedef struct raop_rtp_s raop_rtp_t;

raop_rtp_t *raop_rtp_init(const raop_callbacks_t *callbacks, uint32_t peer,
                          const char *rtpmap, const char *fmtp,
                          const unsigned char *key, const unsigned char *iv);
int raop_rtp_setup(raop_rtp_t *rtp, uint16_t *control, uint16_t *timing, uint16_t *data,
                   uint16_t peer_control, uint16_t peer_timing);
int raop_rtp_record(raop_rtp_t *rtp, int sequence);
void raop_rtp_flush(raop_rtp_t *rtp, int sequence);
void raop_rtp_set_volume(raop_rtp_t *rtp, float volume);
void raop_rtp_set_metadata(raop_rtp_t *rtp, const char *data, int size);
void raop_rtp_set_sender(raop_rtp_t *rtp, const char *sender);
void raop_rtp_destroy(raop_rtp_t *rtp);
#endif
