/* 1.5: BSD sockets, address conversion, getaddrinfo and syslog on Aurora's
 * dual-stack socket calls (aurora_abi.h, SYS_SOCKET2..SYS_RESOLVE2).
 *
 * Every sockaddr crosses the system-call boundary as a struct
 * aurora_sockaddr6 (IPv4 as ::ffff:a.b.c.d); this file converts to and
 * from sockaddr_in / sockaddr_in6. */
#include "sys.h"
#include <aurora.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <net/if.h>
#include <syslog.h>
#include <sys/random.h>
#include <termios.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

const struct in6_addr in6addr_any = IN6ADDR_ANY_INIT;
const struct in6_addr in6addr_loopback = IN6ADDR_LOOPBACK_INIT;
int h_errno;

/* ---- sockaddr conversion ------------------------------------------------------- */

static int to_native(const struct sockaddr *sa, socklen_t len, struct aurora_sockaddr6 *out)
{
    memset(out, 0, sizeof *out);
    if (!sa || len < sizeof(sa_family_t)) {
        errno = EINVAL;
        return -1;
    }
    if (sa->sa_family == AF_INET) {
        if (len < sizeof(struct sockaddr_in)) {
            errno = EINVAL;
            return -1;
        }
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
        out->family = AURORA_AF_INET;
        out->port = ntohs(in->sin_port);
        out->addr[10] = out->addr[11] = 0xff;
        memcpy(out->addr + 12, &in->sin_addr.s_addr, 4);
        return 0;
    }
    if (sa->sa_family == AF_INET6) {
        if (len < sizeof(struct sockaddr_in6)) {
            errno = EINVAL;
            return -1;
        }
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        out->family = AURORA_AF_INET6;
        out->port = ntohs(in6->sin6_port);
        out->scope_id = in6->sin6_scope_id;
        memcpy(out->addr, in6->sin6_addr.s6_addr, 16);
        return 0;
    }
    errno = EAFNOSUPPORT;
    return -1;
}

static bool mapped(const uint8_t a[16])
{
    static const uint8_t pfx[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    return !memcmp(a, pfx, 12);
}

/* fam: the socket's family (a v6 socket reports v4 peers as mapped v6). */
static void from_native(const struct aurora_sockaddr6 *n, int fam, struct sockaddr *sa, socklen_t *len)
{
    if (!sa || !len)
        return;
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    socklen_t need;
    if (fam == AF_INET || (fam == 0 && mapped(n->addr))) {
        struct sockaddr_in *in = (struct sockaddr_in *)&ss;
        in->sin_family = AF_INET;
        in->sin_port = htons(n->port);
        memcpy(&in->sin_addr.s_addr, n->addr + 12, 4);
        need = sizeof *in;
    } else {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)&ss;
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons(n->port);
        in6->sin6_scope_id = n->scope_id;
        memcpy(in6->sin6_addr.s6_addr, n->addr, 16);
        need = sizeof *in6;
    }
    memcpy(sa, &ss, *len < need ? *len : need);
    *len = need;
}

static int sock_domain(int fd)
{
    /* the local name carries the socket's family */
    struct aurora_sockaddr6 n;
    if (__sys3(SYS_SOCKNAME, fd, 0, &n) < 0)
        return -1;
    return n.family == AURORA_AF_INET6 ? AF_INET6 : AF_INET;
}

/* ---- the socket calls ------------------------------------------------------------- */

int socket(int domain, int type, int protocol)
{
    int flags = 0;
    if (type & SOCK_NONBLOCK)
        flags |= O_NONBLOCK;
    if (type & SOCK_CLOEXEC)
        flags |= O_CLOEXEC;
    type &= ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (domain != AF_INET && domain != AF_INET6) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    if ((type != SOCK_STREAM && type != SOCK_DGRAM) ||
        (protocol && !(type == SOCK_STREAM && protocol == IPPROTO_TCP) && !(type == SOCK_DGRAM && protocol == IPPROTO_UDP))) {
        errno = EPROTONOSUPPORT;
        return -1;
    }
    return (int)__ret(__sys3(SYS_SOCKET2, domain == AF_INET ? AURORA_AF_INET : AURORA_AF_INET6,
                             type == SOCK_STREAM ? AURORA_SOCK_TCP : AURORA_SOCK_UDP, flags));
}

