/* pfctl: control the packet filter (1.5), after OpenBSD's pfctl.
 *   pfctl -f FILE      load a rule set (pf.conf syntax, docs/networking.md)
 *   pfctl -n -f FILE   only check the file
 *   pfctl -e | -d      enable / disable filtering
 *   pfctl -s rules | states | info
 *   pfctl -F states    flush the state table
 * Options combine left to right, e.g. `pfctl -f /system/etc/pf.conf -e`.
 * The parser is the kernel's portable one (kernel/net/pf.c), linked in. */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <aurora.h>
#include "net/pf.h"

static struct aurora_pf_rule rules[PF_MAX_RULES];
static struct aurora_pf_stateinfo states[PF_MAX_STATES];

static int load(const char *path, bool check_only)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("pfctl: %s: %s\n", path, strerror(errno));
        return 1;
    }
    static char text[32768];
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n < 0) {
        printf("pfctl: %s: %s\n", path, strerror(errno));
        return 1;
    }
    text[n] = 0;
    bool def_block = false;
    int line = 0;
    char err[128];
    int count = pf_parse(text, rules, PF_MAX_RULES, &def_block, &line, err, sizeof err);
    if (count < 0) {
        printf("pfctl: %s:%d: %s\n", path, line, err);
        return 1;
    }
    if (check_only) {
        printf("pfctl: %s: %d rules, default %s (not loaded)\n", path, count, def_block ? "block" : "pass");
        return 0;
    }
    if (aurora_pf(AURORA_PF_LOAD, rules, (uint64_t)count | (def_block ? AURORA_PF_DEFAULT_BLOCK : 0)) < 0) {
        printf("pfctl: load: %s\n", strerror(errno));
        return 1;
    }
    printf("pfctl: loaded %d rules from %s, default %s\n", count, path, def_block ? "block" : "pass");
    return 0;
}

static void addr_port(uint8_t af, const uint8_t a[16], uint16_t port, char *buf, size_t cap)
{
    char h[INET6_ADDRSTRLEN];
    if (af == 4) {
        inet_ntop(AF_INET, a + 12, h, sizeof h);
        snprintf(buf, cap, "%s:%u", h, port);
    } else {
        inet_ntop(AF_INET6, a, h, sizeof h);
        snprintf(buf, cap, "[%s]:%u", h, port);
    }
}

static int show(const char *what)
{
    if (!strcmp(what, "rules")) {
        long n = aurora_pf(AURORA_PF_GET_RULES, rules, PF_MAX_RULES);
        if (n < 0) {
            printf("pfctl: %s\n", strerror(errno));
            return 1;
        }
        for (long i = 0; i < n; i++) {
            char line[256];
            pf_format_rule(&rules[i], line, sizeof line);
            printf("@%ld %s\n", i, line);
        }
        return 0;
    }
    if (!strcmp(what, "states")) {
        long n = aurora_pf(AURORA_PF_GET_STATES, states, PF_MAX_STATES);
        if (n < 0) {
            printf("pfctl: %s\n", strerror(errno));
            return 1;
        }
        for (long i = 0; i < n; i++) {
            const struct aurora_pf_stateinfo *s = &states[i];
            char l[80], r[80];
            addr_port(s->af, s->laddr, s->lport, l, sizeof l);
            addr_port(s->af, s->raddr, s->rport, r, sizeof r);
            const char *p = s->proto == 6 ? "tcp" : s->proto == 17 ? "udp" : s->proto == 1 ? "icmp" : "icmp6";
            printf("%s %s %s %s %s packets=%llu expires=%us\n", p, s->dir == 1 ? "in" : "out", l,
                   s->dir == 1 ? "<-" : "->", r, (unsigned long long)s->packets, s->expires_ms / 1000);
        }
        printf("%ld states\n", n);
        return 0;
    }
    if (!strcmp(what, "info")) {
        struct aurora_pf_status st;
        if (aurora_pf(AURORA_PF_STATUS, &st, 0) < 0) {
            printf("pfctl: %s\n", strerror(errno));
            return 1;
        }
        printf("Status: %s  rules %u  default %s\n", st.enabled ? "Enabled" : "Disabled", st.nrules,
               st.default_block ? "block" : "pass");
        printf("states %u  passed %llu  blocked %llu  state-hits %llu  states-created %llu  implicit %llu  "
               "state-table-full %llu\n",
               st.nstates, (unsigned long long)st.passed, (unsigned long long)st.blocked,
               (unsigned long long)st.state_hits, (unsigned long long)st.states_created,
               (unsigned long long)st.implicit_passes, (unsigned long long)st.state_table_full);
        return 0;
    }
    printf("pfctl: -s rules|states|info\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: pfctl [-n] -f FILE | -e | -d | -s rules|states|info | -F states\n");
        return 2;
    }
    bool check_only = false;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-n"))
            check_only = true;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int r = 0;
        if (!strcmp(a, "-n")) {
            continue;
        } else if (!strcmp(a, "-f") && i + 1 < argc) {
            r = load(argv[++i], check_only);
        } else if (!strcmp(a, "-e") || !strcmp(a, "-d")) {
            if (aurora_pf(AURORA_PF_ENABLE, NULL, a[1] == 'e') < 0) {
                printf("pfctl: %s\n", strerror(errno));
                r = 1;
            } else {
                printf("pf %s\n", a[1] == 'e' ? "enabled" : "disabled");
            }
        } else if (!strcmp(a, "-s") && i + 1 < argc) {
            r = show(argv[++i]);
        } else if (!strcmp(a, "-F") && i + 1 < argc && !strcmp(argv[i + 1], "states")) {
            i++;
            if (aurora_pf(AURORA_PF_FLUSH, NULL, 0) < 0) {
                printf("pfctl: %s\n", strerror(errno));
                r = 1;
            } else {
                printf("pfctl: states flushed\n");
            }
        } else {
            printf("pfctl: unknown option %s\n", a);
            r = 2;
        }
        if (r)
            return r;
    }
    return 0;
}
