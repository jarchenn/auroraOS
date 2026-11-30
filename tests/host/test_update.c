/* 2.3 signed updates: SHA-512 and Ed25519 (RFC vectors), the SSHSIG
 * verifier against a signature made by `ssh-keygen -Y sign`, the feed
 * parser, the freshness/anti-rollback rules, and the boot-state sector
 * (boot counting and rollback decisions, torn writes). */
#include "harness.h"
#include "ed25519.h"
#include "feed.h"
#include "fs/bootstate.h"
#include <stdlib.h>

const char *t_suite = "update";

static void unhex(const char *h, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

TEST(sha512_vectors)
{
    uint8_t h[64], want[64];
    sha512("abc", 3, h);
    unhex("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd"
          "454d4423643ce80e2a9ac94fa54ca49f", want, 64);
    CHECK(!memcmp(h, want, 64));
    sha512("", 0, h);
    unhex("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f"
          "63b931bd47417a81a538327af927da3e", want, 64);
    CHECK(!memcmp(h, want, 64));
    /* 112 and 128 bytes: the padding boundaries */
    static const char *m112 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    sha512(m112, strlen(m112), h);
    unhex("8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433a"
          "c7d329eeb6dd26545e96e55b874be909", want, 64);
    CHECK(!memcmp(h, want, 64));
    /* streaming in odd pieces gives the same digest */
    struct sha512 s;
    sha512_init(&s);
    for (size_t i = 0; i < strlen(m112); i += 7)
        sha512_update(&s, m112 + i, strlen(m112) - i < 7 ? strlen(m112) - i : 7);
    uint8_t h2[64];
    sha512_final(&s, h2);
    CHECK(!memcmp(h, h2, 64));
}

TEST(ed25519_rfc8032)
{
    uint8_t pk[32], sig[64];
    unhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", pk, 32);
    unhex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0"
          "595bbe24655141438e7a100b", sig, 64);
    CHECK(ed25519_verify(sig, (const uint8_t *)"", 0, pk));
    uint8_t m = 0x72;
    CHECK(!ed25519_verify(sig, &m, 1, pk)); /* other message */
    unhex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", pk, 32);
    unhex("92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2e"
          "aeb4302aeeb00d291612bb0c00", sig, 64);
    CHECK(ed25519_verify(sig, &m, 1, pk));
    for (int bit = 0; bit < 512; bit += 37) { /* any flipped bit fails */
        sig[bit / 8] ^= (uint8_t)(1 << (bit % 8));
        CHECK(!ed25519_verify(sig, &m, 1, pk));
        sig[bit / 8] ^= (uint8_t)(1 << (bit % 8));
    }
    /* S + L (malleable twin) is refused */
    uint8_t s2[64];
    memcpy(s2, sig, 64);
    static const uint8_t L[32] = { 0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
                                   0xa2, 0xde, 0xf9, 0xde, 0x14, [31] = 0x10 };
    int c = 0;
    for (int i = 0; i < 32; i++) {
        int v = s2[32 + i] + L[i] + c;
        s2[32 + i] = (uint8_t)v;
        c = v >> 8;
    }
    CHECK(!ed25519_verify(s2, &m, 1, pk));
}

/* Made with tools/update_keys.py (byte-identical to ssh-keygen -Y sign,
 * checked by tools/update_test.py) and the public test key. */
static const char FEED[] =
    "aurora-update-feed 1\n"
    "channel stable\n"
    "serial 7\n"
    "issued 1795000000\n"
    "expires 1796000000\n"
    "release 901\n"
    "version 0.9.0+upd-b\n"
    "file kernel 1234 8254c329a92850f6d539dd376f4816ee2764517da5e0235514af433164480d7a "
    "https://updates.aurora.test:8443/b/kernel.elf\n"
    "file initramfs 5678 de7d1b721a1e0632b7cf04edf5032c8ecffa9f9a08492152b926f1a5a7e765d7 "
    "https://updates.aurora.test:8443/b/initramfs.img\n"
    "file loader 99 acac86c0e609ca906f632b0e2dacccb2b77d22b0621f20ebece1a4835b93f6f0 "
    "https://updates.aurora.test:8443/b/BOOTX64.EFI\n";
