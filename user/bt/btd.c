/* btd: the Bluetooth host-stack service (2.1, D-2.1-1/4).
 *
 * Runs as root, started and restarted by init (the supervisor until 2.0c).
 * It owns the adapter's raw USB interface (/dev/usbraw<N>), feeds the
 * portable host stack (user/bt/host.c), injects HID input through
 * /dev/inputinject, keeps the bond store (bondstore.c), and serves user
 * interfaces and pairing agents on the local socket "bt" (a line protocol,
 * docs/bluetooth.md). Killing it drops the connections: the kernel closes
 * /dev/usbraw0 and /dev/inputinject with the process, and closing the last
 * injector releases any key or button still held (input_dev.c), so even a
 * SIGKILL mid-keystroke leaves no stuck key; on SIGTERM btd releases them
 * itself. A restarted btd resets the controller and the devices reconnect. */
#include "host.h"
#include "bondstore.h"
#include "btproto.h"
#include <aurora.h>
#include <aurora09.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS 8

/* btaudio.c (2.2): the mixer's Bluetooth output */
void btaudio_init(struct bt_host *h);
void btaudio_event(void *ctx, int ev, int arg, const char *addr, const char *name);
void btaudio_mixer_ready(void);
void btaudio_tick(void);
int btaudio_fd(void);
int btaudio_timeout_ms(void);
size_t btaudio_status(char *out, size_t cap);

static struct bt_host H;
static int raw_fd = -1, inj_fd = -1, listen_fd = -1;
static struct aurora_usbraw_info info;
static struct {
    int fd;
    bool events;
    char buf[512];
    size_t len;
} clients[MAX_CLIENTS];
static char store_path[160];
static volatile sig_atomic_t stop;
static uint8_t *fw_data;
static size_t fw_len;
static char fw_name[96];

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- platform callbacks ------------------------------------------------------------ */

static int pf_control(void *ctx, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                      uint16_t len, int *actual)
{
    (void)ctx;
    struct aurora_usbraw_control c;
    memset(&c, 0, sizeof c);
    c.reqtype = reqtype;
    c.request = req;
    c.value = value;
    c.index = index;
    c.length = len;
    c.timeout_ms = 2000;
    c.data = (uint64_t)(uintptr_t)data;
    if (raw_fd < 0 || ioctl(raw_fd, AURORA_USBRAW_CONTROL, &c) != 0)
        return -errno;
    if (actual)
        *actual = c.actual;
    return 0;
}

static int pf_bulk_out(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    uint8_t rec[4 + 1100];
    if (len > 1100 || raw_fd < 0)
        return -1;
    struct aurora_usbraw_rec h = { info.ep_bulk_out, 0, (uint16_t)len };
    memcpy(rec, &h, 4);
    memcpy(rec + 4, data, len);
    return write(raw_fd, rec, 4 + len) == (ssize_t)(4 + len) ? 0 : -1;
}

static uint64_t pf_now(void *ctx)
{
    (void)ctx;
    return now_ms();
}

static void pf_sleep(void *ctx, unsigned ms)
{
    (void)ctx;
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void pf_random(void *ctx, uint8_t *b, size_t n)
{
    (void)ctx;
    while (n) {
        long r = aurora_getrandom(b, n, 0); /* blocks until the CSPRNG is seeded (0.9f) */
        if (r <= 0)
            continue;
        b += r;
        n -= (size_t)r;
    }
}

static void pf_input(void *ctx, const struct aurora_input_event *ev, int n)
{
    (void)ctx;
    if (inj_fd >= 0 && write(inj_fd, ev, (size_t)n * sizeof *ev) < 0)
        fprintf(stderr, "btd: input injection failed: %s\n", strerror(errno));
}

static void pf_log(void *ctx, int level, const char *msg)
{
    (void)ctx;
    static const char *const lv[] = { "debug", "info", "warning", "error" };
    if (level == BT_LOG_DEBUG)
        return;
    printf("btd: %s%s%s\n", level >= BT_LOG_WARN ? lv[level & 3] : "", level >= BT_LOG_WARN ? ": " : "", msg);
}

static void client_send(int i, const char *line)
{
    if (clients[i].fd < 0)
        return;
    size_t n = strlen(line);
    if (write(clients[i].fd, line, n) != (ssize_t)n) {
        close(clients[i].fd);
        clients[i].fd = -1;
    }
}

static void pf_notify(void *ctx, const char *line)
{
    (void)ctx;
    aurora_test_event("BT %s", line);
    char m[240];
    snprintf(m, sizeof m, "event %s\n", line);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].fd >= 0 && clients[i].events)
            client_send(i, m);
}

