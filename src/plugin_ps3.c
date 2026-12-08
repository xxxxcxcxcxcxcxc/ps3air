#include "audio_ps3.h"
#include "mdns.h"
#include "player.h"
#include "ps3air_import.h"
#include "receiver.h"

#include <arpa/inet.h>
#include <cell/fs/cell_fs_file_api.h>
#include <math.h>
#include <string.h>
#include <sys/lv2_syscall.h>
#include <sys/moduleexport.h>
#include <sys/ppu_thread.h>
#include <sys/prx.h>
#include <sys/synchronization.h>
#include <sys/systime.h>
#include <sys/timer.h>

#define CONFIG_PATH "/dev_hdd0/ps3air.conf"
#define RAOP_PORT 5000
#define AUDIO_IDLE_MS 1500
#define AUDIO_RETRY_MS 2000

extern uint32_t vshmain_EB757101(void);
extern int32_t vshtask_A02D46E7(int32_t arg, const char *message);
extern int32_t netctl_main_9A528B81(int32_t length, char *ip);
PS3AIR_DECLARE_IMPORT(netctl_main_9A528B81);
PS3AIR_DECLARE_IMPORT(vshtask_A02D46E7);

SYS_MODULE_INFO(ps3air, 0, 0, 8);
SYS_MODULE_START(ps3air_start);
SYS_MODULE_STOP(ps3air_stop);

static struct ps3air_player player;
static sys_mutex_t player_mutex;
static sys_ppu_thread_t supervisor_thread;
static bool supervisor_started;
static uint32_t stopping;

static uint64_t last_pcm_ms;
static uint64_t timebase_frequency;

static uint64_t monotonic_ms(void)
{
    uint64_t ticks;
    __asm__ __volatile__("mftb %0" : "=r"(ticks));
    return (ticks / timebase_frequency) * 1000 +
           (ticks % timebase_frequency) * 1000 / timebase_frequency;
}

static void stream_start(void *ctx)
{
    (void)ctx;
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_begin(&player);
    last_pcm_ms = 0;
    sys_mutex_unlock(player_mutex);
}

static void stream_stop(void *ctx)
{
    (void)ctx;
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_end(&player);
    last_pcm_ms = 0;
    sys_mutex_unlock(player_mutex);
}

static void stream_flush(void *ctx)
{
    (void)ctx;
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_flush(&player);
    sys_mutex_unlock(player_mutex);
}

static void stream_pcm(void *ctx, const int16_t *samples, size_t frames)
{
    (void)ctx;
    if (!frames)
        return;

    uint64_t now = monotonic_ms();
    sys_mutex_lock(player_mutex, 0);
    last_pcm_ms = now;
    ps3air_player_push(&player, samples, frames);
    sys_mutex_unlock(player_mutex);
}

static void stream_metadata(void *ctx, const char *title, const char *artist, const char *sender)
{
    (void)ctx;
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_metadata(&player, title, artist, sender);
    sys_mutex_unlock(player_mutex);
}

static void stream_volume(void *ctx, float db)
{
    (void)ctx;
    float gain = 0.0f;
    if (db >= 0.0f)
        gain = 1.0f;
    else if (db > -144.0f)
        gain = powf(10.0f, db / 20.0f);
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_set_gain(&player, gain);
    sys_mutex_unlock(player_mutex);
}

static const receiver_callbacks_t receiver_callbacks = {
    .stream_start = stream_start,
    .stream_stop = stream_stop,
    .stream_flush = stream_flush,
    .pcm = stream_pcm,
    .metadata = stream_metadata,
    .volume = stream_volume,
};

static void output_enabled(bool enabled)
{
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_set_output(&player, enabled);
    sys_mutex_unlock(player_mutex);
}

static void render_audio(float *samples, size_t frames)
{
    sys_mutex_lock(player_mutex, 0);
    ps3air_player_render(&player, samples, frames);
    sys_mutex_unlock(player_mutex);
}

