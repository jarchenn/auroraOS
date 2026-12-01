/* Aurora Bluetooth host stack (2.1b-e): one adapter, LE and BR/EDR.
 *
 * Event driven and single threaded: the service (btd.c) feeds transport
 * records in (bt_host_usb_in), calls bt_host_tick every few tens of
 * milliseconds and forwards user requests; everything leaves through
 * struct bt_platform. No allocation: all state lives in struct bt_host.
 *
 * Layers (one file each): hci.c (USB framing, command flow control, ACL
 * buffers), l2cap.c (fixed channels, BR/EDR connection-oriented channels,
 * LE credit-based channels), att.c (ATT client, GATT discovery, HID over
 * GATT), smp.c (LE pairing), sdp.c (SDP client), hidmap.c (HID reports to
 * input events through 0.8e's report-descriptor parser), host.c (adapter
 * bring-up incl. MediaTek firmware, devices, connections, pairing policy,
 * reconnection), bond.c (bond records). */
#ifndef AURORA_BT_HOST_H
#define AURORA_BT_HOST_H
#include "bt.h"
#include "drivers/hid.h"
#include "sbc.h"
#if defined(_WIN32) && defined(SYS_OPEN)
#undef SYS_OPEN /* mingw's <stdio.h> has one; the host tests include both */
#endif
#include <aurora_abi.h>
#include <stdio.h>

#define BT_MAX_DEV 12
#define BT_MAX_BONDS 8
#define BT_MAX_CONN 4
#define BT_MAX_REPORTS 8
#define BT_RMAP_MAX 512
#define BT_NAME_MAX 40
#define BT_MAX_CHAN 6        /* per link: SDP client + server, AVDTP signalling + media, AVCTP (2.2) */

enum bt_kind { BT_KIND_UNKNOWN = 0, BT_KIND_KEYBOARD, BT_KIND_MOUSE, BT_KIND_OTHER, BT_KIND_AUDIO /* 2.2 */ };
enum bt_log { BT_LOG_DEBUG = 0, BT_LOG_INFO, BT_LOG_WARN, BT_LOG_ERROR };
enum bt_rec { BT_REC_EVENT = 1, BT_REC_ACL = 2 };

/* A bond (persisted by the service; see bond.c for the file format). Keys
 * are stored in HCI/PDU byte order. */
struct bt_bond {
    bool valid;
    bool br;                 /* BR/EDR (classic) bond */
    bt_addr_t addr;          /* identity address */
    uint8_t addr_type;
    uint8_t kind;            /* enum bt_kind */
    char name[BT_NAME_MAX];
    /* LE */
    uint8_t ltk[16];
    uint16_t ediv;
    uint8_t rand[8];
    bool sc, auth, has_irk;
    uint8_t key_size;
    uint8_t irk[16];
    /* BR/EDR */
    uint8_t linkkey[16];
    uint8_t keytype;
    uint16_t rmap_len;       /* cached HID report descriptor (classic) */
    uint8_t rmap[BT_RMAP_MAX];
};

struct bt_dev {
    bool used, br, connectable, discoverable;
    bt_addr_t addr;          /* identity address when known */
    bt_addr_t cur;           /* address it is using now (RPA) */
    uint8_t addr_type, cur_type;
    uint8_t kind;
    char name[BT_NAME_MAX];
    int8_t rssi;
    int bond;                /* index into bonds, -1 = none */
    uint64_t seen_ms;
    uint8_t battery;         /* 0-100, 255 = unknown */
    uint32_t disc_gen;       /* discovery session it was last reported in */
};

/* L2CAP channel (BR/EDR basic mode or LE credit based). */
struct bt_chan {
    bool used, le_coc;
    uint16_t psm, lcid, rcid;
    uint8_t state;           /* enum in l2cap.c */
    uint8_t ident;
    bool cfg_in, cfg_out;
    uint16_t rmtu, rmps, lmtu, lmps;
    uint16_t tx_credits, rx_credits;
    uint8_t sdu[1024];       /* LE CoC: SDU being received */
    uint16_t sdu_len, sdu_need;
    uint8_t tx[1026];        /* LE CoC: SDU being sent (length prefix + data) */
    bool incoming;           /* the peer opened it (2.2: SDP server vs client) */
    uint16_t tx_len, tx_off;
    uint32_t sent_sdus, recv_sdus;
};