static bool pf_save(void *ctx, const struct bt_bond *b, int n)
{
    (void)ctx;
    return bt_store_save(store_path, b, n);
}

static bool pf_firmware(void *ctx, const char *name, const uint8_t **data, size_t *len)
{
    (void)ctx;
    if (fw_data && !strcmp(name, fw_name)) {
        *data = fw_data;
        *len = fw_len;
        return true;
    }
    char path[160];
    snprintf(path, sizeof path, "/system/firmware/%s", name);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    if (fstat(fd, &st) || st.st_size <= 0 || st.st_size > 4 * 1024 * 1024) {
        close(fd);
        return false;
    }
    free(fw_data);
    fw_data = malloc((size_t)st.st_size);
    fw_len = 0;
    while (fw_data && fw_len < (size_t)st.st_size) {
        ssize_t r = read(fd, fw_data + fw_len, (size_t)st.st_size - fw_len);
        if (r <= 0)
            break;
        fw_len += (size_t)r;
    }
    close(fd);
    if (!fw_data || fw_len != (size_t)st.st_size) {
        free(fw_data);
        fw_data = NULL;
        return false;
    }
    snprintf(fw_name, sizeof fw_name, "%s", name);
    *data = fw_data;
    *len = fw_len;
    return true;
}

static int pf_reset(void *ctx)
{
    (void)ctx;
    if (raw_fd < 0 || ioctl(raw_fd, AURORA_USBRAW_RESET, 0) != 0)
        return -1;
    ioctl(raw_fd, AURORA_USBRAW_INFO, &info);
    return 0;
}

/* ---- the adapter ------------------------------------------------------------------- */

static bool open_adapter(void)
{
    for (int n = 0; n < 2; n++) {
        char p[24];
        snprintf(p, sizeof p, "/dev/usbraw%d", n);
        int fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (ioctl(fd, AURORA_USBRAW_INFO, &info) != 0) {
            close(fd);
            continue;
        }
        raw_fd = fd;
        printf("btd: adapter %04x:%04x \"%s\" on %s (class %02x/%02x/%02x)\n", info.vendor, info.product, info.name, p,
               info.cls, info.sub, info.proto);
        aurora_test_event("BT_ADAPTER vid=%04x pid=%04x node=%d", info.vendor, info.product, n);
        struct bt_platform pf = { NULL, pf_control, pf_bulk_out, pf_now, pf_sleep, pf_random, pf_input,
                                  pf_log, pf_notify, pf_save, pf_firmware, pf_reset, btaudio_event };
        struct bt_bond bonds[BT_MAX_BONDS];
        int nb = bt_store_load(store_path, bonds, BT_MAX_BONDS);
        bt_host_init(&H, &pf, info.vendor, info.product);
        btaudio_init(&H);
        if (nb > 0)
            bt_host_set_bonds(&H, bonds, nb);
        memset(bonds, 0, sizeof bonds);
        printf("btd: %d bond%s loaded from %s\n", nb < 0 ? 0 : nb, nb == 1 ? "" : "s", store_path);
        bt_host_power(&H, true);
        return true;
    }
    return false;
}

static void lost_adapter(const char *why)
{
    printf("btd: adapter gone (%s)\n", why);
    aurora_test_event("BT_ADAPTER_GONE");
    btaudio_event(NULL, BT_AUDIO_GONE, 0, "", ""); /* 2.2: the mixer falls back to the speakers */
    /* Release whatever keys the devices were holding. */
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (H.conns[i].used) {
            struct aurora_input_event ev[24];
            int k = hidmap_release_all(&H.conns[i].hid, ev, 24);
            if (k)
                pf_input(NULL, ev, k);
            H.conns[i].used = false;
        }
    close(raw_fd);
    raw_fd = -1;
    pf_notify(NULL, "state off");
}

