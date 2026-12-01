/* udpserv [-n N] [-e TEXT] PORT: a dual-stack UDP server (1.5). -e: exit
 * after a datagram that holds exactly TEXT. For every datagram
 * it prints "udpserv: from ADDR len=L crc=C" and answers the sender with
 * "len=L crc=C" (CRC-32 of the payload). Used by the fragment-reassembly
 * tests: datagrams larger than the MTU arrive as IP fragments. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <aurora.h>

static char buf[65536];

int main(int argc, char **argv)
{
    long limit = -1;
    const char *end_text = NULL;
    int i = 1;
    while (i + 1 < argc && argv[i][0] == '-') {
        if (!strcmp(argv[i], "-n"))
            limit = atol(argv[i + 1]);
        else if (!strcmp(argv[i], "-e"))
            end_text = argv[i + 1];
        else
            break;
        i += 2;
    }
    if (i >= argc) {
        printf("usage: udpserv [-n N] PORT\n");
        return 2;
    }
    int s = socket(AF_INET6, SOCK_DGRAM, 0);
    struct sockaddr_in6 a;
    memset(&a, 0, sizeof a);
    a.sin6_family = AF_INET6;
    a.sin6_port = htons((uint16_t)atoi(argv[i]));
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
        printf("udpserv: %s\n", strerror(errno));
        return 1;
    }
    printf("udpserv: listening on [::]:%s\n", argv[i]);
    fflush(stdout);
    for (long n = 0; limit < 0 || n < limit; n++) {
        struct sockaddr_storage from;
        socklen_t fl = sizeof from;
        ssize_t r = recvfrom(s, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (r < 0) {
            printf("udpserv: recvfrom: %s\n", strerror(errno));
            return 1;
        }
        uint32_t crc = crc32_update(0, buf, (size_t)r);
        char h[INET6_ADDRSTRLEN];
        const struct sockaddr_in6 *f6 = (const struct sockaddr_in6 *)&from;
        inet_ntop(AF_INET6, &f6->sin6_addr, h, sizeof h);
        printf("udpserv: from [%s]:%u len=%ld crc=%08x\n", h, ntohs(f6->sin6_port), (long)r, crc);
        fflush(stdout);
        char reply[64];
        int m = snprintf(reply, sizeof reply, "len=%ld crc=%08x", (long)r, crc);
        sendto(s, reply, (size_t)m, 0, (struct sockaddr *)&from, fl);
        if (end_text && (size_t)r == strlen(end_text) && !memcmp(buf, end_text, (size_t)r))
            break;
    }
    return 0;
}
