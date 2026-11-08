#ifndef AURORA_USB_H
#define AURORA_USB_H
#include "types.h"
#include "drivers/dma.h"

/* USB core over xHCI (0.8e). One controller; devices on root ports and
 * behind hubs; class drivers for HID (keyboard, mouse) and mass storage
 * (bulk-only transport). All USB work runs under the BKL: synchronous
 * control and bulk transfers spin on the event ring; interrupt endpoints
 * (HID) are serviced by the "usb" kernel task, which sleeps until the
 * controller's interrupt. */

#define USB_MAX_DEVICES 16
#define USB_SPEED_FULL 1
#define USB_SPEED_LOW 2
#define USB_SPEED_HIGH 3
#define USB_SPEED_SUPER 4

struct usb_dev;
struct usb_ep;
typedef void (*usb_irq_cb)(struct usb_dev *d, struct usb_ep *ep, const uint8_t *data, uint32_t len);

struct ring {
    void *trbs; /* 256 TRBs, the last one a link back */
    dma_addr_t dma;
    uint32_t enq;
    uint8_t cycle;
};

struct usb_ep {
    int dci;              /* device context index (1 = EP0) */
    uint8_t addr;         /* endpoint address (bit 7 = IN) */
    uint8_t type;         /* xHCI EP type */
    uint16_t mps;
    uint8_t interval;
    struct ring ring;
    /* synchronous transfer state */
    volatile bool done;
    uint8_t cc;
    uint32_t residual;
    /* interrupt IN: buffer and callback */
    uint8_t *buf;
    dma_addr_t buf_dma;
    uint32_t buf_len;
    usb_irq_cb cb;
    uint64_t completions, errors;
    uint8_t last_error;          /* completion code of the last failed transfer */
    volatile bool needs_recovery; /* interrupt IN failed: reset + re-arm (usb task) */
    uint64_t recoveries;
    /* 2.1a */
    dma_addr_t wait_trb;   /* control: the status-stage TRB that ends the transfer */
    uint32_t ctl_residual; /* control: bytes not transferred in the data stage */
    bool hold;             /* IN callback endpoint not re-armed until usb_ep_release */
};

struct usb_dev {
    bool used;
    int slot;
    int speed;
    int root_port;       /* 1-based */
    uint32_t route;      /* route string */
    struct usb_dev *hub; /* parent hub (NULL = root port) */
    int hub_port;
    int depth;
    uint8_t addr;
    uint16_t vendor, product;
    uint8_t dclass, dsub, dproto;
    char name[48];
    struct usb_ep ep0;
    struct usb_ep eps[4];
    int neps;
    void *ctx;          /* device context (output) */
    dma_addr_t ctx_dma;
    void *in;           /* input context */
    dma_addr_t in_dma;
    bool is_hub;
    int hub_ports;
    void *driver;       /* class driver state */
    const char *driver_name;
    uint8_t config;     /* bConfigurationValue set at enumeration (1.4: resume) */
    /* 1.7 */
    bool gone;          /* unplugged: transfers fail at once */
    void (*disconnect)(struct usb_dev *d); /* class driver callback (usb task) */
};

/* Core (drivers/xhci.c) */
bool xhci_init(void);
int usb_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, void *data,
                uint16_t len);
/* 2.1a: like usb_control, with the IN length actually returned and a
 * caller-chosen timeout (0 = 2 s). */
int usb_control_ex(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, void *data,
                   uint16_t len, uint16_t *actual, uint32_t timeout_ms);
int usb_bulk(struct usb_dev *d, struct usb_ep *ep, void *data, uint32_t len, uint32_t *actual, uint32_t timeout_ms);
/* Adds the endpoints in d->eps[0..n) with a Configure Endpoint command. */
int usb_configure_eps(struct usb_dev *d);
/* Starts the interrupt IN transfer loop on ep; cb runs in the usb task. */
int usb_irq_start(struct usb_dev *d, struct usb_ep *ep, uint32_t len, usb_irq_cb cb);
/* 2.1a: re-arms an endpoint whose callback set ep->hold. */
void usb_ep_release(struct usb_dev *d, struct usb_ep *ep);
/* 2.1a: port reset + enumeration again; returns the new device. */
struct usb_dev *usb_reset_device(struct usb_dev *d);
int usb_dev_count(void);
struct usb_dev *usb_dev_at(int i);
/* DMA buffers for class drivers, granted to the xHCI controller (2.0a). */
void *usb_dma_page(dma_addr_t *addr);
void *usb_dma_alloc(size_t pages, dma_addr_t *addr);

/* Class drivers */
struct usb_desc_config;
bool usb_hid_probe(struct usb_dev *d, const struct usb_desc_config *cfg);
bool usb_msc_probe(struct usb_dev *d, const struct usb_desc_config *cfg);
void usb_hid_set_leds(uint8_t bits);
bool usb_hid_has_wheel(void);
size_t usb_hid_info(char *t, size_t cap);
/* 1.4 S3: after the device was enumerated again on a reset controller,
 * the class driver sets it up again (endpoints, protocol, transfers). */
int usb_hid_resume(struct usb_dev *d);
int usb_msc_resume(struct usb_dev *d);
/* Empties a transfer ring (same memory) for a reset controller. */
void usb_ring_reset(struct ring *r);
size_t usb_msc_info(char *t, size_t cap);
/* 2.1a: the raw interface driver (drivers/usb_raw.c, /dev/usbraw<N>). */
void usb_raw_init(void); /* registers the nodes; before xhci_init */
bool usb_raw_probe(struct usb_dev *d, const struct usb_desc_config *cfg);
void usb_raw_detach(struct usb_dev *d);
int usb_raw_resume(struct usb_dev *d); /* S3 (merge of 2.1 with 1.4) */
size_t usb_raw_info(char *t, size_t cap);

#endif
