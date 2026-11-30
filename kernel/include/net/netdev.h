#ifndef AURORA_NETDEV_H
#define AURORA_NETDEV_H
#include "types.h"

/* virtio-net (legacy PCI) driver interface used by the network stack. */
#define NET_MTU 1500
#define ETH_FRAME_MAX 1514

bool vnet_init(uint8_t mac[6]);
bool vnet_present(void);
int vnet_send(const void *frame, size_t len);   /* 0 or -1 */
/* Delivers every completed receive buffer to cb; returns frames handled. */
int vnet_poll(void (*cb)(const uint8_t *frame, size_t len));

/* 0.8g: the stack talks to whichever NIC was found through this table;
 * the protocol code is unchanged. `wait` (optional) sleeps until the NIC
 * signals an interrupt or `ms` pass. */
struct netdev {
    const char *name;
    int (*send)(const void *frame, size_t len);
    int (*poll)(void (*cb)(const uint8_t *frame, size_t len));
    void (*wait)(uint64_t ms);
};
bool e1000e_init(uint8_t mac[6], struct netdev *out);
/* 2.0c: the stack switches to another implementation of its NIC (a
 * user-space driver's ring, or back). Under the BKL. */
void net_set_device(const struct netdev *d);

#endif