static bool load_mix_setting(void)
{
    int fd;
    char contents[512];
    uint64_t length = 0;
    if (cellFsOpen(CONFIG_PATH, CELL_FS_O_RDONLY, &fd, NULL, 0) != 0)
        return false;
    int rc = cellFsRead(fd, contents, sizeof(contents), &length);
    cellFsClose(fd);
    if (rc != 0 || length >= sizeof(contents))
        return false;

    const char *end = contents + length;
    for (const char *line = contents; line < end;) {
        const char *newline = memchr(line, '\n', (size_t)(end - line));
        const char *line_end = newline ? newline : end;
        const char *trimmed = line_end;
        while (trimmed > line && (trimmed[-1] == '\r' || trimmed[-1] == ' ' || trimmed[-1] == '\t'))
            --trimmed;
        if (trimmed - line == 11 && memcmp(line, "in_game=mix", 11) == 0)
            return true;
        line = newline ? newline + 1 : end;
    }
    return false;
}

struct local_address {
    uint8_t ipv4[4];
    uint8_t mac[6];
};

static void read_console_mac(uint8_t mac[6])
{
    /* The VSH system information reports the MAC in bytes 13 through 18. */
    uint8_t data[19] = {0};
    lv2syscall3(726, 0x103f, (uintptr_t)data, sizeof(data));
    if ((int32_t)p1 == 0)
        memcpy(mac, data + 13, 6);
}

static bool local_address(struct local_address *address, const uint8_t mac[6])
{
    char ip[16] = {0};
    struct in_addr ipv4;
    const uint8_t empty_mac[6] = {0};
    netctl_main_9A528B81(sizeof(ip), ip);
    ip[sizeof(ip) - 1] = '\0';
    if (inet_pton(AF_INET, ip, &ipv4) != 1 || !ipv4.s_addr)
        return false;
    memcpy(address->ipv4, &ipv4.s_addr, sizeof(address->ipv4));
    if (memcmp(mac, empty_mac, sizeof(empty_mac)) == 0) {
        /* RAOP needs a six-byte identity that matches our mDNS record. */
        address->mac[0] = 0x02;
        address->mac[1] = 0x53;
        memcpy(address->mac + 2, address->ipv4, sizeof(address->ipv4));
    } else {
        memcpy(address->mac, mac, sizeof(address->mac));
    }
    return true;
}

struct airplay_services {
    struct ps3air_mdns mdns;
    struct local_address address;
    receiver_t *receiver;
    bool advertising;
};

static void stop_airplay(struct airplay_services *services)
{
    ps3air_mdns_stop(&services->mdns);
    services->advertising = false;
    if (services->receiver) {
        receiver_stop(services->receiver);
        services->receiver = NULL;
    }
}

static void refresh_airplay(struct airplay_services *services, const uint8_t mac[6], uint64_t now_ms)
{
    struct local_address address;
    if (!local_address(&address, mac)) {
        stop_airplay(services);
        return;
    }
    if (memcmp(&address, &services->address, sizeof(address)) != 0) {
        stop_airplay(services);
        services->address = address;
    }
    if (!services->receiver) {
        services->receiver = receiver_start(RAOP_PORT, address.mac, &receiver_callbacks, NULL);
        if (!services->receiver)
            services->receiver = receiver_start(0, address.mac, &receiver_callbacks, NULL);
    }
    if (services->receiver && !services->advertising) {
        services->advertising = ps3air_mdns_start(&services->mdns, address.ipv4, address.mac,
                                                 receiver_port(services->receiver), now_ms) == 0;
    }
}

static void close_output(struct ps3air_audio *audio)
{
    output_enabled(false);
    ps3air_audio_close(audio);
}

