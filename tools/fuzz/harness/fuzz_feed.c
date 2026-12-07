/* Fuzz the 2.3 update feed parser and signature verifier (user/update/feed.c)
 * and the boot-state record (kernel/fs/bootstate.c). The feed and its
 * signature arrive over the network; the record is read from the disk.
 *
 * Input: byte 0 selects the target, the rest is its data.
 *   0: feed text through feed_parse; a parsed feed must satisfy the
 *      parser's contract (strings terminated, sizes and URLs as specified)
 *      and feed_check must not crash for any policy derived from the input
 *   1: an armored signature (first half) over a message (second half)
 *      through feed_sshsig_verify with the test key; it must never accept
 *   2: an "ssh-ed25519 ..." public-key line and base64
 *   3: two boot-state sectors (1024 bytes) through bs_load, then the rest
 *      as /dev/bootstate commands
 * Contract: no crash, no out-of-bounds access (ASan), no undefined
 * behaviour (UBSan), and no forged signature verifies. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "feed.h"
#include "ed25519.h"
#include "fs/bootstate.h"

static const uint8_t test_pk[32] = { 0xa9, 0x99, 0xce, 0xfc, 0x57, 0xb1, 0x27, 0x72, 0xe0, 0x3e, 0x88,
                                     0xff, 0x21, 0xef, 0xc5, 0x9e, 0xa4, 0xad, 0xde, 0xf1, 0x96, 0x8c,
                                     0xb8, 0x11, 0x22, 0x3e, 0x5e, 0x1e, 0x52, 0xdd, 0x9c, 0xa5 };

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    uint8_t sel = data[0] % 4;
    const uint8_t *d = data + 1;
    size_t n = size - 1;
    if (sel == 0) {
        struct feed f;
        if (feed_parse((const char *)d, n, &f) == FEED_OK) {
            if (!memchr(f.channel, 0, sizeof f.channel) || !memchr(f.version, 0, sizeof f.version) || !f.release)
                abort();
            for (int i = 0; i < FEED_NFILES; i++)
                if (!f.f[i].size || f.f[i].size > FEED_MAX_FILE || strncmp(f.f[i].url, "https://", 8) ||
                    !memchr(f.f[i].url, 0, sizeof f.f[i].url))
                    abort();
            struct feed_policy p = { (int64_t)f.issued + (n & 0xffff), f.serial ^ (n & 3), f.release ^ 1, 0, 0 };
            (void)feed_check(&f, &p);
        }
    } else if (sel == 1) {
        size_t h = n / 2;
        if (feed_sshsig_verify((const char *)d, h, FEED_NAMESPACE, d + h, n - h, test_pk) == FEED_OK)
            abort(); /* only the test key's owner can sign; random input never verifies */
    } else if (sel == 2) {
        uint8_t pk[32], out[256];
        (void)feed_parse_pubkey((const char *)d, n, pk);
        (void)feed_b64decode((const char *)d, n, out, sizeof out);
        if (n >= 64 + 32)
            (void)ed25519_verify(d, d + 96, n - 96, d + 64);
    } else if (n >= 1024) {
        struct bootstate s;
        int slot;
        if (bs_load(d, d + 512, &s, &slot) != BS_LOAD_FOREIGN) {
            const char *c = (const char *)d + 1024;
            size_t cl = n - 1024;
            while (cl) {
                const char *nl = memchr(c, '\n', cl);
                size_t l = nl ? (size_t)(nl - c) : cl;
                (void)bs_command(&s, c, l, (uint32_t)(l & 7));
                (void)bs_on_boot(&s, (uint32_t)(l & 3));
                c += l + (nl ? 1 : 0);
                cl -= l + (nl ? 1 : 0);
            }
            char text[1024];
            uint8_t sec[512];
            bs_format(&s, true, 1, text, sizeof text);
            bs_encode(&s, sec);
        }
    }
    return 0;
}
