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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "compat.h"
#include "httpd.h"
#include "raop.h"
#include "raop_rtp.h"
#include "rsakey.h"
#include "sdp.h"

struct raop_s {
    raop_callbacks_t callbacks;
    httpd_t *httpd;
    rsakey_t *key;
    uint8_t mac[6];
    struct raop_connection *active;
};

struct raop_connection {
    raop_t *server;
    raop_rtp_t *rtp;
    struct sockaddr_in local;
    struct sockaddr_in remote;
    char sender[128];
    float volume;
};

static void *conn_init(void *opaque, const struct sockaddr_in *local, const struct sockaddr_in *remote)
{
    struct raop_connection *conn = calloc(1, sizeof(*conn));
    if (conn) {
        conn->server = opaque;
        conn->local = *local;
        conn->remote = *remote;
    }
    return conn;
}

static void conn_destroy(void *context)
{
    struct raop_connection *conn = context;
    if (conn->server->active == conn)
        conn->server->active = NULL;
    raop_rtp_destroy(conn->rtp);
    free(conn);
}

static int read_uint16(const char *data)
{
    unsigned value = 0;
    if (*data < '0' || *data > '9')
        return -1;
    while (*data >= '0' && *data <= '9') {
        value = value * 10 + (*data++ - '0');
        if (value > UINT16_MAX)
            return -1;
    }
    return !*data || *data == ';' || *data == ' ' ? (int)value : -1;
}

static int valid_cseq(const char *sequence)
{
    if (!sequence)
        return 0;
    size_t length = strspn(sequence, "0123456789");
    return length > 0 && length <= 10 && !sequence[length];
}

static uint16_t transport_port(const char *transport, const char *name)
{
    size_t length = strlen(name);
    while ((transport = strchr(transport, ';')) != NULL) {
        transport++;
        while (*transport == ' ')
            transport++;
        if (!strncasecmp(transport, name, length) && transport[length] == '=') {
            int port = read_uint16(transport + length + 1);
            return port >= 0 ? (uint16_t)port : 0;
        }
    }
    return 0;
}

static int sequence_header(http_request_t *request)
{
    const char *field = http_request_get_header(request, "RTP-Info");
    return field && !strncasecmp(field, "seq=", 4) ? read_uint16(field + 4) : -1;
}

static void set_sender(struct raop_connection *conn, http_request_t *request)
{
    const char *sender = http_request_get_header(request, "X-Apple-Device-Name");
    if (!sender)
        sender = http_request_get_header(request, "X-Apple-Client-Name");
    if (!sender)
        sender = http_request_get_header(request, "X-Apple-DeviceName");
    if (!sender)
        return;

    size_t length = strlen(sender);
    if (length >= sizeof(conn->sender)) {
        length = sizeof(conn->sender) - 1;
        while (length && ((unsigned char)sender[length] & 0xc0u) == 0x80u)
            length--;
    }
    memcpy(conn->sender, sender, length);
    conn->sender[length] = '\0';
    if (conn->rtp)
        raop_rtp_set_sender(conn->rtp, conn->sender);
}

static int announce(struct raop_connection *conn, http_request_t *request)
{
    unsigned char key[16], iv[16];
    int length;
    const char *body = http_request_get_data(request, &length);

    if (conn->server->active || conn->rtp)
        return 455;
    if (!body || !length)
        return 400;

    sdp_t *sdp = sdp_init(body, length);
    if (!sdp)
        return 500;

    const char *key_text = sdp_get_rsaaeskey(sdp);
    const char *iv_text = sdp_get_aesiv(sdp);
    const char *rtpmap = sdp_get_rtpmap(sdp);
    const char *fmtp = sdp_get_fmtp(sdp);
    int encrypted = key_text || iv_text;
    if (sdp_get_fpaeskey(sdp) || !rtpmap || !fmtp ||
        (encrypted && (!key_text || !iv_text || strlen(key_text) > 344 || strlen(iv_text) > 24 ||
                       rsakey_decrypt(conn->server->key, key, sizeof(key), key_text) != sizeof(key) ||
                       rsakey_decode(conn->server->key, iv, sizeof(iv), iv_text) != sizeof(iv)))) {
        sdp_destroy(sdp);
        return 415;
    }
    conn->rtp = raop_rtp_init(&conn->server->callbacks, conn->remote.sin_addr.s_addr, rtpmap, fmtp,
                              encrypted ? key : NULL, encrypted ? iv : NULL);
    sdp_destroy(sdp);
    if (!conn->rtp)
        return 415;
    if (conn->sender[0])
        raop_rtp_set_sender(conn->rtp, conn->sender);
    conn->server->active = conn;
    return 200;
}