int socketpair(int domain, int type, int protocol, int sv[2])
{
    (void)protocol;
    if (domain != AF_UNIX) {
        errno = EOPNOTSUPP;
        return -1;
    }
    int flags = 0;
    if (type & SOCK_NONBLOCK)
        flags |= O_NONBLOCK;
    if (type & SOCK_CLOEXEC)
        flags |= O_CLOEXEC;
    return aurora_socketpair(sv, flags); /* message sockets (0.7) */
}

int bind(int fd, const struct sockaddr *addr, socklen_t len)
{
    struct aurora_sockaddr6 n;
    if (to_native(addr, len, &n))
        return -1;
    return (int)__ret(__sys2(SYS_BIND2, fd, &n));
}

int listen(int fd, int backlog) { return (int)__ret(__sys2(SYS_LISTEN, fd, backlog)); }

int accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags)
{
    struct aurora_sockaddr6 n;
    int fl = 0;
    if (flags & SOCK_NONBLOCK)
        fl |= O_NONBLOCK;
    if (flags & SOCK_CLOEXEC)
        fl |= O_CLOEXEC;
    int fam = sock_domain(fd);
    int r = (int)__ret(__sys3(SYS_ACCEPT2, fd, &n, fl));
    if (r >= 0)
        from_native(&n, fam, addr, len);
    return r;
}

int accept(int fd, struct sockaddr *addr, socklen_t *len) { return accept4(fd, addr, len, 0); }

int connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    struct aurora_sockaddr6 n;
    if (addr && len >= sizeof(sa_family_t) && addr->sa_family == AF_UNSPEC) {
        memset(&n, 0, sizeof n);
        n.family = AURORA_AF_INET6; /* UDP: dissolve the association */
        return (int)__ret(__sys3(SYS_CONNECT2, fd, &n, 0));
    }
    if (to_native(addr, len, &n))
        return -1;
    /* A v6 socket connecting to an AF_INET address: use the mapped form. */
    if (n.family == AURORA_AF_INET && sock_domain(fd) == AF_INET6)
        n.family = AURORA_AF_INET6;
    return (int)__ret(__sys3(SYS_CONNECT2, fd, &n, 0));
}

static unsigned msgflags(int flags)
{
    unsigned f = 0;
    if (flags & MSG_DONTWAIT)
        f |= AURORA_SOCK_MSG_DONTWAIT;
    if (flags & MSG_PEEK)
        f |= AURORA_SOCK_MSG_PEEK;
    return f;
}

ssize_t sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tolen)
{
    struct aurora_sockaddr6 n;
    if (to) {
        if (to_native(to, tolen, &n))
            return -1;
        if (n.family == AURORA_AF_INET && sock_domain(fd) == AF_INET6)
            n.family = AURORA_AF_INET6;
    }
    return __ret(__sys5(SYS_SENDTO2, fd, buf, len, msgflags(flags), to ? &n : NULL));
}

ssize_t send(int fd, const void *buf, size_t len, int flags)
{
    if (!flags)
        return write(fd, buf, len);
    return sendto(fd, buf, len, flags, NULL, 0);
}

ssize_t recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *from, socklen_t *fromlen)
{
    struct aurora_sockaddr6 n;
    memset(&n, 0, sizeof n);
    ssize_t r = __ret(__sys6(SYS_RECVFROM2, fd, (long)buf, (long)len, msgflags(flags), (long)&n, 0));
    if (r >= 0 && from && fromlen)
        from_native(&n, sock_domain(fd), from, fromlen);
    return r;
}

ssize_t recv(int fd, void *buf, size_t len, int flags)
{
    if (!flags)
        return read(fd, buf, len);
    if (flags & MSG_WAITALL) {
        size_t got = 0;
        while (got < len) {
            ssize_t r = recvfrom(fd, (char *)buf + got, len - got, flags & ~MSG_WAITALL, NULL, NULL);
            if (r <= 0)
                return got ? (ssize_t)got : r;
            got += (size_t)r;
        }
        return (ssize_t)got;
    }
    return recvfrom(fd, buf, len, flags, NULL, NULL);
}

