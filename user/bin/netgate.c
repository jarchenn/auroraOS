/* netgate HOST PORT NAME [SECONDS]: test helper (1.5). Connects to a
 * host-side "gate" server, sends NAME and a newline, and waits until the
 * server answers with a line (or SECONDS pass, default 300), which it
 * prints. Lets a guest script wait for the host to finish a step. */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netdb.h>

int main(int argc, char **argv)
{
    if (argc < 4) {
        printf("usage: netgate HOST PORT NAME [SECONDS]\n");
        return 2;
    }
    int secs = argc > 4 ? atoi(argv[4]) : 300;
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo(argv[1], argv[2], &hints, &res);
    if (g) {
        printf("netgate: %s: %s\n", argv[1], gai_strerror(g));
        return 1;
    }
    int s = socket(res->ai_family, SOCK_STREAM, 0);
    if (s < 0 || connect(s, res->ai_addr, res->ai_addrlen) < 0) {
        printf("netgate: connect: %s\n", strerror(errno));
        return 1;
    }
    freeaddrinfo(res);
    char msg[128];
    int n = snprintf(msg, sizeof msg, "%s\n", argv[3]);
    if (write(s, msg, (size_t)n) != n) {
        printf("netgate: send: %s\n", strerror(errno));
        return 1;
    }
    char line[256];
    size_t got = 0;
    while (got < sizeof line - 1) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, secs * 1000) <= 0) {
            printf("netgate: %s: no answer\n", argv[3]);
            return 1;
        }
        ssize_t r = read(s, line + got, sizeof line - 1 - got);
        if (r <= 0)
            break;
        got += (size_t)r;
        if (memchr(line, '\n', got))
            break;
    }
    line[got] = 0;
    char *nl = strchr(line, '\n');
    if (nl)
        *nl = 0;
    printf("netgate: %s %s\n", argv[3], line);
    close(s);
    return 0;
}