static const char FEED_SIG[] = "-----BEGIN SSH SIGNATURE-----\n"
                               "U1NIU0lHAAAAAQAAADMAAAALc3NoLWVkMjU1MTkAAAAgqZnO/FexJ3LgPoj/Ie/FnqSt3v\n"
                               "GWjLgRIj5eHlLdnKUAAAASYXVyb3JhLXVwZGF0ZS1mZWVkAAAAAAAAAAZzaGE1MTIAAABT\n"
                               "AAAAC3NzaC1lZDI1NTE5AAAAQOgg1xhgW5LsoA5QNNQoxX51jINWwHi/mIHN87kpbuWCzR\n"
                               "gBb2RA+DC6ET/uGz4LgNHjjpp8TWlKKp/mV2z+lAE=\n"
                               "-----END SSH SIGNATURE-----\n";
/* `ssh-keygen -Y sign -f <test key> -n aurora-update-feed` of "hello feed\n" */
static const char SSHKEYGEN_SIG[] = "-----BEGIN SSH SIGNATURE-----\n"
                                    "U1NIU0lHAAAAAQAAADMAAAALc3NoLWVkMjU1MTkAAAAgqZnO/FexJ3LgPoj/Ie/FnqSt3v\n"
                                    "GWjLgRIj5eHlLdnKUAAAASYXVyb3JhLXVwZGF0ZS1mZWVkAAAAAAAAAAZzaGE1MTIAAABT\n"
                                    "AAAAC3NzaC1lZDI1NTE5AAAAQHIv43DmdBthGu6ihiTHu8h94g35HxHuD4zbF0w6GbveI9\n"
                                    "OEJWL+ryhoBDo7e14RtgrTZW95JcObD6x8q2DOEwQ=\n"
                                    "-----END SSH SIGNATURE-----\n";
static const char TEST_PUB[] =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIKmZzvxXsSdy4D6I/yHvxZ6krd7xloy4ESI+Xh5S3Zyl aurora-update-test@build\n";
/* a different key (RFC 8032 test 1) */
static const char OTHER_PUB[] = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAINdamAGCsQq31Uv+08lkBzoO4XLz2qYjJa8CGmj3B1Ea\n";

TEST(sshsig)
{
    uint8_t pk[32], other[32];
    CHECK_EQ(feed_parse_pubkey(TEST_PUB, strlen(TEST_PUB), pk), 0);
    CHECK_EQ(feed_parse_pubkey(OTHER_PUB, strlen(OTHER_PUB), other), 0);
    CHECK(feed_parse_pubkey("ssh-rsa AAAA x", 13, pk) != 0);
    CHECK_EQ(feed_parse_pubkey(TEST_PUB, strlen(TEST_PUB), pk), 0);
    const char *msg = "hello feed\n";
    CHECK_EQ(feed_sshsig_verify(SSHKEYGEN_SIG, strlen(SSHKEYGEN_SIG), FEED_NAMESPACE, (const uint8_t *)msg,
                                strlen(msg), pk),
             FEED_OK);
    CHECK_EQ(feed_sshsig_verify(SSHKEYGEN_SIG, strlen(SSHKEYGEN_SIG), FEED_NAMESPACE, (const uint8_t *)"hello feeD\n",
                                11, pk),
             FEED_E_BADSIG);
    CHECK_EQ(feed_sshsig_verify(SSHKEYGEN_SIG, strlen(SSHKEYGEN_SIG), "aurora-release", (const uint8_t *)msg,
                                strlen(msg), pk),
             FEED_E_NAMESPACE);
    CHECK_EQ(feed_sshsig_verify(SSHKEYGEN_SIG, strlen(SSHKEYGEN_SIG), FEED_NAMESPACE, (const uint8_t *)msg,
                                strlen(msg), other),
             FEED_E_WRONGKEY);
    /* armor damage */
    char bad[sizeof SSHKEYGEN_SIG];
    memcpy(bad, SSHKEYGEN_SIG, sizeof bad);
    bad[5] = 'X';
    CHECK_EQ(feed_sshsig_verify(bad, strlen(bad), FEED_NAMESPACE, (const uint8_t *)msg, strlen(msg), pk),
             FEED_E_SIGFORMAT);
    memcpy(bad, SSHKEYGEN_SIG, sizeof bad);
    bad[40] = bad[40] == 'A' ? 'B' : 'A'; /* inside the public key */
    CHECK(feed_sshsig_verify(bad, strlen(bad), FEED_NAMESPACE, (const uint8_t *)msg, strlen(msg), pk) != FEED_OK);
    /* the signature bytes (near the end of the base64) */
    memcpy(bad, SSHKEYGEN_SIG, sizeof bad);
    char *e = strstr(bad, "=\n-----END");
    e[-3] = e[-3] == 'A' ? 'B' : 'A';
    CHECK(feed_sshsig_verify(bad, strlen(bad), FEED_NAMESPACE, (const uint8_t *)msg, strlen(msg), pk) != FEED_OK);
    CHECK_EQ(feed_sshsig_verify(SSHKEYGEN_SIG, 40, FEED_NAMESPACE, (const uint8_t *)msg, strlen(msg), pk),
             FEED_E_SIGFORMAT); /* truncated */
}