static void read_adapter(void)
{
    uint8_t buf[8192];
    for (int rounds = 0; rounds < 16; rounds++) {
        ssize_t n = read(raw_fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR)
                return;
            lost_adapter(strerror(errno));
            return;
        }
        if (n == 0)
            return;
        for (ssize_t off = 0; off + 4 <= n;) {
            struct aurora_usbraw_rec r;
            memcpy(&r, buf + off, 4);
            if (off + 4 + r.len > n)
                break;
            if (!r.status)
                bt_host_usb_in(&H, r.ep == info.ep_intr_in ? BT_REC_EVENT : BT_REC_ACL, buf + off + 4, r.len);
            off += 4 + r.len;
        }
    }
}

/* ---- clients ----------------------------------------------------------------------- */

static void reply(int i, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void reply(int i, const char *fmt, ...)
{
    char m[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    client_send(i, m);
}

static void command(int i, char *line)
{
    char *argv[8];
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < 8; t = strtok(NULL, " \t"))
        argv[argc++] = t;
    if (!argc)
        return;
    bt_addr_t a;
    bool have_addr = argc >= 2 && bt_addr_parse(argv[1], &a);
    if (!strcmp(argv[0], "status")) {
        static char s[4096];
        if (raw_fd < 0) {
            reply(i, "adapter state=absent\nend\n");
            return;
        }
        size_t k = bt_host_status(&H, s, sizeof s);
        if (k < sizeof s)
            bt_host_audio_status(&H, s + k, sizeof s - k); /* 2.2: one "audio ..." line */
        client_send(i, s);
        client_send(i, "end\n");
    } else if (!strcmp(argv[0], "audio")) { /* 2.2: the stream and the output's statistics */
        static char s[1024];
        size_t k = raw_fd >= 0 ? bt_host_audio_status(&H, s, sizeof s) : 0;
        btaudio_status(s + k, sizeof s - k);
        client_send(i, s);
        client_send(i, "end\n");
    } else if (!strcmp(argv[0], "subscribe") || !strcmp(argv[0], "agent")) {
        clients[i].events = true;
        reply(i, "ok\n");
    } else if (raw_fd < 0) {
        reply(i, "error no adapter\n");
    } else if (!strcmp(argv[0], "power") && argc == 2) {
        bt_host_power(&H, !strcmp(argv[1], "on"));
        reply(i, "ok\n");
    } else if (!strcmp(argv[0], "discover") && argc == 2) {
        reply(i, bt_host_discover(&H, !strcmp(argv[1], "on")) ? "error adapter is off\n" : "ok\n");
    } else if (!strcmp(argv[0], "pair") && have_addr) {
        const char *why;
        if (bt_host_pair(&H, &a, &why))
            reply(i, "error %s\n", why);
        else
            reply(i, "ok\n");
    } else if (!strcmp(argv[0], "forget") && have_addr) {
        reply(i, bt_host_forget(&H, &a) ? "error not paired\n" : "ok\n");
    } else if (!strcmp(argv[0], "connect") && have_addr) { /* 2.2: page a bonded headset */
        reply(i, bt_host_connect(&H, &a) ? "error not a paired audio device\n" : "ok\n");
    } else if (!strcmp(argv[0], "disconnect") && have_addr) {
        reply(i, bt_host_disconnect(&H, &a) ? "error not connected\n" : "ok\n");
    } else if (!strcmp(argv[0], "passkey") && have_addr && argc == 3) {
        reply(i, bt_host_passkey_reply(&H, &a, (uint32_t)strtoul(argv[2], NULL, 10)) ? "error no passkey wanted\n"
                                                                                       : "ok\n");
    } else if (!strcmp(argv[0], "confirm") && have_addr && argc == 3) {
        reply(i, bt_host_confirm_reply(&H, &a, !strcmp(argv[2], "yes")) ? "error nothing to confirm\n" : "ok\n");
    } else if (!strcmp(argv[0], "l2test") && have_addr && argc == 5) {
        int r = bt_host_l2test(&H, &a, (uint16_t)strtoul(argv[2], NULL, 0), (uint16_t)atoi(argv[3]), atoi(argv[4]));
        reply(i, r < 0 ? "error l2test failed (%d)\n" : r ? "pending\n" : "ok\n", r);
    } else {
        reply(i, "error unknown command\n");
    }
}

static void read_client(int i)
{
    char tmp[256];
    ssize_t n = read(clients[i].fd, tmp, sizeof tmp);
    if (n <= 0) {
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        close(clients[i].fd);
        clients[i].fd = -1;
        return;
    }
    for (ssize_t k = 0; k < n; k++) {
        char ch = tmp[k];
        if (ch == '\n' || ch == '\r') {
            clients[i].buf[clients[i].len] = 0;
            if (clients[i].len)
                command(i, clients[i].buf);
            clients[i].len = 0;
            if (clients[i].fd < 0)
                return;
        } else if (clients[i].len + 1 < sizeof clients[i].buf) {
            clients[i].buf[clients[i].len++] = ch;
        }
    }
}

static void on_term(int s)
{
    (void)s;
    stop = 1;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    for (int i = 0; i < MAX_CLIENTS; i++)
        clients[i].fd = -1;
    if (getuid() != 0)
        fprintf(stderr, "btd: warning: not root; the adapter and the bond store are root-only\n");
    if (!bt_store_path(BT_STORE_SYSTEM, 0, store_path, sizeof store_path) || bt_store_prepare(store_path) != 0)
        fprintf(stderr, "btd: warning: bond store %s unavailable: %s\n", store_path, strerror(errno));
    inj_fd = open("/dev/inputinject", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (inj_fd < 0)
        fprintf(stderr, "btd: warning: /dev/inputinject: %s (no Bluetooth input)\n", strerror(errno));
    listen_fd = aurora_local_listen(BT_SOCKET, 8, O_CLOEXEC | O_NONBLOCK);
    if (listen_fd < 0)
        fprintf(stderr, "btd: cannot listen on \"%s\": %s\n", BT_SOCKET, strerror(errno));
    printf("btd: started (pid %d)\n", (int)getpid());
    aurora_test_event("BTD_START pid=%d", (int)getpid());
    uint64_t next_probe = 0;
    while (!stop) {
        uint64_t now = now_ms();
        if (raw_fd < 0 && now >= next_probe) {
            if (!open_adapter())
                next_probe = now + 1000;
        }
        struct pollfd p[3 + MAX_CLIENTS];
        int who[3 + MAX_CLIENTS];
        int n = 0;
        if (raw_fd >= 0) {
            p[n] = (struct pollfd){ raw_fd, POLLIN, 0 };
            who[n++] = -1;
        }
        if (inj_fd >= 0) {
            p[n] = (struct pollfd){ inj_fd, POLLIN, 0 };
            who[n++] = -2;
        }
        if (listen_fd >= 0) {
            p[n] = (struct pollfd){ listen_fd, POLLIN, 0 };
            who[n++] = -3;
        }
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i].fd >= 0) {
                p[n] = (struct pollfd){ clients[i].fd, POLLIN, 0 };
                who[n++] = i;
            }
        if (btaudio_fd() >= 0) { /* 2.2: PCM from the mixer */
            p[n] = (struct pollfd){ btaudio_fd(), POLLIN, 0 };
            who[n++] = -4;
        }
        poll(p, (nfds_t)n, raw_fd >= 0 ? btaudio_timeout_ms() : 50);
        for (int k = 0; k < n; k++) {
            if (!p[k].revents)
                continue;
            if (who[k] == -1) {
                if (p[k].revents & (POLLERR | POLLHUP | POLLNVAL))
                    lost_adapter("device removed or reset elsewhere");
                else
                    read_adapter();
            } else if (who[k] == -2) {
                uint8_t leds;
                if (read(inj_fd, &leds, 1) == 1 && raw_fd >= 0)
                    bt_host_set_leds(&H, leds);
            } else if (who[k] == -4) {
                btaudio_mixer_ready();
            } else if (who[k] == -3) {
                int fd = aurora_accept(listen_fd, O_CLOEXEC | O_NONBLOCK);
                int slot = -1;
                for (int i = 0; i < MAX_CLIENTS && slot < 0 && fd >= 0; i++)
                    if (clients[i].fd < 0)
                        slot = i;
                if (slot < 0) {
                    if (fd >= 0)
                        close(fd);
                } else {
                    clients[slot].fd = fd;
                    clients[slot].events = false;
                    clients[slot].len = 0;
                }
            } else if (clients[who[k]].fd >= 0) {
                read_client(who[k]);
            }
        }
        if (raw_fd >= 0) {
            bt_host_tick(&H);
            btaudio_tick();
        }
    }
    /* SIGTERM: release held keys and say goodbye to the devices. */
    printf("btd: stopping\n");
    if (raw_fd >= 0) {
        bt_host_power(&H, false);
        for (int i = 0; i < 20; i++) {
            read_adapter();
            pf_sleep(NULL, 10);
        }
        lost_adapter("service stopped");
    }
    return 0;
}