ssize_t sendmsg(int fd, const struct msghdr *m, int flags)
{
    size_t total = 0;
    for (int i = 0; i < m->msg_iovlen; i++)
        total += m->msg_iov[i].iov_len;
    char *tmp = malloc(total ? total : 1);
    if (!tmp) {
        errno = ENOMEM;
        return -1;
    }
    size_t o = 0;
    for (int i = 0; i < m->msg_iovlen; i++) {
        memcpy(tmp + o, m->msg_iov[i].iov_base, m->msg_iov[i].iov_len);
        o += m->msg_iov[i].iov_len;
    }
    ssize_t r = sendto(fd, tmp, total, flags, m->msg_name, m->msg_namelen);
    free(tmp);
    return r;
}

ssize_t recvmsg(int fd, struct msghdr *m, int flags)
{
    size_t total = 0;
    for (int i = 0; i < m->msg_iovlen; i++)
        total += m->msg_iov[i].iov_len;
    char *tmp = malloc(total ? total : 1);
    if (!tmp) {
        errno = ENOMEM;
        return -1;
    }
    socklen_t nl = m->msg_namelen;
    ssize_t r = recvfrom(fd, tmp, total, flags, m->msg_name, m->msg_name ? &nl : NULL);
    if (r > 0) {
        size_t o = 0;
        for (int i = 0; i < m->msg_iovlen && o < (size_t)r; i++) {
            size_t n = m->msg_iov[i].iov_len < (size_t)r - o ? m->msg_iov[i].iov_len : (size_t)r - o;
            memcpy(m->msg_iov[i].iov_base, tmp + o, n);
            o += n;
        }
    }
    if (m->msg_name)
        m->msg_namelen = nl;
    m->msg_controllen = 0;
    m->msg_flags = 0;
    free(tmp);
    return r;
}

ssize_t writev(int fd, const struct iovec *iov, int n)
{
    ssize_t total = 0;
    for (int i = 0; i < n; i++) {
        size_t done = 0;
        while (done < iov[i].iov_len) {
            ssize_t r = write(fd, (const char *)iov[i].iov_base + done, iov[i].iov_len - done);
            if (r < 0)
                return total ? total : -1;
            if (r == 0)
                return total;
            done += (size_t)r;
            total += r;
        }
    }
    return total;
}

ssize_t readv(int fd, const struct iovec *iov, int n)
{
    ssize_t total = 0;
    for (int i = 0; i < n; i++) {
        ssize_t r = read(fd, iov[i].iov_base, iov[i].iov_len);
        if (r < 0)
            return total ? total : -1;
        total += r;
        if ((size_t)r < iov[i].iov_len)
            break;
    }
    return total;
}

static int name_of(int fd, int which, struct sockaddr *addr, socklen_t *len)
{
    struct aurora_sockaddr6 n;
    int r = (int)__ret(__sys3(SYS_SOCKNAME, fd, which, &n));
    if (r == 0)
        from_native(&n, n.family == AURORA_AF_INET6 ? AF_INET6 : AF_INET, addr, len);
    return r;
}

int getsockname(int fd, struct sockaddr *addr, socklen_t *len) { return name_of(fd, 0, addr, len); }
int getpeername(int fd, struct sockaddr *addr, socklen_t *len) { return name_of(fd, 1, addr, len); }

static int put_int(void *val, socklen_t *len, int v)
{
    if (!val || !len || *len < sizeof(int)) {
        errno = EINVAL;
        return -1;
    }
    memcpy(val, &v, sizeof v);
    *len = sizeof v;
    return 0;
}

static int opt_of(int level, int name)
{
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_ERROR: return AURORA_SO_ERROR;
        case SO_REUSEADDR: return AURORA_SO_REUSEADDR;
        case SO_KEEPALIVE: return AURORA_SO_KEEPALIVE;
        case SO_RCVBUF: return AURORA_SO_RCVBUF;
        case SO_SNDBUF: return AURORA_SO_SNDBUF;
        case SO_TYPE: return AURORA_SO_TYPE;
        default: return -1;
        }
    }
    if (level == IPPROTO_TCP && name == TCP_NODELAY)
        return AURORA_SO_NODELAY;
    if (level == IPPROTO_IPV6 && name == IPV6_V6ONLY)
        return AURORA_SO_V6ONLY;
    return -1;
}