TEST(feed_parse_and_verify)
{
    uint8_t pk[32];
    feed_parse_pubkey(TEST_PUB, strlen(TEST_PUB), pk);
    struct feed f;
    CHECK_EQ(feed_verify(FEED, strlen(FEED), FEED_SIG, strlen(FEED_SIG), pk, &f), FEED_OK);
    CHECK_STR(f.channel, "stable");
    CHECK_EQ(f.serial, 7);
    CHECK_EQ(f.issued, 1795000000);
    CHECK_EQ(f.expires, 1796000000);
    CHECK_EQ(f.release, 901);
    CHECK_STR(f.version, "0.9.0+upd-b");
    CHECK_EQ(f.f[FEED_KERNEL].size, 1234);
    CHECK_EQ(f.f[FEED_LOADER].size, 99);
    CHECK_EQ(f.f[FEED_KERNEL].sha256[0], 0x82);
    CHECK_STR(f.f[FEED_INITRAMFS].url, "https://updates.aurora.test:8443/b/initramfs.img");
    /* any changed byte of the feed breaks the signature */
    char t[sizeof FEED];
    for (size_t i = 0; i < strlen(FEED); i += 13) {
        memcpy(t, FEED, sizeof t);
        t[i] ^= 1;
        CHECK_EQ(feed_verify(t, strlen(FEED), FEED_SIG, strlen(FEED_SIG), pk, &f), FEED_E_BADSIG);
    }
    CHECK_EQ(feed_verify(FEED, strlen(FEED) - 1, FEED_SIG, strlen(FEED_SIG), pk, &f), FEED_E_BADSIG);
    uint8_t other[32];
    feed_parse_pubkey(OTHER_PUB, strlen(OTHER_PUB), other);
    CHECK_EQ(feed_verify(FEED, strlen(FEED), FEED_SIG, strlen(FEED_SIG), other, &f), FEED_E_WRONGKEY);
}

static int parse_edit(const char *from, const char *to)
{
    static char buf[FEED_MAX + 64];
    const char *p = strstr(FEED, from);
    if (!p)
        return 99;
    size_t pre = (size_t)(p - FEED);
    memcpy(buf, FEED, pre);
    strcpy(buf + pre, to);
    strcat(buf, p + strlen(from));
    struct feed f;
    return feed_parse(buf, strlen(buf), &f);
}

