/* 1.5: the AF_UNIX address type, for programs that mention it. Aurora's
 * socket() refuses AF_UNIX (EAFNOSUPPORT); local IPC uses the 0.7 calls. */
#ifndef _SYS_UN_H
#define _SYS_UN_H
#include <sys/socket.h>
struct sockaddr_un {
    sa_family_t sun_family;
    char sun_path[108];
};
#endif
