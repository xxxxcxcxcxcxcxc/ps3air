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

#include <stdlib.h>

#include "compat.h"
#include "httpd.h"

#define MAX_CLIENTS 4

typedef struct {
    int fd;
    void *context;
    http_request_t *request;
} http_connection_t;

struct httpd_s {
    httpd_callbacks_t callbacks;
    http_connection_t clients[MAX_CLIENTS];
    int listener;
    int running;
    mutex_handle_t mutex;
    thread_handle_t worker;
};

static void close_client(httpd_t *server, http_connection_t *client)
{
    http_request_destroy(client->request);
    server->callbacks.conn_destroy(client->context);
    closesocket(client->fd);
    *client = (http_connection_t){ .fd = -1 };
}

static void accept_client(httpd_t *server)
{
    struct sockaddr_in local, remote;
    socklen_t local_len = sizeof(local), remote_len = sizeof(remote);
    int fd = accept(server->listener, (struct sockaddr *)&remote, &remote_len);
    if (fd < 0)
        return;

    for (int i = 0; fd < FD_SETSIZE && i < MAX_CLIENTS; i++) {
        http_connection_t *client = &server->clients[i];
        if (client->fd >= 0)
            continue;
        if (socket_nonblocking(fd) < 0 ||
            getsockname(fd, (struct sockaddr *)&local, &local_len) < 0)
            break;
#ifdef SO_NOSIGPIPE
        int enabled = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) < 0)
            break;
#endif
        client->context = server->callbacks.conn_init(server->callbacks.opaque, &local, &remote);
        if (!client->context)
            break;
        client->fd = fd;
        return;
    }
    closesocket(fd);
}

static int send_response(int fd, http_response_t *response)
{
    int bytes;
    int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    const char *data = http_response_get_data(response, &bytes);
    while (bytes > 0) {
        int sent = send(fd, data, bytes, flags);
        if (sent <= 0)
            return -1;
        data += sent;
        bytes -= sent;
    }
    return http_response_get_disconnect(response) ? -1 : 0;
}

static int process_client(httpd_t *server, http_connection_t *client)
{
    char buffer[4096];
    int bytes = recv(client->fd, buffer, sizeof(buffer), MSG_DONTWAIT);
    if (bytes <= 0)
        return -1;

    int offset = 0;
    while (offset < bytes) {
        if (!client->request) {
            client->request = http_request_init();
            if (!client->request)
                return -1;
        }
        int consumed = http_request_add_data(client->request, buffer + offset, bytes - offset);
        if (consumed <= 0 || http_request_has_error(client->request))
            return -1;
        offset += consumed;
        if (!http_request_is_complete(client->request))
            continue;

        http_response_t *response = server->callbacks.conn_request(client->context, client->request);
        http_request_destroy(client->request);
        client->request = NULL;
        if (!response)
            return -1;
        int result = send_response(client->fd, response);
        http_response_destroy(response);
        if (result < 0)
            return -1;
    }
    return 0;
}

THREAD_ENTRY(httpd_worker)
{
    THREAD_ARGUMENT(httpd_t, server);

    while (1) {
        MUTEX_LOCK(server->mutex);
        int running = server->running;
        MUTEX_UNLOCK(server->mutex);
        if (!running)
            break;

        fd_set read_fds;
        struct timeval timeout = { .tv_sec = 0, .tv_usec = 50000 };
        FD_ZERO(&read_fds);
        FD_SET(server->listener, &read_fds);
        int max_fd = server->listener;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            int fd = server->clients[i].fd;
            if (fd >= 0) {
                FD_SET(fd, &read_fds);
                if (fd > max_fd)
                    max_fd = fd;
            }
        }
        int ready = select(max_fd + 1, &read_fds, NULL, NULL, &timeout);
        if (ready < 0) {
            socket_retry_delay();
            continue;
        }
        if (!ready)
            continue;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            http_connection_t *client = &server->clients[i];
            if (client->fd >= 0 && FD_ISSET(client->fd, &read_fds) &&
                process_client(server, client) < 0)
                close_client(server, client);
        }
        if (FD_ISSET(server->listener, &read_fds))
            accept_client(server);
    }

    for (int i = 0; i < MAX_CLIENTS; i++)
        if (server->clients[i].fd >= 0)
            close_client(server, &server->clients[i]);
    THREAD_EXIT();
}

httpd_t *httpd_init(const httpd_callbacks_t *callbacks)
{
    httpd_t *server = calloc(1, sizeof(*server));
    if (!server)
        return NULL;
    if (mutex_init(&server->mutex)) {
        free(server);
        return NULL;
    }
    server->callbacks = *callbacks;
    server->listener = -1;
    for (int i = 0; i < MAX_CLIENTS; i++)
        server->clients[i].fd = -1;
    return server;
}

int httpd_start(httpd_t *server, unsigned short *port)
{
    server->listener = bound_socket(SOCK_STREAM, port);
    if (server->listener < 0)
        return -1;
    if (listen(server->listener, MAX_CLIENTS) < 0)
        goto failed;

    server->running = 1;
    if (THREAD_CREATE(server->worker, httpd_worker, server) == 0)
        return 0;
    server->running = 0;
failed:
    closesocket(server->listener);
    server->listener = -1;
    return -1;
}

void httpd_destroy(httpd_t *server)
{
    if (!server)
        return;
    if (server->listener >= 0) {
        MUTEX_LOCK(server->mutex);
        server->running = 0;
        MUTEX_UNLOCK(server->mutex);
        thread_join(server->worker);
        closesocket(server->listener);
    }
    MUTEX_DESTROY(server->mutex);
    free(server);
}