int getsockopt(int fd, int level, int name, void *val, socklen_t *len)
{
    if (level == IPPROTO_TCP && name == TCP_INFO) {
        if (!val || !len || *len < sizeof(struct aurora_tcpinfo)) {
            errno = EINVAL;
            return -1;
        }
        *len = sizeof(struct aurora_tcpinfo);
        return (int)__ret(__sys3(SYS_SOCKOPT, fd, AURORA_SO_GET(AURORA_SO_TCPINFO), val));
    }
    int op = opt_of(level, name);
    if (op < 0) {
        /* options without an effect here read as 0 */
        if (level == SOL_SOCKET || level == IPPROTO_IP || level == IPPROTO_IPV6 || level == IPPROTO_TCP)
            return put_int(val, len, 0);
        errno = ENOPROTOOPT;
        return -1;
    }
    long r = __ret(__sys3(SYS_SOCKOPT, fd, AURORA_SO_GET(op), 0));
    if (r < 0)
        return -1;
    if (op == AURORA_SO_TYPE)
        r = r == AURORA_SOCK_TCP ? SOCK_STREAM : SOCK_DGRAM;
    return put_int(val, len, (int)r);
}

int setsockopt(int fd, int level, int name, const void *val, socklen_t len)
{
    int v = 0;
    if (val && len >= sizeof(int))
        memcpy(&v, val, sizeof v);
    int op = opt_of(level, name);
    if (op < 0 || op == AURORA_SO_ERROR || op == AURORA_SO_TYPE) {
        /* Accepted without effect: IP_TOS, IPV6_TCLASS, SO_LINGER,
         * SO_RCVTIMEO, ... Programs set them as hints. */
        if (level == SOL_SOCKET || level == IPPROTO_IP || level == IPPROTO_IPV6 || level == IPPROTO_TCP) {
            if (fcntl(fd, F_GETFL) < 0)
                return -1;
            return 0;
        }
        errno = ENOPROTOOPT;
        return -1;
    }
    return (int)__ret(__sys3(SYS_SOCKOPT, fd, AURORA_SO_SET(op), v));
}

int shutdown(int fd, int how) { return (int)__ret(__sys2(SYS_SHUTDOWN, fd, how)); }

unsigned int if_nametoindex(const char *name) { return name && !strcmp(name, "net0") ? 1 : 0; }
char *if_indextoname(unsigned int index, char *name)
{
    if (index != 1) {
        errno = ENXIO;
        return NULL;
    }
    strcpy(name, "net0");
    return name;
}

/* ---- address text ------------------------------------------------------------------ */

