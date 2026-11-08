/* 1.5: TCP socket options. TCP_NODELAY is accepted: Aurora sends as soon
 * as the windows allow (there is no Nagle algorithm). */
#ifndef _NETINET_TCP_H
#define _NETINET_TCP_H
#define TCP_NODELAY 1
#define TCP_MAXSEG 2
#define TCP_INFO 11 /* Aurora: fills a struct aurora_tcpinfo (aurora_abi.h) */
#endif