TEST(feed_parser_is_strict)
{
    struct feed f;
    CHECK_EQ(feed_parse(FEED, strlen(FEED), &f), FEED_OK);
    CHECK_EQ(parse_edit("feed 1\n", "feed 2\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial 07\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial -7\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial 99999999999999999999999\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial  7\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial 7 \n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial 7\r\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", ""), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("serial 7\n", "serial 7\nserial 8\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("release 901\n", "release 0\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("version 0.9.0+upd-b\n", "version 0.9 b\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("version 0.9.0+upd-b\n", "version a/b\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("https://updates.aurora.test:8443/b/kernel.elf", "http://x/kernel.elf"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("kernel 1234", "kernel 0"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("kernel 1234", "kernel 99999999999"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("8254c3", "8254C3"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("8254c3", "8254c"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("file loader", "file lowder"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("BOOTX64.EFI\n", "BOOTX64.EFI\nextra 1\n"), FEED_E_FORMAT);
    CHECK_EQ(parse_edit("BOOTX64.EFI\n", "BOOTX64.EFI"), FEED_E_FORMAT); /* last line without LF */
    CHECK_EQ(parse_edit("channel stable", "channel st\001ble"), FEED_E_FORMAT);
    CHECK_EQ(feed_parse(FEED, FEED_MAX + 1, &f), FEED_E_FORMAT);
    CHECK_EQ(feed_parse("", 0, &f), FEED_E_FORMAT);
}

TEST(feed_policy)
{
    struct feed f;
    feed_parse(FEED, strlen(FEED), &f);
    struct feed_policy p = { .now = 1795500000, .last_serial = 7, .running_release = 900 };
    CHECK_EQ(feed_check(&f, &p), FEED_OK);
    p.last_serial = 8;
    CHECK_EQ(feed_check(&f, &p), FEED_E_REPLAY);
    p.last_serial = 6;
    CHECK_EQ(feed_check(&f, &p), FEED_OK);
    p.now = 1796000000;
    CHECK_EQ(feed_check(&f, &p), FEED_E_EXPIRED);
    p.now = 1795000000 - FEED_MAX_SKEW - 1;
    CHECK_EQ(feed_check(&f, &p), FEED_E_FUTURE);
    p.now = 1000000000;
    CHECK_EQ(feed_check(&f, &p), FEED_E_CLOCK);
    p.now = 1795500000;
    p.running_release = 901;
    CHECK_EQ(feed_check(&f, &p), FEED_E_UPTODATE);
    p.running_release = 902;
    CHECK_EQ(feed_check(&f, &p), FEED_E_DOWNGRADE);
    p.running_release = 900;
    p.floor_release = 905; /* rolled back to 900 after 905 was installed */
    CHECK_EQ(feed_check(&f, &p), FEED_E_DOWNGRADE);
    p.floor_release = 900;
    p.failed_release = 901;
    CHECK_EQ(feed_check(&f, &p), FEED_E_ROLLEDBACK);
    p.failed_release = 0;
    f.expires = f.issued + FEED_MAX_VALIDITY + 1;
    CHECK_EQ(feed_check(&f, &p), FEED_E_VALIDITY);
}

/* ---- boot state ------------------------------------------------------------------ */

TEST(bootstate_encoding)
{
    uint8_t a[512], b[512], z[512];
    memset(z, 0, sizeof z);
    struct bootstate s, out;
    int slot = 7;
    CHECK_EQ(bs_load(z, z, &out, &slot), BS_LOAD_EMPTY);
    CHECK_EQ(slot, 0);
    memset(&s, 0, sizeof s);
    s.seq = 5;
    s.state = BS_TRIAL;
    s.trial_gen = 4;
    strcpy(s.trial_version, "0.9.0+x");
    bs_encode(&s, a);
    s.seq = 6;
    s.failures = 1;
    bs_encode(&s, b);
    CHECK_EQ(bs_load(a, b, &out, &slot), BS_LOAD_OK);
    CHECK_EQ(out.seq, 6);
    CHECK_EQ(out.failures, 1);
    CHECK_EQ(slot, 0); /* next write goes over the older copy */
    b[100] ^= 1;       /* torn write of the newer copy: the older one stands */
    CHECK_EQ(bs_load(a, b, &out, &slot), BS_LOAD_OK);
    CHECK_EQ(out.seq, 5);
    CHECK_EQ(slot, 1);
    CHECK_STR(out.trial_version, "0.9.0+x");
    uint8_t junk[512];
    memset(junk, 0x5a, sizeof junk);
    CHECK_EQ(bs_load(junk, z, &out, &slot), BS_LOAD_FOREIGN); /* someone else's data: never write */
}

TEST(bootstate_trial_and_rollback)
{
    struct bootstate s;
    memset(&s, 0, sizeof s);
    s.feed_serial = 3;
    char cmd[] = "trial gen=5 release=902 version=0.9.0+c good=4 good_release=901 good_version=0.9.0+b";
    CHECK_EQ(bs_command(&s, cmd, strlen(cmd), 4), 0);
    CHECK_EQ(s.state, BS_TRIAL);
    CHECK_EQ(s.trial_gen, 5);
    CHECK_EQ(s.good_gen, 4);
    CHECK_STR(s.good_version, "0.9.0+b");
    CHECK_EQ(s.failures, 0);
    /* booting the old system (before the menu switched): nothing counted */
    CHECK_EQ(bs_on_boot(&s, 4), BS_ACT_NONE);
    /* two boots of the new system that never reach the desktop */
    CHECK_EQ(bs_on_boot(&s, 5), BS_ACT_TRIAL);
    CHECK_EQ(s.failures, 1);
    CHECK_EQ(bs_on_boot(&s, 5), BS_ACT_TRIAL);
    CHECK_EQ(s.failures, 2);
    /* the third start rolls back */
    CHECK_EQ(bs_on_boot(&s, 5), BS_ACT_ROLLBACK);
    bs_rolled_back(&s);
    CHECK_EQ(s.state, BS_ROLLED_BACK);
    CHECK_EQ(s.failed_release, 902);
    CHECK_EQ(s.notice, 1);
    CHECK_EQ(s.rollbacks, 1);
    CHECK_EQ(bs_on_boot(&s, 4), BS_ACT_NONE);
    CHECK(!bs_command(&s, "ack", 3, 4));
    CHECK_EQ(s.notice, 0);
    CHECK_EQ(s.feed_serial, 3); /* kept across everything */
    char text[1024];
    bs_format(&s, true, 4, text, sizeof text);
    CHECK(strstr(text, "state=rolled-back") != NULL);
    CHECK(strstr(text, "failed_release=902") != NULL);
}

TEST(bootstate_trial_ok)
{
    struct bootstate s;
    memset(&s, 0, sizeof s);
    char cmd[] = "trial gen=2 release=901 version=b good=1 good_release=900 good_version=a";
    CHECK_EQ(bs_command(&s, cmd, strlen(cmd), 1), 0);
    CHECK_EQ(bs_on_boot(&s, 2), BS_ACT_TRIAL);
    CHECK(!bs_command(&s, "ok", 2, 1)); /* the old system's desktop does not confirm the new one */
    CHECK_EQ(s.state, BS_TRIAL);
    CHECK(!bs_command(&s, "ok", 2, 2));
    CHECK_EQ(s.state, BS_GOOD);
    CHECK_EQ(s.good_gen, 2);
    CHECK_EQ(s.floor_release, 901);
    CHECK_EQ(s.failures, 0);
    CHECK_EQ(bs_on_boot(&s, 2), BS_ACT_NONE);
    /* feed serials only go up */
    CHECK(!bs_command(&s, "feed serial=9", 13, 2));
    CHECK_EQ(s.feed_serial, 9);
    CHECK(bs_command(&s, "feed serial=8", 13, 2) != 0);
    CHECK_EQ(s.feed_serial, 9);
    CHECK(bs_command(&s, "bogus", 5, 2) != 0);
    CHECK(bs_command(&s, "trial gen=x", 11, 2) != 0);
    char c2[] = "trial gen=3 release=902 version=c good=9 good_release=901 good_version=b";
    CHECK(bs_command(&s, c2, strlen(c2), 2) != 0); /* "good" must be the running generation */
}

void run_tests(void)
{
    RUN(sha512_vectors);
    RUN(ed25519_rfc8032);
    RUN(sshsig);
    RUN(feed_parse_and_verify);
    RUN(feed_parser_is_strict);
    RUN(feed_policy);
    RUN(bootstate_encoding);
    RUN(bootstate_trial_and_rollback);
    RUN(bootstate_trial_ok);
}