struct bt_report {           /* a HOGP Report characteristic */
    uint16_t val, cccd, rr;  /* value, Client Characteristic Configuration, Report Reference */
    uint8_t id, type;        /* type 1 input, 2 output, 3 feature */
};

struct bt_hid {              /* the input side of a HID device (LE or classic) */
    bool ready;
    struct hid_layout lay;
    uint16_t rmap_len;
    uint8_t rmap[BT_RMAP_MAX];
    uint8_t prev_mods;
    uint8_t prev_keys[16];
    int nprev;
    uint8_t prev_buttons;
    uint64_t reports, events;
};

struct bt_smp;               /* smp.c */

/* 2.2: A2DP source stream state (a2dp.c, AVDTP 1.3) on a classic link. */
struct bt_a2dp {
    uint8_t state;           /* enum in a2dp.c */
    bool initiator;          /* we opened the signalling channel */
    uint16_t sig_lcid, media_lcid;
    uint8_t label;           /* next transaction label for our commands */
    uint8_t wait_sig, wait_label; /* our outstanding command (0 = none) */
    uint64_t wait_ms, since_ms;
    uint8_t seps[8], nseps, sep_cur; /* the sink's candidate endpoints (SEIDs) */
    uint8_t rseid;           /* remote SEID of the stream */
    uint8_t caps[4];         /* its SBC capabilities (codec information elements) */
    struct sbc_cfg cfg;      /* the configuration in use */
    uint8_t cfg_ie[4];
    uint16_t media_mtu;      /* the sink's MTU on the media channel */
    uint16_t seq;            /* RTP sequence number */
    uint32_t ts;             /* RTP timestamp (samples) */
    uint16_t delay_tenths_ms; /* the sink's delay report (AVDTP 1.3), 0 = none */
    uint32_t packets, dropped, starts, suspends;
    uint64_t bytes;
    char error[48];
};

/* 2.2: AVRCP over AVCTP (avrcp.c): we are the controller for absolute
 * volume (category 2) and the target for the device's buttons (category 1). */
struct bt_avrcp {
    uint16_t lcid;
    uint8_t label;
    bool abs_vol;            /* the sink accepted RegisterNotification(VOLUME_CHANGED) */
    bool answered;           /* the sink answered the registration (either way) */
    uint8_t reg_label, set_label; /* labels of the outstanding registration / SetAbsoluteVolume */
    bool set_pending;
    int16_t dev_vol;         /* the device's volume, 0..127, -1 unknown */
    int16_t want_vol;        /* volume to send once the current SetAbsoluteVolume is answered, -1 none */
    uint32_t keys, volume_changes;
};

/* What SDP found on an audio device (sdp_audio_info). */
struct bt_sdp_audio {
    bool a2dp_sink, avrcp_tg, avrcp_ct;
    uint16_t avdtp_psm, avdtp_ver, a2dp_ver, avrcp_ver, tg_features;
};