static int parse_volume(const char *body, float *value)
{
    const char *p = body;
    if (strncmp("volume:", p, 7))
        return 0;
    p += 7;
    while (*p == ' ')
        p++;

    int sign = 1;
    if (*p == '-' || *p == '+') {
        if (*p == '-')
            sign = -1;
        p++;
    }
    if (*p < '0' || *p > '9')
        return 0;
    float result = 0.0f;
    while (*p >= '0' && *p <= '9') {
        result = result * 10.0f + (*p++ - '0');
        if (result > 144.0f)
            return 0;
    }
    if (*p == '.') {
        float scale = 0.1f;
        p++;
        while (*p >= '0' && *p <= '9') {
            result += (*p++ - '0') * scale;
            scale *= 0.1f;
        }
    }
    if (*p && *p != '\r' && *p != '\n' && *p != ' ')
        return 0;

    result *= sign;
    if (result < -30.0f && result > -144.0f)
        result = -30.0f;
    if (result > 0.0f)
        result = 0.0f;
    *value = result;
    return 1;
}

static int is_dmap_content_type(const char *content_type)
{
    const char type[] = "application/x-dmap-tagged";
    if (strncasecmp(content_type, type, sizeof(type) - 1))
        return 0;
    const char *suffix = content_type + sizeof(type) - 1;
    suffix += strspn(suffix, " \t");
    return *suffix == '\0' || *suffix == ';';
}