static int hexv(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int pton6(const char *s, uint8_t out[16])
{
    uint16_t g[8];
    int n = 0, gap = -1;
    if (!*s)
        return 0;
    if (s[0] == ':') {
        if (s[1] != ':')
            return 0;
        gap = 0;
        s += 2;
        if (!*s)
            goto done;
    }
    for (;;) {
        const char *q = s;
        while (*q && *q != ':' && *q != '.')
            q++;
        if (*q == '.') {
            uint32_t v4;
            if (n > 6 || !aurora_parse_ipv4(s, &v4))
                return 0;
            g[n++] = (uint16_t)((v4 & 0xff) << 8 | ((v4 >> 8) & 0xff));
            g[n++] = (uint16_t)(((v4 >> 16) & 0xff) << 8 | (v4 >> 24));
            break;
        }
        int digits = 0;
        uint32_t v = 0;
        while (hexv(*s) >= 0) {
            if (++digits > 4)
                return 0;
            v = v << 4 | (uint32_t)hexv(*s++);
        }
        if (!digits || n >= 8)
            return 0;
        g[n++] = (uint16_t)v;
        if (!*s)
            break;
        if (*s++ != ':')
            return 0;
        if (*s == ':') {
            if (gap >= 0)
                return 0;
            gap = n;
            s++;
            if (!*s)
                break;
        } else if (!*s) {
            return 0;
        }
    }
done:
    if ((gap < 0 && n != 8) || (gap >= 0 && n > 7))
        return 0;
    memset(out, 0, 16);
    int tail = gap < 0 ? 0 : n - gap;
    for (int i = 0; i < n; i++) {
        int pos = (gap >= 0 && i >= gap) ? 8 - tail + (i - gap) : i;
        out[pos * 2] = (uint8_t)(g[i] >> 8);
        out[pos * 2 + 1] = (uint8_t)g[i];
    }
    return 1;
}

int inet_pton(int af, const char *src, void *dst)
{
    if (af == AF_INET) {
        uint32_t v;
        if (!aurora_parse_ipv4(src, &v))
            return 0;
        memcpy(dst, &v, 4);
        return 1;
    }
    if (af == AF_INET6)
        return pton6(src, dst);
    errno = EAFNOSUPPORT;
    return -1;
}

const char *inet_ntop(int af, const void *src, char *dst, socklen_t size)
{
    char tmp[INET6_ADDRSTRLEN];
    if (af == AF_INET) {
        uint32_t v;
        memcpy(&v, src, 4);
        aurora_format_ipv4(v, tmp, sizeof tmp);
    } else if (af == AF_INET6) {
        const uint8_t *a = src;
        if (mapped(a)) {
            uint32_t v;
            memcpy(&v, a + 12, 4);
            char v4[16];
            aurora_format_ipv4(v, v4, sizeof v4);
            snprintf(tmp, sizeof tmp, "::ffff:%s", v4);
        } else {
            uint16_t g[8];
            for (int i = 0; i < 8; i++)
                g[i] = (uint16_t)(a[2 * i] << 8 | a[2 * i + 1]);
            int best = -1, blen = 0;
            for (int i = 0; i < 8;) {
                if (g[i]) {
                    i++;
                    continue;
                }
                int j = i;
                while (j < 8 && !g[j])
                    j++;
                if (j - i > blen && j - i >= 2) {
                    best = i;
                    blen = j - i;
                }
                i = j;
            }
            size_t o = 0;
            for (int i = 0; i < 8;) {
                if (i == best) {
                    tmp[o++] = ':';
                    if (i == 0)
                        tmp[o++] = ':';
                    i += blen;
                    continue;
                }
                o += (size_t)snprintf(tmp + o, sizeof tmp - o, "%x", g[i]);
                if (++i < 8)
                    tmp[o++] = ':';
            }
            tmp[o] = 0;
        }
    } else {
        errno = EAFNOSUPPORT;
        return NULL;
    }
    if (strlen(tmp) + 1 > size) {
        errno = ENOSPC;
        return NULL;
    }
    strcpy(dst, tmp);
    return dst;
}

in_addr_t inet_addr(const char *cp)
{
    uint32_t v;
    return aurora_parse_ipv4(cp, &v) ? v : INADDR_NONE;
}

int inet_aton(const char *cp, struct in_addr *inp)
{
    uint32_t v;
    if (!aurora_parse_ipv4(cp, &v))
        return 0;
    inp->s_addr = v;
    return 1;
}

char *inet_ntoa(struct in_addr in)
{
    static char buf[16];
    aurora_format_ipv4(in.s_addr, buf, sizeof buf);
    return buf;
}

/* ---- getaddrinfo --------------------------------------------------------------------- */

static const struct {
    const char *name;
    int port;
} services[] = { { "ssh", 22 }, { "http", 80 }, { "https", 443 }, { "domain", 53 }, { "ftp", 21 },
                 { "telnet", 23 }, { "smtp", 25 }, { "echo", 7 }, { NULL, 0 } };

static int service_port(const char *serv, int flags, int *port)
{
    if (!serv || !*serv) {
        *port = 0;
        return 0;
    }
    char *end;
    long v = strtol(serv, &end, 10);
    if (*end == 0 && v >= 0 && v <= 65535) {
        *port = (int)v;
        return 0;
    }
    if (flags & AI_NUMERICSERV)
        return EAI_NONAME;
    for (int i = 0; services[i].name; i++)
        if (!strcmp(services[i].name, serv)) {
            *port = services[i].port;
            return 0;
        }
    return EAI_SERVICE;
}

/* AURORA_NAMESERVER: "a.b.c.d[:port]" or "[v6][:port]" or a bare v6 address. */
static bool env_server(struct aurora_resolve *opt)
{
    const char *e = getenv("AURORA_NAMESERVER");
    if (!e || !*e)
        return false;
    char host[64];
    int port = 53;
    if (e[0] == '[') {
        const char *rb = strchr(e, ']');
        if (!rb || (size_t)(rb - e - 1) >= sizeof host)
            return false;
        memcpy(host, e + 1, (size_t)(rb - e - 1));
        host[rb - e - 1] = 0;
        if (rb[1] == ':')
            port = atoi(rb + 2);
    } else {
        const char *colon = strchr(e, ':');
        if (colon && strchr(colon + 1, ':'))
            colon = NULL; /* a bare IPv6 address */
        size_t n = colon ? (size_t)(colon - e) : strlen(e);
        if (n >= sizeof host)
            return false;
        memcpy(host, e, n);
        host[n] = 0;
        if (colon)
            port = atoi(colon + 1);
    }
    uint8_t a[16];
    uint32_t v4;
    memset(&opt->server, 0, sizeof opt->server);
    if (aurora_parse_ipv4(host, &v4)) {
        opt->server.family = AURORA_AF_INET;
        opt->server.addr[10] = opt->server.addr[11] = 0xff;
        memcpy(opt->server.addr + 12, &v4, 4);
    } else if (pton6(host, a)) {
        opt->server.family = AURORA_AF_INET6;
        memcpy(opt->server.addr, a, 16);
    } else {
        return false;
    }
    opt->server.port = (uint16_t)port;
    return true;
}

static int add_ai(struct addrinfo ***tail, int fam, const uint8_t addr16[16], int port, int socktype, int proto)
{
    struct addrinfo *ai = calloc(1, sizeof *ai + sizeof(struct sockaddr_in6));
    if (!ai)
        return EAI_MEMORY;
    ai->ai_family = fam;
    ai->ai_socktype = socktype;
    ai->ai_protocol = proto;
    ai->ai_addr = (struct sockaddr *)(ai + 1);
    if (fam == AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)ai->ai_addr;
        in->sin_family = AF_INET;
        in->sin_port = htons((uint16_t)port);
        memcpy(&in->sin_addr.s_addr, addr16 + 12, 4);
        ai->ai_addrlen = sizeof *in;
    } else {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ai->ai_addr;
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons((uint16_t)port);
        memcpy(in6->sin6_addr.s6_addr, addr16, 16);
        if (IN6_IS_ADDR_LINKLOCAL(&in6->sin6_addr))
            in6->sin6_scope_id = 1;
        ai->ai_addrlen = sizeof *in6;
    }
    **tail = ai;
    *tail = &ai->ai_next;
    return 0;
}

