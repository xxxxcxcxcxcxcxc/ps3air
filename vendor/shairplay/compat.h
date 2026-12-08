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

#ifndef COMPAT_H
#define COMPAT_H

#include <stdint.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <time.h>

#if defined(PS3AIR_PS3) || defined(__PPU__)
#include <sys/ppu_thread.h>
#include <sys/synchronization.h>
#include <sys/systime.h>
#include <net/net.h>

#define socket netSocket
#define bind netBind
#define getsockname netGetSockName
#define accept netAccept
#define listen netListen
#define closesocket netClose
#define recv netRecv
#define recvfrom netRecvFrom
#define send netSend
#define sendto netSendTo
#define select ps3air_select
#define setsockopt netSetSockOpt

struct ps3air_net_timeval {
    int64_t seconds;
    int64_t microseconds;
};

extern int ps3air_socketselect(int nfds, fd_set *readable, fd_set *writable, fd_set *errors,
                               struct ps3air_net_timeval *timeout);

static inline int ps3air_select(int nfds, fd_set *readable, fd_set *writable, fd_set *errors,
                                const struct timeval *timeout)
{
    struct ps3air_net_timeval wire_timeout;
    if (timeout) {
        wire_timeout.seconds = timeout->tv_sec;
        wire_timeout.microseconds = timeout->tv_usec;
    }
    return ps3air_socketselect(nfds, readable, writable, errors, timeout ? &wire_timeout : NULL);
}

typedef sys_ppu_thread_t thread_handle_t;
typedef sys_mutex_t mutex_handle_t;
#define THREAD_ENTRY(name) static void name(uint64_t argument)
#define THREAD_ARGUMENT(type, name) type *name = (type *)(uintptr_t)argument
#define THREAD_EXIT() sys_ppu_thread_exit(0)
#define THREAD_CREATE(handle, func, arg) \
    sys_ppu_thread_create(&(handle), func, (uintptr_t)(arg), 1100, 64 * 1024, \
                          SYS_PPU_THREAD_CREATE_JOINABLE, #func)
static inline void thread_join(thread_handle_t thread)
{
    uint64_t status;
    sys_ppu_thread_join(thread, &status);
}

static inline int mutex_init(mutex_handle_t *mutex)
{
    sys_mutex_attribute_t attr = {0};
    sys_mutex_attribute_initialize(attr);
    return sys_mutex_create(mutex, &attr);
}
#define MUTEX_LOCK(handle) sys_mutex_lock(handle, 0)
#define MUTEX_UNLOCK(handle) sys_mutex_unlock(handle)
#define MUTEX_DESTROY(handle) sys_mutex_destroy(handle)

static inline uint64_t ntp_now(void)
{
    u64 seconds = 0, nanoseconds = 0;
    sysGetCurrentTime(&seconds, &nanoseconds);
    return ((seconds + UINT64_C(2208988800)) << 32) | ((nanoseconds << 32) / 1000000000u);
}

#else
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#define closesocket close
typedef pthread_t thread_handle_t;
typedef pthread_mutex_t mutex_handle_t;
#define THREAD_ENTRY(name) static void *name(void *argument)
#define THREAD_ARGUMENT(type, name) type *name = argument
#define THREAD_EXIT() return NULL
#define THREAD_CREATE(handle, func, arg) pthread_create(&(handle), NULL, func, arg)
#define thread_join(handle) pthread_join(handle, NULL)
#define mutex_init(handle) pthread_mutex_init(handle, NULL)
#define MUTEX_LOCK(handle) pthread_mutex_lock(&(handle))
#define MUTEX_UNLOCK(handle) pthread_mutex_unlock(&(handle))
#define MUTEX_DESTROY(handle) pthread_mutex_destroy(&(handle))

static inline uint64_t ntp_now(void)
{
    struct timeval now = {0};
    gettimeofday(&now, NULL);
    return (((uint64_t)now.tv_sec + UINT64_C(2208988800)) << 32) |
           (((uint64_t)now.tv_usec << 32) / 1000000u);
}
#endif

static inline void ipv4_address(struct sockaddr_in *addr, uint32_t ip, unsigned short port)
{
    *addr = (struct sockaddr_in){0};
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(PS3AIR_PS3) || defined(__PPU__)
    addr->sin_len = sizeof(*addr);
#endif
    addr->sin_family = AF_INET;
    addr->sin_addr.s_addr = ip;
    addr->sin_port = htons(port);
}

static inline int socket_nonblocking(int fd)
{
#if defined(PS3AIR_PS3) || defined(__PPU__)
    int enabled = 1;
    return setsockopt(fd, SOL_SOCKET, SO_NBIO, &enabled, sizeof(enabled));
#else
    return fcntl(fd, F_SETFL, O_NONBLOCK);
#endif
}

static inline void socket_retry_delay(void)
{
#if defined(PS3AIR_PS3) || defined(__PPU__)
    sysUsleep(10000);
#else
    const struct timespec delay = { .tv_nsec = 10000000 };
    nanosleep(&delay, NULL);
#endif
}

static inline int bound_socket(int type, unsigned short *port)
{
    struct sockaddr_in address;
    socklen_t length = sizeof(address);
    int fd = socket(AF_INET, type, 0);

    if (fd < 0)
        return -1;
    ipv4_address(&address, htonl(INADDR_ANY), *port);
    int reuse = 1;
    if (fd >= FD_SETSIZE || socket_nonblocking(fd) < 0 ||
        (type == SOCK_STREAM && setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) ||
        bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        getsockname(fd, (struct sockaddr *)&address, &length) < 0) {
        closesocket(fd);
        return -1;
    }
    *port = ntohs(address.sin_port);
    return fd;
}

#endif
