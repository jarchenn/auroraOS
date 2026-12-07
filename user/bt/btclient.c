/* Client side of the btd control protocol (btproto.h): used by the `bt`
 * command, Settings and the display server's menu-bar item. */
#include "btproto.h"
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long ms_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int has_final(const char *buf)
{
    /* the last complete line decides */
    const char *end = buf + strlen(buf);
    if (end == buf || end[-1] != '\n')
        return 0;
    const char *ls = end - 1;
    while (ls > buf && ls[-1] != '\n')
        ls--;
    return !strncmp(ls, "end", 3) || !strncmp(ls, "ok", 2) || !strncmp(ls, "error", 5) || !strncmp(ls, "pending", 7);
}

int bt_request(const char *req, char *out, unsigned cap, int timeout_ms)
{
    if (cap)
        out[0] = 0;
    int fd = aurora_local_connect(BT_SOCKET, O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t rl = strlen(req);
    if (write(fd, req, rl) != (ssize_t)rl || (rl && req[rl - 1] != '\n' && write(fd, "\n", 1) != 1)) {
        close(fd);
        return -1;
    }
    unsigned used = 0;
    long deadline = ms_now() + timeout_ms;
    while (used + 1 < cap) {
        long left = deadline - ms_now();
        if (left <= 0)
            break;
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, (int)left) <= 0)
            break;
        ssize_t n = read(fd, out + used, cap - 1 - used);
        if (n <= 0)
            break;
        used += (unsigned)n;
        out[used] = 0;
        if (has_final(out))
            break;
    }
    close(fd);
    return 0;
}

int bt_subscribe(void)
{
    int fd = aurora_local_connect(BT_SOCKET, O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (write(fd, "subscribe\n", 10) != 10) {
        close(fd);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return fd;
}