static void supervisor(uint64_t unused)
{
    (void)unused;
    struct ps3air_audio audio = {0};
    struct airplay_services services = {0};
    ps3air_mdns_init(&services.mdns);
    ps3air_player_init(&player);
    timebase_frequency = sysGetTimebaseFrequency();
    if (!timebase_frequency)
        sys_ppu_thread_exit(1);
    last_pcm_ms = 0;

    uint64_t network_at = 0;
    uint64_t settings_at = 0;
    uint64_t mode_at = 0;
    uint64_t retry_at = 0;
    bool mix_in_game = false;
    bool in_game = true;
    uint8_t mac[6] = {0};
    read_console_mac(mac);

    while (!__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
        uint64_t now = monotonic_ms();
        if (now >= network_at) {
            refresh_airplay(&services, mac, now);
            network_at = now + 1000;
        }
        if (now >= settings_at) {
            mix_in_game = load_mix_setting();
            settings_at = now + 2000;
        }
        if (now >= mode_at) {
            bool mode = vshmain_EB757101() != 0;
            if (mode != in_game) {
                close_output(&audio);
                retry_at = now + 250;
                in_game = mode;
            }
            mode_at = now + 100;
        }
        ps3air_mdns_poll(&services.mdns, now);

        char notice[PS3AIR_NOTICE_SIZE];
        sys_mutex_lock(player_mutex, 0);
        bool playing = player.active && last_pcm_ms &&
                       (now < last_pcm_ms || now - last_pcm_ms < AUDIO_IDLE_MS);
        bool show_notice = ps3air_player_notice(&player, now, notice);
        sys_mutex_unlock(player_mutex);
        if (show_notice && PS3AIR_IMPORT_BOUND(vshtask_A02D46E7))
            vshtask_A02D46E7(0, notice);

        if (!playing || (in_game && !mix_in_game)) {
            if (audio.open)
                close_output(&audio);
        } else if (!audio.open && now >= retry_at) {
            if (ps3air_audio_open(&audio, now))
                output_enabled(true);
            else
                retry_at = now + AUDIO_RETRY_MS;
        }
        if (audio.open && !ps3air_audio_poll(&audio, now, render_audio)) {
            close_output(&audio);
            retry_at = now + AUDIO_RETRY_MS;
        }
        sys_timer_usleep(audio.open ? 1800 : 25000);
    }
    close_output(&audio);
    stop_airplay(&services);
    sys_ppu_thread_exit(0);
}

/* The entry ABI follows PS3DK's MIT-licensed VSH plugin sample. Cobra/HEN
 * starts its entry thread with no libc TLS and no return address to call. */
static bool bare_entry(uintptr_t link)
{
    uint64_t tls;
    __asm__ __volatile__("mr %0, 13" : "=r"(tls));
    return !link || (link & 3) || (uint32_t)link == 0xbadadd00u ||
           tls < 0x7000 || tls > UINT32_MAX;
}

static void __attribute__((noreturn)) entry_exit(uint64_t result)
{
    lv2syscall1(41, result);
    __builtin_unreachable();
}

static void report_stop_result(int result)
{
    uint64_t options[5] = {sizeof(options), 2, 0, (uint64_t)result, 0};
    int32_t module;
    {
        lv2syscall1(461, (uintptr_t)&stopping);
        module = (int32_t)p1;
    }
    if (module >= 0) {
        lv2syscall3(482, (uint32_t)module, 0, (uintptr_t)options);
        (void)p1;
    }
}

int ps3air_start(size_t args, void *argp)
{
    (void)args;
    (void)argp;
    bool bare = bare_entry((uintptr_t)__builtin_return_address(0));
    supervisor_started = false;
    if (!PS3AIR_IMPORT_BOUND(netctl_main_9A528B81)) {
        if (bare)
            entry_exit(SYS_PRX_NO_RESIDENT);
        return SYS_PRX_NO_RESIDENT;
    }
    sys_mutex_attribute_t attr;
    sys_mutex_attribute_initialize(attr);
    attr.attr_protocol = SYS_SYNC_PRIORITY_INHERIT;
    int rc = sys_mutex_create(&player_mutex, &attr);
    if (rc == 0) {
        __atomic_store_n(&stopping, 0, __ATOMIC_RELEASE);
        rc = sys_ppu_thread_create(&supervisor_thread, supervisor, 0, 2000, 0x8000,
                                   SYS_PPU_THREAD_CREATE_JOINABLE, "ps3air");
        if (rc != 0)
            sys_mutex_destroy(player_mutex);
        else
            supervisor_started = true;
    }
    int result = rc == 0 ? SYS_PRX_RESIDENT : SYS_PRX_NO_RESIDENT;
    if (bare)
        entry_exit(result);
    return result;
}

int ps3air_stop(size_t args, void *argp)
{
    (void)args;
    (void)argp;
    bool bare = bare_entry((uintptr_t)__builtin_return_address(0));
    uint64_t exit_code;
    __atomic_store_n(&stopping, 1, __ATOMIC_RELEASE);
    int rc = 0;
    if (supervisor_started) {
        rc = sys_ppu_thread_join(supervisor_thread, &exit_code);
        if (rc == 0) {
            sys_mutex_destroy(player_mutex);
            supervisor_started = false;
        }
    }
    int result = rc == 0 ? SYS_PRX_STOP_OK : SYS_PRX_STOP_FAIL;
    if (bare) {
        report_stop_result(result);
        entry_exit(result);
    }
    return result;
}