static http_response_t *conn_request(void *context, http_request_t *request)
{
    struct raop_connection *conn = context;
    const char *method = http_request_get_method(request);
    const char *cseq = http_request_get_header(request, "CSeq");
    const char *challenge = http_request_get_header(request, "Apple-Challenge");
    const char *content_type = http_request_get_header(request, "Content-Type");
    const char *status = "OK";
    char signature[512] = {0};
    char transport[192] = {0};
    char parameters[48];
    int code = 200;
    int body_length;
    const char *body = http_request_get_data(request, &body_length);
    int send_parameters = 0;
    int teardown = 0;

    if (!valid_cseq(cseq))
        return NULL;
    int challenge_error = 0;
    if (challenge) {
        challenge_error = strlen(challenge) > 24 ||
            rsakey_sign(conn->server->key, signature, sizeof(signature), challenge,
                        (uint8_t *)&conn->local.sin_addr.s_addr, 4, conn->server->mac, 6) != 0;
    }
    if (challenge_error) {
        code = 400;
    } else {
        set_sender(conn, request);
        if (!strcmp(method, "ANNOUNCE")) {
            code = announce(conn, request);
        } else if (!strcmp(method, "SETUP")) {
            const char *requested = http_request_get_header(request, "Transport");
            uint16_t control, timing, data;
            if (!conn->rtp) {
                code = 455;
            } else if (!requested || strncasecmp(requested, "RTP/AVP/UDP;", 12)) {
                code = 461;
            } else if (raop_rtp_setup(conn->rtp, &control, &timing, &data,
                                       transport_port(requested, "control_port"),
                                       transport_port(requested, "timing_port")) < 0) {
                code = 500;
            } else {
                snprintf(transport, sizeof(transport),
                         "RTP/AVP/UDP;unicast;mode=record;timing_port=%u;control_port=%u;server_port=%u",
                         (unsigned)timing, (unsigned)control, (unsigned)data);
            }
        } else if (!strcmp(method, "RECORD")) {
            if (!conn->rtp || raop_rtp_record(conn->rtp, sequence_header(request)) < 0)
                code = 455;
        } else if (!strcmp(method, "FLUSH") || !strcmp(method, "PAUSE")) {
            if (conn->rtp)
                raop_rtp_flush(conn->rtp, sequence_header(request));
            else
                code = 455;
        } else if (!strcmp(method, "SET_PARAMETER")) {
            if (conn->rtp && body && content_type) {
                if (!strcasecmp(content_type, "text/parameters") && parse_volume(body, &conn->volume))
                    raop_rtp_set_volume(conn->rtp, conn->volume);
                else if (is_dmap_content_type(content_type))
                    raop_rtp_set_metadata(conn->rtp, body, body_length);
            }
        } else if (!strcmp(method, "GET_PARAMETER")) {
            if (body && content_type && !strcasecmp(content_type, "text/parameters") &&
                !strncmp(body, "volume", 6)) {
                snprintf(parameters, sizeof(parameters), "volume: %.6f\r\n", (double)conn->volume);
                send_parameters = 1;
            }
        } else if (!strcmp(method, "TEARDOWN")) {
            teardown = 1;
        } else if (strcmp(method, "OPTIONS")) {
            code = 501;
        }
    }

    switch (code) {
    case 400: status = "Bad Request"; break;
    case 415: status = "Unsupported Media Type"; break;
    case 455: status = "Method Not Valid in This State"; break;
    case 461: status = "Unsupported Transport"; break;
    case 500: status = "Internal Server Error"; break;
    case 501: status = "Not Implemented"; break;
    }
    http_response_t *response = http_response_init("RTSP/1.0", code, status);
    if (!response)
        return NULL;
    http_response_add_header(response, "CSeq", cseq);
    http_response_add_header(response, "Apple-Jack-Status", "connected; type=analog");
    if (signature[0])
        http_response_add_header(response, "Apple-Response", signature);
    if (!strcmp(method, "OPTIONS")) {
        http_response_add_header(response, "Public",
                                 "ANNOUNCE, SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER");
    }
    if (transport[0]) {
        http_response_add_header(response, "Transport", transport);
        http_response_add_header(response, "Session", "DEADBEEF");
    }
    if (!strcmp(method, "RECORD") && code == 200)
        http_response_add_header(response, "Audio-Latency", "11025");
    if (teardown) {
        http_response_add_header(response, "Connection", "close");
        http_response_set_disconnect(response, 1);
    }
    if (send_parameters)
        http_response_add_header(response, "Content-Type", "text/parameters");
    http_response_finish(response, send_parameters ? parameters : NULL,
                         send_parameters ? (int)strlen(parameters) : 0);
    return response;
}

raop_t *raop_init(const raop_callbacks_t *callbacks, const char *pem)
{
    raop_t *raop = calloc(1, sizeof(*raop));
    if (!raop)
        return NULL;
    raop->callbacks = *callbacks;
    raop->key = rsakey_init_pem(pem);
    const httpd_callbacks_t handlers = {
        .opaque = raop, .conn_init = conn_init, .conn_request = conn_request, .conn_destroy = conn_destroy,
    };
    if (raop->key)
        raop->httpd = httpd_init(&handlers);
    if (!raop->httpd) {
        raop_destroy(raop);
        return NULL;
    }
    return raop;
}

int raop_start(raop_t *raop, unsigned short *port, const uint8_t mac[6])
{
    memcpy(raop->mac, mac, sizeof(raop->mac));
    return httpd_start(raop->httpd, port);
}

void raop_destroy(raop_t *raop)
{
    if (raop) {
        httpd_destroy(raop->httpd);
        rsakey_destroy(raop->key);
        free(raop);
    }
}