static int add_all(struct addrinfo ***tail, int fam, const uint8_t addr16[16], int port, const struct addrinfo *h)
{
    int st = h ? h->ai_socktype : 0, pr = h ? h->ai_protocol : 0;
    int r = 0;
    if (st == 0 || st == SOCK_STREAM)
        r = add_ai(tail, fam, addr16, port, SOCK_STREAM, IPPROTO_TCP);
    if (!r && (st == 0 || st == SOCK_DGRAM))
        r = add_ai(tail, fam, addr16, port, SOCK_DGRAM, IPPROTO_UDP);
    (void)pr;
    return r;
}

static bool have_global_v6(void)
{
    struct aurora_netinfo6 ni;
    if (__sys1(SYS_NETINFO6, &ni) < 0)
        return false;
    for (int i = 0; i < ni.naddr; i++)
        if (!(ni.addr[i].flags & (1 | 8)))
            return true;
    return false;
}

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
    int flags = hints ? hints->ai_flags : 0;
    int fam = hints ? hints->ai_family : AF_UNSPEC;
    *res = NULL;
    if (fam != AF_UNSPEC && fam != AF_INET && fam != AF_INET6)
        return EAI_FAMILY;
    if (hints && hints->ai_socktype && hints->ai_socktype != SOCK_STREAM && hints->ai_socktype != SOCK_DGRAM)
        return EAI_SOCKTYPE;
    if (!node && !service)
        return EAI_NONAME;
    int port;
    int r = service_port(service, flags, &port);
    if (r)
        return r;
    struct addrinfo *head = NULL, **tail = &head;
    uint8_t a[16];
    memset(a, 0, sizeof a);
    if (!node) {
        /* passive: the wildcard; otherwise the loopback (no lo here) */
        if (fam != AF_INET) {
            if (!(flags & AI_PASSIVE))
                a[15] = 1;
            r = add_all(&tail, AF_INET6, a, port, hints);
        }
        if (!r && fam != AF_INET6) {
            memset(a, 0, sizeof a);
            a[10] = a[11] = 0xff;
            if (!(flags & AI_PASSIVE)) {
                a[12] = 127;
                a[15] = 1;
            }
            r = add_all(&tail, AF_INET, a, port, hints);
        }
        *res = head;
        return r;
    }
    uint32_t v4;
    if (aurora_parse_ipv4(node, &v4)) {
        if (fam == AF_INET6)
            return EAI_NONAME;
        a[10] = a[11] = 0xff;
        memcpy(a + 12, &v4, 4);
        r = add_all(&tail, AF_INET, a, port, hints);
        *res = head;
        return r;
    }
    char lit[64];
    size_t nl = strlen(node);
    if (nl < sizeof lit) {
        memcpy(lit, node, nl + 1);
        char *pct = strchr(lit, '%'); /* fe80::1%net0 */
        if (pct)
            *pct = 0;
        if (pton6(lit, a)) {
            if (fam == AF_INET)
                return EAI_NONAME;
            r = add_all(&tail, AF_INET6, a, port, hints);
            *res = head;
            return r;
        }
    }
    if (flags & AI_NUMERICHOST)
        return EAI_NONAME;
    struct aurora_resolve opt;
    memset(&opt, 0, sizeof opt);
    opt.timeout_ms = 4000;
    env_server(&opt);
    struct aurora_sockaddr6 out[8];
    bool v6first = have_global_v6();
    int order[2] = { v6first ? AF_INET6 : AF_INET, v6first ? AF_INET : AF_INET6 };
    int found = 0, last_err = 0;
    for (int k = 0; k < 2; k++) {
        int f = order[k];
        if (fam != AF_UNSPEC && fam != f)
            continue;
        long n = __sys5(SYS_RESOLVE2, node, f == AF_INET ? 1 : 28, out, 8, &opt);
        if (n < 0) {
            last_err = (int)-n;
            continue;
        }
        for (long i = 0; i < n && !r; i++) {
            r = add_all(&tail, f, out[i].addr, port, hints);
            found++;
        }
    }
    if (r) {
        freeaddrinfo(head);
        return r;
    }
    if (!found)
        return last_err == ETIMEDOUT || last_err == ENETDOWN ? EAI_AGAIN : EAI_NONAME;
    if (head && (flags & AI_CANONNAME))
        head->ai_canonname = strdup(node);
    *res = head;
    return 0;
}

