/* Menu-bar Bluetooth status item (2.1d/f): adapter state, connected
 * devices and the keyboard's battery level, from btd's event stream. The
 * server never blocks on btd: it subscribes with a non-blocking socket,
 * asks for the full status (bounded wait) only when an event says something
 * changed, and retries every few seconds while btd is not running (it is
 * restarted by init after a crash). */
#include "server.h"
#include "btproto.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fd = -1;
static uint64_t next_try;
static bool dirty = true;
static char text[48];
static char inbuf[1024];
static size_t inlen;

int btstatus_fd(void) { return fd; }

static void refresh(void)
{
    static char st[4096];
    dirty = false;
    char t[48] = "";
    if (bt_request("status", st, sizeof st, 300) != 0 || !st[0]) {
        text[0] = 0;
        return;
    }
    bool on = strstr(st, "adapter state=on") != NULL, present = strncmp(st, "adapter state=absent", 20) != 0;
    int devices = 0, battery = -1;
    for (char *l = st; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        if (strncmp(l, "device ", 7) || !strstr(l, "connected=1") || strstr(l, "ready=0"))
            continue;
        devices++;
        char *b = strstr(l, "battery=");
        if (strstr(l, "kind=keyboard") && b && atoi(b + 8) >= 0)
            battery = atoi(b + 8);
    }
    if (!present)
        t[0] = 0;
    else if (!on)
        snprintf(t, sizeof t, "BT off");
    else if (battery >= 0)
        snprintf(t, sizeof t, "BT  Keyboard %d%%", battery);
    else if (devices)
        snprintf(t, sizeof t, "BT  %d connected", devices);
    else
        snprintf(t, sizeof t, "BT");
    if (strcmp(t, text)) {
        snprintf(text, sizeof text, "%s", t);
        TEST_EVENT("MENUBAR_BT text=%s", text[0] ? text : "-");
    }
}

/* Called once a second and when fd is readable; returns true if the text
 * changed (the caller redraws the menu bar). */
bool btstatus_poll(uint64_t now, bool readable)
{
    char before[48];
    snprintf(before, sizeof before, "%s", text);
    if (fd < 0 && now >= next_try) {
        fd = bt_subscribe();
        next_try = now + 3000;
        dirty = fd >= 0;
        if (fd < 0)
            text[0] = 0;
    }
    if (fd >= 0 && readable) {
        ssize_t n = read(fd, inbuf + inlen, sizeof inbuf - 1 - inlen);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            close(fd);
            fd = -1;
            text[0] = 0;
            next_try = now + 1000;
        } else if (n > 0) {
            inlen += (size_t)n;
            inbuf[inlen] = 0;
            char *nl;
            while ((nl = strchr(inbuf, '\n'))) {
                if (!strncmp(inbuf, "event ", 6))
                    dirty = true;
                size_t used = (size_t)(nl - inbuf) + 1;
                memmove(inbuf, nl + 1, inlen - used + 1);
                inlen -= used;
            }
            if (inlen >= sizeof inbuf - 1)
                inlen = 0;
        }
    }
    if (fd >= 0 && dirty)
        refresh();
    return strcmp(before, text) != 0;
}

const char *btstatus_text(void) { return text; }
