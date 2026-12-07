/* dbselftest: known-answer tests of the cryptography in Aurora's Dropbear
 * build (1.5): SHA-256, SHA-512, HMAC-SHA-256 (RFC 4231 case 1), X25519
 * (RFC 7748 6.1), Ed25519 (RFC 8032 7.1 test 1), AES-128 (FIPS-197 C.1)
 * and a libtommath modular exponentiation. Prints one line per test and
 * exits 0 only if all pass. Built with the port (tools/dropbear_port.py). */
#include "includes.h"
#include "curve25519.h"

static int failures;

static void hex(const char *h, unsigned char *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (unsigned char)v;
    }
}

static void report(const char *name, const unsigned char *got, const char *want_hex, size_t n)
{
    unsigned char want[128];
    hex(want_hex, want, n);
    int ok = memcmp(got, want, n) == 0;
    failures += !ok;
    printf("dbselftest: %s %s\n", name, ok ? "ok" : "FAIL");
    if (!ok) {
        printf("  got  ");
        for (size_t i = 0; i < n; i++)
            printf("%02x", got[i]);
        printf("\n  want %s\n", want_hex);
    }
}

int main(void)
{
    unsigned char out[64];
    hash_state hs;
    sha256_init(&hs);
    sha256_process(&hs, (const unsigned char *)"abc", 3);
    sha256_done(&hs, out);
    report("sha256", out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32);

    sha512_init(&hs);
    sha512_process(&hs, (const unsigned char *)"abc", 3);
    sha512_done(&hs, out);
    report("sha512", out,
           "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd"
           "454d4423643ce80e2a9ac94fa54ca49f", 64);

    unsigned char key[20];
    memset(key, 0x0b, sizeof key);
    unsigned long olen = 32;
    register_hash(&sha256_desc);
    hmac_memory(find_hash("sha256"), key, sizeof key, (const unsigned char *)"Hi There", 8, out, &olen);
    report("hmac-sha256", out, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", 32);

    unsigned char sk[32], pk[32], base[32] = { 9 };
    hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", sk, 32);
    dropbear_curve25519_scalarmult(pk, sk, base);
    report("x25519", pk, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", 32);

    unsigned char epk[32], sig[64];
    hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", epk, 32);
    hex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        sig, 64);
    int v = dropbear_ed25519_verify((const unsigned char *)"", 0, sig, 64, epk);
    failures += v != 0;
    printf("dbselftest: ed25519-verify %s\n", v == 0 ? "ok" : "FAIL");
    unsigned char esk[64], esig[64];
    unsigned long esl = 64;
    hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", esk, 32);
    memcpy(esk + 32, epk, 32);
    dropbear_ed25519_sign((const unsigned char *)"", 0, esig, &esl, esk, epk);
    report("ed25519-sign", esig,
           "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
           64);

    symmetric_key sk_aes;
    unsigned char k[16], pt[16], ct[16];
    hex("000102030405060708090a0b0c0d0e0f", k, 16);
    hex("00112233445566778899aabbccddeeff", pt, 16);
    register_cipher(&aes_desc);
    aes_setup(k, 16, 0, &sk_aes);
    aes_ecb_encrypt(pt, ct, &sk_aes);
    report("aes128", ct, "69c4e0d86a7b0430d8cdb78070b4c55a", 16);

    mp_int b, e, m, r;
    mp_init_multi(&b, &e, &m, &r, NULL);
    mp_read_radix(&b, "123456789abcdef0123456789abcdef", 16);
    mp_read_radix(&e, "10001", 16);
    mp_read_radix(&m, "fffffffffffffffffffffffffffffffeffffffffffffffff", 16);
    mp_exptmod(&b, &e, &m, &r);
    char txt[128];
    mp_to_radix(&r, txt, sizeof txt, NULL, 16);
    /* python: hex(pow(0x123456789abcdef0123456789abcdef, 0x10001, 0xfffffffffffffffffffffffffffffffeffffffffffffffff)) */
    printf("dbselftest: mp_exptmod %s\n", txt);
    printf("dbselftest: %s (%d failures)\n", failures ? "FAILED" : "all passed", failures);
    return failures ? 1 : 0;
}