void freeaddrinfo(struct addrinfo *res)
{
    while (res) {
        struct addrinfo *n = res->ai_next;
        free(res->ai_canonname);
        free(res);
        res = n;
    }
}

const char *gai_strerror(int err)
{
    switch (err) {
    case EAI_BADFLAGS: return "bad flags";
    case EAI_NONAME: return "name not found";
    case EAI_AGAIN: return "temporary failure in name resolution";
    case EAI_FAIL: return "non-recoverable failure in name resolution";
    case EAI_FAMILY: return "address family not supported";
    case EAI_SOCKTYPE: return "socket type not supported";
    case EAI_SERVICE: return "unknown service";
    case EAI_MEMORY: return "out of memory";
    case EAI_SYSTEM: return strerror(errno);
    case EAI_OVERFLOW: return "buffer too small";
    default: return "unknown error";
    }
}

int getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, socklen_t hostlen, char *serv,
                socklen_t servlen, int flags)
{
    (void)flags; /* no reverse lookups: always numeric */
    if (!sa || salen < sizeof(sa_family_t))
        return EAI_FAMILY;
    int port;
    if (sa->sa_family == AF_INET && salen >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
        if (host && hostlen && !inet_ntop(AF_INET, &in->sin_addr, host, hostlen))
            return EAI_OVERFLOW;
        port = ntohs(in->sin_port);
    } else if (sa->sa_family == AF_INET6 && salen >= sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        if (host && hostlen && !inet_ntop(AF_INET6, &in6->sin6_addr, host, hostlen))
            return EAI_OVERFLOW;
        port = ntohs(in6->sin6_port);
    } else {
        return EAI_FAMILY;
    }
    if (serv && servlen && snprintf(serv, servlen, "%d", port) >= (int)servlen)
        return EAI_OVERFLOW;
    return 0;
}

