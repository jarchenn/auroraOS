/* 0.9f: SNTP client (RFC 4330). Queries an NTP server over UDP and steps the
 * wall clock (CLOCK_REALTIME, root only) to the server's time; the monotonic
 * clock is never touched.
 *
 *   sntp [-d SECONDS] <server-ip-or-name> [port]
 *
 * With -d it runs as a service: it re-synchronizes every SECONDS and keeps
 * running (retrying on failure). Prints one line per sync:
 *   sntp: server <ip>:<port> offset <ms> ms; wall clock set
 * and, for the tests, the marker @@SNTP (test builds). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <aurora.h>
#include <aurora09.h>

#define NTP_UNIX_DELTA 2208988800ull /* seconds from 1900 to 1970 */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int64_t now_wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t now_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* One query; returns 0 and sets *server_ms (Unix ms at the server's transmit
 * time, corrected by half the round trip) or -1. */
static int query(uint32_t ip, uint16_t port, int64_t *server_ms)
{
    int s = aurora_socket(AURORA_SOCK_UDP);
    if (s < 0)
        return -1;
    uint8_t pkt[48];
    memset(pkt, 0, sizeof pkt);
    pkt[0] = (0 << 6) | (4 << 3) | 3; /* LI 0, version 4, mode 3 (client) */
    int64_t t0 = now_mono_ms();
    if (aurora_sendto(s, pkt, sizeof pkt, ip, port) < 0) {
        close(s);
        return -1;
    }
    uint8_t resp[64];
    struct aurora_sockaddr from;
    long n = aurora_recvfrom(s, resp, sizeof resp, &from, 3000);
    int64_t t1 = now_mono_ms();
    close(s);
    if (n < 48)
        return -1;
    int mode = resp[0] & 7, stratum = resp[1];
    uint32_t tx_sec = rd32(resp + 40), tx_frac = rd32(resp + 44);
    if ((mode != 4 && mode != 5) || stratum == 0 || tx_sec == 0)
        return -1; /* not a server reply, or a kiss-o'-death */
    uint64_t unix_sec = (uint64_t)tx_sec - NTP_UNIX_DELTA;
    int64_t ms = (int64_t)unix_sec * 1000 + (int64_t)(((uint64_t)tx_frac * 1000) >> 32);
    *server_ms = ms + (t1 - t0) / 2;
    return 0;
}

static int sync_once(uint32_t ip, uint16_t port, const char *name)
{
    int64_t server_ms;
    if (query(ip, port, &server_ms) != 0) {
        printf("sntp: no valid reply from %s:%u\n", name, port);
        return -1;
    }
    int64_t before_wall = now_wall_ms(), before_mono = now_mono_ms();
    int64_t offset = server_ms - before_wall;
    struct aurora_timespec ts = { server_ms / 1000, (server_ms % 1000) * 1000000 };
    long r = aurora_clock_settime(AURORA_CLOCK_REALTIME, &ts);
    int64_t mono_jump = now_mono_ms() - before_mono; /* must stay ~0: only the wall clock moves */
    if (r < 0) {
        printf("sntp: cannot set the clock: %s\n", strerror((int)-r));
        return -1;
    }
    printf("sntp: server %s:%u offset %lld ms; wall clock set\n", name, port, (long long)offset);
    aurora_test_event("SNTP server=%s offset_ms=%lld wall_s=%lld mono_jump_ms=%lld", name, (long long)offset,
                      (long long)(now_wall_ms() / 1000), (long long)mono_jump);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int period = 0, i = 1;
    if (i + 1 < argc && !strcmp(argv[i], "-d")) {
        period = atoi(argv[i + 1]);
        i += 2;
    }
    if (i >= argc) {
        printf("usage: sntp [-d SECONDS] <server> [port]\n");
        return 2;
    }
    const char *name = argv[i];
    uint16_t port = (uint16_t)(i + 1 < argc ? atoi(argv[i + 1]) : 123);
    uint32_t ip;
    if (aurora_resolve(name, &ip, 4000)) {
        printf("sntp: %s: cannot resolve\n", name);
        if (!period)
            return 1;
    }
    if (!period)
        return sync_once(ip, port, name) == 0 ? 0 : 1;
    for (;;) { /* service mode */
        if (sync_once(ip, port, name) != 0)
            sleep(60);
        else
            sleep((unsigned)period);
    }
}