#define BT_SMP_STATE_SIZE 640
struct bt_conn {
    bool used, le, encrypted, authenticated, central;
    uint16_t handle;
    int dev;                 /* index into devs */
    bt_addr_t peer;
    uint8_t peer_type;
    uint64_t since_ms;
    uint16_t acl_outstanding; /* packets the controller has not completed */
    uint8_t reason;          /* why we are pairing/connecting (enum in host.c) */
    /* L2CAP reassembly */
    uint8_t rx[2048];
    uint16_t rx_len, rx_need;
    uint8_t sig_ident;
    /* ATT / GATT client */
    uint16_t mtu;
    uint8_t att_wait;        /* opcode of the outstanding request, 0 = none */
    uint64_t att_sent_ms;
    uint8_t gatt_step;       /* enum in att.c */
    uint16_t g_start, g_end, g_cur;
    uint16_t hid_start, hid_end, batt_start, batt_end, batt_val, batt_cccd;
    uint16_t rmap_handle, proto_handle;
    struct bt_report reports[BT_MAX_REPORTS];
    int nreports, rep_cur;
    uint16_t char_handles[24], char_uuids[24];
    uint8_t char_props[24];
    int nchars;
    bool gatt_done;
    uint8_t gflags;          /* att.c: battery subscribe/read sent */
    /* SMP (smp.c owns the layout) */
    _Alignas(8) uint8_t smp[BT_SMP_STATE_SIZE];
    bool pairing;
    /* classic */
    struct bt_chan chans[BT_MAX_CHAN];
    uint16_t next_cid;
    uint8_t sdp_buf[1024];
    uint16_t sdp_len;
    uint16_t sdp_tid;
    uint8_t br_step;
    bool link_key_used;
    /* HID */
    struct bt_hid hid;
    uint8_t leds;
    /* 2.2 audio */
    bool audio;              /* the device is an audio sink */
    uint8_t sdp_what;        /* what our SDP client is looking for (SDP_WANT_*) */
    struct bt_sdp_audio sdpa;
    struct bt_a2dp a2dp;
    struct bt_avrcp avrcp;
    uint64_t audio_wait_ms;  /* incoming link: when to open AVDTP ourselves if the device does not */
};

struct bt_platform {
    void *ctx;
    /* Control transfer on endpoint 0 (HCI commands, vendor requests).
     * Returns 0 and sets *actual, or a negative error. */
    int (*control)(void *ctx, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                   uint16_t len, int *actual);
    int (*bulk_out)(void *ctx, const uint8_t *data, size_t len); /* one ACL packet */
    uint64_t (*now_ms)(void *ctx);
    void (*sleep_ms)(void *ctx, unsigned ms);
    void (*random)(void *ctx, uint8_t *buf, size_t n);
    void (*input)(void *ctx, const struct aurora_input_event *ev, int n);
    void (*log)(void *ctx, int level, const char *msg);
    /* One line for user interfaces and agents, e.g. "passkey AA:.. 123456"
     * (see docs/bluetooth.md, control protocol). */
    void (*notify)(void *ctx, const char *line);
    bool (*save_bonds)(void *ctx, const struct bt_bond *bonds, int n);
    /* Firmware file by name ("mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin");
     * returns false if missing. The buffer stays valid until release. */
    bool (*firmware)(void *ctx, const char *name, const uint8_t **data, size_t *len);
    /* Resets the adapter's USB port (hung adapter). */
    int (*reset_port)(void *ctx);
    /* 2.2: audio stream events (enum bt_audio_ev; arg depends on the event).
     * May be NULL (no audio service). */
    void (*audio)(void *ctx, int ev, int arg, const char *addr, const char *name);
};

/* 2.2 audio events for bt_platform.audio */
enum bt_audio_ev {
    BT_AUDIO_READY = 1,   /* a sink's stream is configured and open (arg: absolute volume supported) */
    BT_AUDIO_STARTED,     /* the stream started (after bt_host_audio_start or the sink's START) */
    BT_AUDIO_SUSPENDED,   /* suspended (by us or the sink) */
    BT_AUDIO_GONE,        /* the stream or the link went away */
    BT_AUDIO_VOLUME,      /* the device changed its volume: arg = 0..100 */
    BT_AUDIO_KEY,         /* a button on the device: arg = AVRCP operation id (0x44 play ...) */
    BT_AUDIO_ABSVOL,      /* absolute volume support became known: arg = 0/1 */
};

enum bt_adapter_state { BT_OFF = 0, BT_INIT, BT_ON, BT_FAILED };

