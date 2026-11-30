#ifndef AURORA_UPDATE_FEED_H
#define AURORA_UPDATE_FEED_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

/* 2.3: the signed release feed (docs/updates.md, D-2.3-1..3).
 *
 * feed (text, LF line ends, every key exactly once, in this order):
 *   aurora-update-feed 1
 *   channel <name>
 *   serial <n>              feed sequence number; never decreases (replay)
 *   issued <unix seconds>
 *   expires <unix seconds>  at most FEED_MAX_VALIDITY after issued
 *   release <n>             the release's sequence number (anti-rollback)
 *   version <string>
 *   file kernel <size> <sha256 hex> <https url>
 *   file initramfs <size> <sha256 hex> <https url>
 *   file loader <size> <sha256 hex> <https url>
 *
 * feed.sig: `ssh-keygen -Y sign -n aurora-update-feed` over the feed bytes
 * with the release key (an armored SSHSIG, Ed25519, SHA-512). Portable C:
 * the updater, the host tests and the fuzz target. */

#define FEED_MAX 4096
#define FEED_SIG_MAX 2048
#define FEED_NFILES 3
#define FEED_NAMESPACE "aurora-update-feed"
#define FEED_MAX_VALIDITY (31 * 86400)
#define FEED_MAX_SKEW 86400   /* `issued` may be this far ahead of the clock */
#define FEED_MAX_FILE (64u << 20)

enum { FEED_KERNEL = 0, FEED_INITRAMFS = 1, FEED_LOADER = 2 };

struct feed_file {
    uint32_t size;
    uint8_t sha256[32];
    char url[256];
};

struct feed {
    char channel[32];
    uint64_t serial;
    int64_t issued, expires;
    uint32_t release;
    char version[40];
    struct feed_file f[FEED_NFILES];
};

/* The device's view, from the boot-state sector and the running build. */
struct feed_policy {
    int64_t now;              /* seconds since 1970 (RTC) */
    uint64_t last_serial;     /* highest serial accepted on this machine */
    uint32_t running_release; /* release of the running system */
    uint32_t floor_release;   /* highest release installed here (0 = none) */
    uint32_t failed_release;  /* last release rolled back here (0 = none) */
};

enum {
    FEED_OK = 0,
    FEED_E_FORMAT = -1,     /* not a well-formed feed */
    FEED_E_SIGFORMAT = -2,  /* signature is not an SSHSIG we accept */
    FEED_E_BADSIG = -3,     /* signature does not verify */
    FEED_E_WRONGKEY = -4,   /* signed by a key that is not trusted */
    FEED_E_NAMESPACE = -5,  /* signed for another purpose */
    FEED_E_REPLAY = -6,     /* serial older than one already accepted */
    FEED_E_EXPIRED = -7,
    FEED_E_FUTURE = -8,     /* issued in the future (clock or feed wrong) */
    FEED_E_VALIDITY = -9,   /* validity window too long */
    FEED_E_DOWNGRADE = -10, /* release older than running/installed */
    FEED_E_UPTODATE = -11,  /* release is the running one */
    FEED_E_ROLLEDBACK = -12,/* this release failed to boot here before */
    FEED_E_CLOCK = -13,     /* the clock is not set (before 2026) */
    FEED_E_KEY = -14,       /* the trusted-key file is unusable */
};

const char *feed_strerror(int e);
/* Strict parse; FEED_OK or FEED_E_FORMAT. */
int feed_parse(const char *text, size_t len, struct feed *out);
/* "ssh-ed25519 <base64> [comment]" -> 32-byte key. 0 on success. */
int feed_parse_pubkey(const char *line, size_t len, uint8_t pk[32]);
/* Verifies an armored SSHSIG over msg for namespace ns under pk. */
int feed_sshsig_verify(const char *sig, size_t siglen, const char *ns, const uint8_t *msg, size_t mlen,
                       const uint8_t pk[32]);
/* Signature, then parse. */
int feed_verify(const char *text, size_t len, const char *sig, size_t siglen, const uint8_t pk[32], struct feed *out);
/* Freshness (serial, issued/expires) and anti-rollback (release). FEED_OK
 * means: install this. */
int feed_check(const struct feed *f, const struct feed_policy *p);
/* Base64 (RFC 4648, ignoring whitespace). Returns the length or -1. */
long feed_b64decode(const char *in, size_t len, uint8_t *out, size_t cap);

#endif
