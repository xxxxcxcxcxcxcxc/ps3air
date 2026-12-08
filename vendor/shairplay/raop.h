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

#ifndef RAOP_H
#define RAOP_H

#include <stdint.h>

typedef struct raop_s raop_t;

typedef struct {
    void *ctx;
    void (*start)(void *ctx);
    void (*stop)(void *ctx);
    void (*flush)(void *ctx);
    void (*pcm)(void *ctx, const void *samples, int bytes);
    void (*volume)(void *ctx, float db);
    void (*metadata)(void *ctx, const void *data, int bytes, const char *sender);
} raop_callbacks_t;

raop_t *raop_init(const raop_callbacks_t *callbacks, const char *pem);
int raop_start(raop_t *raop, unsigned short *port, const uint8_t mac[6]);
void raop_destroy(raop_t *raop);

#endif