#define BT_CMDQ 24
struct bt_host {
    struct bt_platform pf;
    uint8_t state;
    bool want_on;
    uint16_t vendor, product;
    uint8_t hci_ver;
    uint16_t manufacturer;
    bt_addr_t addr;
    char fw_status[64];
    uint8_t init_step;
    /* HCI command flow control */
    struct {
        uint8_t buf[259];
        uint16_t len;
    } cmdq[BT_CMDQ];
    int cmdq_r, cmdq_w;
    uint8_t credits;
    uint16_t pending_op;
    uint64_t pending_ms;
    uint32_t cmd_timeouts;
    /* ACL buffers */
    uint16_t acl_mtu, le_mtu;
    uint16_t acl_total, le_total, acl_free, le_free;
    bool le_shared;
    struct {
        uint16_t handle;
        uint16_t len;
        uint8_t buf[1028];
    } aclq[32];
    int aclq_r, aclq_w;
    /* transport reassembly */
    uint8_t evbuf[260];
    uint16_t evlen;
    uint8_t aclbuf[1100];
    uint16_t acllen;
    /* devices, bonds, connections */
    struct bt_dev devs[BT_MAX_DEV];
    struct bt_bond bonds[BT_MAX_BONDS];
    struct bt_conn conns[BT_MAX_CONN];
    /* scanning / connecting */
    bool discovering, scanning, scan_active, inquiring;
    uint32_t disc_gen;       /* incremented when a discovery starts */
    uint64_t discover_until;
    bool connecting;         /* LE Create Connection outstanding */
    bt_addr_t connect_addr;
    uint8_t connect_type;
    uint64_t connect_ms;
    int pair_dev;            /* device a user asked to pair, -1 none */
    uint64_t pair_deadline;
    uint64_t last_tick, last_status;
    /* agent replies */
    bool agent_confirm_pending;
    /* counters */
    uint64_t events, acl_in, acl_out, bad_packets;
    uint32_t pairings_ok, pairings_failed, reconnects;
    /* 2.2: paging bonded audio devices (automatic reconnection) */
    bool paging;
    bt_addr_t page_addr;
    uint64_t page_ms;
    struct {
        bool want;           /* reconnect this bond when it is away */
        uint64_t next_ms, lost_ms;
        uint32_t attempts;
    } autoc[BT_MAX_BONDS];
    uint32_t audio_reconnects;
};

/* ---- the service's entry points ------------------------------------------------ */
void bt_host_init(struct bt_host *h, const struct bt_platform *pf, uint16_t vendor, uint16_t product);
/* Loads bonds (from the store) before power on. */
void bt_host_set_bonds(struct bt_host *h, const struct bt_bond *b, int n);
void bt_host_power(struct bt_host *h, bool on);
void bt_host_usb_in(struct bt_host *h, int rec_kind, const uint8_t *data, size_t len);
void bt_host_tick(struct bt_host *h);
/* User requests; addresses as text. Return 0 or a negative error and a
 * reason in *why. */
int bt_host_discover(struct bt_host *h, bool on);
int bt_host_pair(struct bt_host *h, const bt_addr_t *a, const char **why);
int bt_host_forget(struct bt_host *h, const bt_addr_t *a);
int bt_host_disconnect(struct bt_host *h, const bt_addr_t *a);
int bt_host_passkey_reply(struct bt_host *h, const bt_addr_t *a, uint32_t passkey);
int bt_host_confirm_reply(struct bt_host *h, const bt_addr_t *a, bool yes);
/* LE credit-based channel echo test (bt l2test). */
int bt_host_l2test(struct bt_host *h, const bt_addr_t *a, uint16_t psm, uint16_t sdu_len, int count);
size_t bt_host_status(struct bt_host *h, char *out, size_t cap);
/* LED bits from the display server (1 scroll, 2 num, 4 caps). */
void bt_host_set_leds(struct bt_host *h, uint8_t bits);
/* 2.2: connect (page) a bonded classic audio device now. */
int bt_host_connect(struct bt_host *h, const bt_addr_t *a);

/* ---- 2.2 audio (A2DP source, AVRCP) ------------------------------------------------ */
/* The link whose A2DP stream is open (one at a time), or NULL. */
struct bt_conn *bt_host_audio_conn(struct bt_host *h);
/* Starts / suspends the stream (AVDTP START / SUSPEND). 0 = sent or already
 * in that state, -1 = no open stream. */
int bt_host_audio_start(struct bt_host *h);
int bt_host_audio_suspend(struct bt_host *h);
bool bt_host_audio_streaming(struct bt_host *h);
/* Media packets the transport can take now (ACL queue room). */
int bt_host_audio_room(struct bt_host *h);
/* One media packet: n SBC frames of frame_len bytes each (RTP header and
 * SBC payload header added here); samples = PCM frames per SBC frame.
 * Returns 0, -1 (no stream) or -2 (no room: dropped and counted). */
