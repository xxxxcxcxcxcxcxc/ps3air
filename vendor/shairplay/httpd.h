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

#ifndef HTTPD_H
#define HTTPD_H

#include "http_request.h"
#include "http_response.h"

struct sockaddr_in;
typedef struct httpd_s httpd_t;

typedef struct {
    void *opaque;
    void *(*conn_init)(void *opaque, const struct sockaddr_in *local, const struct sockaddr_in *remote);
    http_response_t *(*conn_request)(void *context, http_request_t *request);
    void (*conn_destroy)(void *context);
} httpd_callbacks_t;

httpd_t *httpd_init(const httpd_callbacks_t *callbacks);
int httpd_start(httpd_t *server, unsigned short *port);
void httpd_destroy(httpd_t *server);
#endif