struct hostent *gethostbyname(const char *name)
{
    static struct hostent he;
    static char *list[2];
    static uint32_t addr;
    static char hname[256];
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(name, NULL, &hints, &res)) {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }
    addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    snprintf(hname, sizeof hname, "%s", name);
    list[0] = (char *)&addr;
    list[1] = NULL;
    he.h_name = hname;
    he.h_aliases = list + 1;
    he.h_addrtype = AF_INET;
    he.h_length = 4;
    he.h_addr_list = list;
    return &he;
}

struct servent *getservbyname(const char *name, const char *proto)
{
    static struct servent se;
    static char *aliases[1];
    int port;
    if (service_port(name, 0, &port) || !port)
        return NULL;
    se.s_name = (char *)name;
    se.s_aliases = aliases;
    se.s_port = htons((uint16_t)port);
    se.s_proto = (char *)(proto ? proto : "tcp");
    return &se;
}

/* ---- syslog ------------------------------------------------------------------------- */

static const char *log_ident;
static int log_opt, log_mask = 0xff;

void openlog(const char *ident, int option, int facility)
{
    (void)facility;
    log_ident = ident;
    log_opt = option;
}

void vsyslog(int priority, const char *fmt, va_list ap)
{
    if (!(log_mask & (1 << (priority & 7))))
        return;
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, ap);
    if (log_opt & LOG_PID)
        fprintf(stderr, "%s[%d]: %s\n", log_ident ? log_ident : "syslog", (int)getpid(), buf);
    else
        fprintf(stderr, "%s: %s\n", log_ident ? log_ident : "syslog", buf);
}

void syslog(int priority, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsyslog(priority, fmt, ap);
    va_end(ap);
}

void closelog(void) { log_ident = NULL; }

int setlogmask(int mask)
{
    int old = log_mask;
    if (mask)
        log_mask = mask;
    return old;
}

/* ---- getrandom, getpass (1.5, for ports such as Dropbear) ------------------------ */

ssize_t getrandom(void *buf, size_t len, unsigned int flags)
{
    (void)flags; /* the kernel source never blocks */
    size_t done = 0;
    while (done < len) {
        size_t n = len - done > 256 ? 256 : len - done;
        long r = __ret(__sys2(SYS_GETRANDOM, (char *)buf + done, n));
        if (r < 0)
            return done ? (ssize_t)done : -1;
        done += (size_t)r;
    }
    return (ssize_t)done;
}

char *getpass(const char *prompt)
{
    static char buf[128];
    int fd = open("/dev/tty", O_RDWR);
    int in = fd >= 0 ? fd : 0, out = fd >= 0 ? fd : 2;
    struct termios t, old;
    int have = tcgetattr(in, &old) == 0;
    if (have) {
        t = old;
        t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL);
        tcsetattr(in, TCSAFLUSH, &t);
    }
    write(out, prompt, strlen(prompt));
    size_t n = 0;
    char c;
    while (n + 1 < sizeof buf && read(in, &c, 1) == 1 && c != '\n' && c != '\r')
        buf[n++] = c;
    buf[n] = 0;
    if (have)
        tcsetattr(in, TCSAFLUSH, &old);
    write(out, "\n", 1);
    if (fd >= 0)
        close(fd);
    return buf;
}