int bt_host_audio_send(struct bt_host *h, const uint8_t *frames, int n, int frame_len, int samples);
/* SBC frames that fit one media packet with the sink's MTU. */
int bt_host_audio_frames_per_packet(struct bt_host *h);
/* System volume 0..100 to the device (AVRCP SetAbsoluteVolume when supported). */
int bt_host_audio_volume(struct bt_host *h, int vol);
size_t bt_host_audio_status(struct bt_host *h, char *out, size_t cap);

/* ---- internal, shared between the files ---------------------------------------- */
void bt_log(struct bt_host *h, int level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void bt_notify(struct bt_host *h, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
uint64_t bt_now(struct bt_host *h);
void bt_rand(struct bt_host *h, uint8_t *b, size_t n);

/* hci.c */
void hci_cmd(struct bt_host *h, uint16_t op, const void *params, uint8_t plen);
void hci_pump(struct bt_host *h);   /* sends queued commands and ACL within the credits */
void hci_transport_in(struct bt_host *h, int kind, const uint8_t *d, size_t n);
void hci_acl_send(struct bt_host *h, struct bt_conn *c, uint16_t cid, const uint8_t *payload, size_t len);
void hci_reset_queues(struct bt_host *h);
void hci_completed(struct bt_host *h, uint16_t handle, uint16_t n);
bool hci_conn_is_le(struct bt_host *h, uint16_t handle);

/* host.c, called by hci.c */
void host_event(struct bt_host *h, const uint8_t *ev, size_t n);
void host_acl(struct bt_host *h, uint16_t handle, const uint8_t *frame, size_t n);
struct bt_conn *host_conn(struct bt_host *h, uint16_t handle);
struct bt_dev *host_dev_of(struct bt_host *h, struct bt_conn *c);
int host_bond_of(struct bt_host *h, struct bt_conn *c);
void host_save_bonds(struct bt_host *h);
void host_pair_result(struct bt_host *h, struct bt_conn *c, bool ok, const char *why);
void host_hid_ready(struct bt_host *h, struct bt_conn *c);
void host_battery(struct bt_host *h, struct bt_conn *c, uint8_t level);
void host_disconnect(struct bt_host *h, struct bt_conn *c, uint8_t reason);
void host_security_request(struct bt_host *h, struct bt_conn *c, uint8_t auth);
void host_sdp_done(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, bool ok);

/* l2cap.c */
void l2cap_frame(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n);
void l2cap_send(struct bt_host *h, struct bt_conn *c, uint16_t cid, const uint8_t *p, size_t n);
struct bt_chan *l2cap_connect(struct bt_host *h, struct bt_conn *c, uint16_t psm);
void l2cap_close(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
struct bt_chan *l2cap_chan_psm(struct bt_conn *c, uint16_t psm);
struct bt_chan *l2cap_le_coc_connect(struct bt_host *h, struct bt_conn *c, uint16_t psm);
int l2cap_le_coc_send(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *sdu, size_t n);
void l2cap_le_param_update(struct bt_host *h, struct bt_conn *c, const uint8_t *req, size_t n, uint8_t ident);
/* host.c callbacks */
void host_chan_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
void host_chan_closed(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
void host_chan_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n);
bool host_accept_psm(struct bt_host *h, struct bt_conn *c, uint16_t psm);

/* att.c */
void att_pdu(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n);
void gatt_start(struct bt_host *h, struct bt_conn *c);
void gatt_tick(struct bt_host *h, struct bt_conn *c);
void gatt_write_leds(struct bt_host *h, struct bt_conn *c, uint8_t hid_leds);
void gatt_exchange_mtu(struct bt_host *h, struct bt_conn *c);

/* smp.c */
void smp_init(struct bt_host *h, struct bt_conn *c);
void smp_start(struct bt_host *h, struct bt_conn *c);     /* we are central: send Pairing Request */
void smp_pdu(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n);
void smp_encrypted(struct bt_host *h, struct bt_conn *c, bool ok);
void smp_tick(struct bt_host *h, struct bt_conn *c);
bool smp_active(struct bt_conn *c);
int smp_passkey_reply(struct bt_host *h, struct bt_conn *c, uint32_t pk);
int smp_confirm_reply(struct bt_host *h, struct bt_conn *c, bool yes);
size_t smp_state_size(void);

/* sdp.c */
enum { SDP_WANT_HID = 0, SDP_WANT_AUDIO = 1 };
void sdp_start(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
/* 2.2: our SDP server (A2DP source, AVRCP controller and target records). */
void sdp_server(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n);
/* The response to one request PDU, at most `max` bytes of attribute data
 * per PDU; returns its length (0 = nothing to send). */
size_t sdp_server_respond(const uint8_t *req, size_t n, uint16_t max, uint8_t *out, size_t cap);
/* Walks a ServiceSearchAttribute response for the A2DP sink and AVRCP records. */
int sdp_audio_info(const uint8_t *d, size_t n, struct bt_sdp_audio *out);
void sdp_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n);
/* Data-element walk: finds the HID descriptor (0x22) in an attribute list
 * (a ServiceSearchAttribute response, all records). */
int sdp_find_hid_descriptor(const uint8_t *d, size_t n, uint8_t *out, size_t cap, uint16_t *psm_ctrl, uint16_t *psm_intr);

/* a2dp.c (2.2, AVDTP 1.3 as the source) */
#define PSM_AVDTP 0x0019
#define PSM_AVCTP 0x0017
void a2dp_connect(struct bt_host *h, struct bt_conn *c);
void a2dp_chan_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
void a2dp_chan_closed(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
void a2dp_sig(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n);
void a2dp_tick(struct bt_host *h, struct bt_conn *c);
bool a2dp_is_open(const struct bt_conn *c);
bool a2dp_is_streaming(const struct bt_conn *c);
int a2dp_start(struct bt_host *h, struct bt_conn *c);
int a2dp_suspend(struct bt_host *h, struct bt_conn *c);
const char *a2dp_state_name(const struct bt_conn *c);
/* Finds the SBC codec information elements in a service capability list
 * (0 found, -1 not SBC / malformed). */
int a2dp_find_sbc(const uint8_t *caps, size_t n, uint8_t ie[4]);
/* Picks our configuration from a sink's SBC capabilities (48 kHz, 8
 * subbands, joint stereo preferred, 16 blocks, loudness, bitpool <= 53). */
int a2dp_choose(const uint8_t caps[4], struct sbc_cfg *cfg, uint8_t ie[4]);

/* avrcp.c (2.2, AVCTP 1.4 + an AVRCP 1.6 subset) */
void avrcp_connect(struct bt_host *h, struct bt_conn *c);
void avrcp_chan_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
void avrcp_chan_closed(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch);
void avrcp_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n);
int avrcp_set_volume(struct bt_host *h, struct bt_conn *c, int vol100);
/* AVRCP's 0..127 volume <-> the system's 0..100 (a round trip from 0..100 is exact). */
static inline int avrcp_to_vol(int v127) { return (v127 * 100 + 63) / 127; }
static inline int vol_to_avrcp(int v100) { return (v100 * 127 + 50) / 100; }

/* host.c, called by a2dp.c / avrcp.c */
void host_audio_ready(struct bt_host *h, struct bt_conn *c);
void host_audio_event(struct bt_host *h, struct bt_conn *c, int ev, int arg);
void host_audio_failed(struct bt_host *h, struct bt_conn *c, const char *why);
struct bt_chan *l2cap_chan_lcid(struct bt_conn *c, uint16_t lcid);

/* hidmap.c */
int hidmap_init(struct bt_hid *hd, const uint8_t *rmap, size_t n);
/* A report body (no ID byte) for report `id` (0 = no IDs); returns events written. */
int hidmap_report(struct bt_hid *hd, uint8_t id, const uint8_t *body, size_t n, struct aurora_input_event *out, int cap);
int hidmap_release_all(struct bt_hid *hd, struct aurora_input_event *out, int cap);

/* bond.c */
size_t bt_bond_format(const struct bt_bond *b, char *out, size_t cap);
bool bt_bond_parse_line(const char *line, struct bt_bond *b);

#endif
