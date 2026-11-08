/* Encrypted block device for /home (see fs/crypt.h). Portable. */
#include "fs/crypt.h"
#include "kalloc.h"
#include "lib.h"

#define HDR_VERSION 1u
#define CIPHER_XTS256 1u
#define KDF_ARGON2ID 1u
#define KDF_LEN 96

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32; }

const char *crypt_strerror(int err)
{
    switch (err) {
    case CRYPT_OK: return "ok";
    case CRYPT_E_IO: return "disk I/O error";
    case CRYPT_E_CORRUPT: return "encryption header damaged or unsupported";
    case CRYPT_E_PASS: return "wrong passphrase";
    case CRYPT_E_NOMEM: return "out of memory";
    case CRYPT_E_SMALL: return "device too small";
    case CRYPT_E_PARAM: return "bad parameters";
    default: return "unknown error";
    }
}

bool crypt_check_params(const struct crypt_params *p)
{
    return p->t_cost >= 1 && p->t_cost <= 16 && p->lanes >= 1 && p->lanes <= 4 && p->m_kib >= 8 * p->lanes &&
           p->m_kib <= 256u * 1024u;
}

struct hdr {
    struct crypt_params kp;
    uint8_t salt[CRYPT_SALT], wrapped[CRYPT_MK], check[32];
    uint64_t data_blocks;
};

static bool decode(const uint8_t *b, uint64_t raw_blocks, struct hdr *h)
{
    if (memcmp(b, CRYPT_MAGIC, 8) || crc32(b, 4092) != get32(b + 4092))
        return false;
    if (get32(b + 8) != HDR_VERSION || get32(b + 12) != CIPHER_XTS256 || get32(b + 16) != KDF_ARGON2ID)
        return false;
    h->kp.t_cost = get32(b + 20);
    h->kp.m_kib = get32(b + 24);
    h->kp.lanes = get32(b + 28);
    memcpy(h->salt, b + 32, CRYPT_SALT);
    memcpy(h->wrapped, b + 64, CRYPT_MK);
    memcpy(h->check, b + 128, 32);
    h->data_blocks = get64(b + 160);
    return crypt_check_params(&h->kp) && h->data_blocks + CRYPT_DATA_START == raw_blocks;
}

static void encode(uint8_t *b, const struct hdr *h)
{
    memset(b, 0, PFS_BLOCK);
    memcpy(b, CRYPT_MAGIC, 8);
    put32(b + 8, HDR_VERSION);
    put32(b + 12, CIPHER_XTS256);
    put32(b + 16, KDF_ARGON2ID);
    put32(b + 20, h->kp.t_cost);
    put32(b + 24, h->kp.m_kib);
    put32(b + 28, h->kp.lanes);
    memcpy(b + 32, h->salt, CRYPT_SALT);
    memcpy(b + 64, h->wrapped, CRYPT_MK);
    memcpy(b + 128, h->check, 32);
    put64(b + 160, h->data_blocks);
    put32(b + 4092, crc32(b, 4092));
}

/* Reads the first intact header copy. */
static int read_hdr(struct pfs_blockdev *raw, struct hdr *h, bool *any_magic)
{
    uint8_t *b = kmalloc(PFS_BLOCK);
    if (!b)
        return CRYPT_E_NOMEM;
    int r = CRYPT_E_CORRUPT;
    if (any_magic)
        *any_magic = false;
    for (uint64_t i = 0; i < 2; i++) {
        if (raw->read(raw->ctx, i, b)) {
            r = CRYPT_E_IO;
            break;
        }
        if (!memcmp(b, CRYPT_MAGIC, 8) && any_magic)
            *any_magic = true;
        if (decode(b, raw->nblocks, h)) {
            r = CRYPT_OK;
            break;
        }
    }
    secure_zero(b, PFS_BLOCK);
    kfree(b);
    return r;
}

int crypt_probe(struct pfs_blockdev *raw)
{
    if (raw->nblocks < 2)
        return CRYPT_NONE;
    struct hdr h;
    bool magic = false;
    int r = read_hdr(raw, &h, &magic);
    if (r == CRYPT_E_IO)
        return r;
    return magic ? CRYPT_PRESENT : CRYPT_NONE;
}

int crypt_header_params(struct pfs_blockdev *raw, struct crypt_params *out)
{
    struct hdr h;
    int r = read_hdr(raw, &h, NULL);
    if (r == CRYPT_OK)
        *out = h.kp;
    return r;
}

static int derive(const char *pass, size_t pass_len, const struct hdr *h, const struct argon2_mem *mem,
                  uint8_t out[KDF_LEN])
{
    struct argon2_params ap = { h->kp.t_cost, h->kp.m_kib, h->kp.lanes, NULL, 0, NULL, 0 };
    /* argon2 needs at least one byte of password pointer; an empty
     * passphrase is allowed (and simply wrong for any real volume). */
    static const uint8_t empty[1] = { 0 };
    return argon2id(&ap, pass_len ? (const uint8_t *)pass : empty, pass_len, h->salt, CRYPT_SALT, mem, out, KDF_LEN) ==
                   ARGON2_OK
               ? CRYPT_OK
               : CRYPT_E_PARAM;
}

static void check_value(const uint8_t kdf[KDF_LEN], const uint8_t mk[CRYPT_MK], uint8_t out[32])
{
    struct blake2b s;
    blake2b_init(&s, 32, kdf + 64, 32);
    blake2b_update(&s, "AURCRYPT-check", 14);
    blake2b_update(&s, mk, CRYPT_MK);
    blake2b_final(&s, out);
}

int crypt_format(struct pfs_blockdev *raw, const char *pass, size_t pass_len, const struct crypt_params *p,
                 const uint8_t salt[CRYPT_SALT], const uint8_t mk[CRYPT_MK], const struct argon2_mem *mem)
{
    if (!crypt_check_params(p) || pass_len > CRYPT_PASS_MAX)
        return CRYPT_E_PARAM;
    if (raw->nblocks < CRYPT_DATA_START + PFS_MIN_BLOCKS)
        return CRYPT_E_SMALL;
    struct hdr h;
    memset(&h, 0, sizeof h);
    h.kp = *p;
    memcpy(h.salt, salt, CRYPT_SALT);
    h.data_blocks = raw->nblocks - CRYPT_DATA_START;
    uint8_t kdf[KDF_LEN];
    int r = derive(pass, pass_len, &h, mem, kdf);
    if (r)
        return r;
    for (int i = 0; i < CRYPT_MK; i++)
        h.wrapped[i] = mk[i] ^ kdf[i];
    check_value(kdf, mk, h.check);
    secure_zero(kdf, sizeof kdf);
    uint8_t *b = kmalloc(PFS_BLOCK);
    if (!b)
        return CRYPT_E_NOMEM;
    encode(b, &h);
    r = CRYPT_OK;
    /* Copy first, then the primary; a flush in between and after. */
    if (raw->write(raw->ctx, 1, b) || raw->flush(raw->ctx) || raw->write(raw->ctx, 0, b) || raw->flush(raw->ctx))
        r = CRYPT_E_IO;
    secure_zero(b, PFS_BLOCK);
    kfree(b);
    secure_zero(&h, sizeof h);
    return r;
}

static int v_read(void *ctx, uint64_t block, void *buf)
{
    struct crypt_volume *v = ctx;
    if (block >= v->dev.nblocks)
        return PFS_E_IO;
    uint64_t rb = block + CRYPT_DATA_START;
    if (v->raw->read(v->raw->ctx, rb, v->buf))
        return PFS_E_IO;
    xts_decrypt(&v->key, rb, v->buf, buf, PFS_BLOCK);
    v->reads++;
    return 0;
}

static int v_write(void *ctx, uint64_t block, const void *buf)
{
    struct crypt_volume *v = ctx;
    if (block >= v->dev.nblocks)
        return PFS_E_IO;
    uint64_t rb = block + CRYPT_DATA_START;
    xts_encrypt(&v->key, rb, buf, v->buf, PFS_BLOCK);
    v->writes++;
    return v->raw->write(v->raw->ctx, rb, v->buf) ? PFS_E_IO : 0;
}

static int v_flush(void *ctx)
{
    struct crypt_volume *v = ctx;
    return v->raw->flush(v->raw->ctx) ? PFS_E_IO : 0;
}

int crypt_open(struct crypt_volume *v, struct pfs_blockdev *raw, const char *pass, size_t pass_len,
               const struct argon2_mem *mem)
{
    memset(v, 0, sizeof *v);
    if (pass_len > CRYPT_PASS_MAX)
        return CRYPT_E_PASS;
    struct hdr h;
    int r = read_hdr(raw, &h, NULL);
    if (r)
        return r;
    uint8_t kdf[KDF_LEN], mk[CRYPT_MK], chk[32];
    r = derive(pass, pass_len, &h, mem, kdf);
    if (r)
        return r;
    for (int i = 0; i < CRYPT_MK; i++)
        mk[i] = h.wrapped[i] ^ kdf[i];
    check_value(kdf, mk, chk);
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++)
        diff |= (uint8_t)(chk[i] ^ h.check[i]);
    secure_zero(kdf, sizeof kdf);
    if (diff) {
        secure_zero(mk, sizeof mk);
        return CRYPT_E_PASS;
    }
    xts_setkey(&v->key, mk, CRYPT_MK);
    secure_zero(mk, sizeof mk);
    v->buf = kmalloc(PFS_BLOCK);
    if (!v->buf) {
        secure_zero(&v->key, sizeof v->key);
        return CRYPT_E_NOMEM;
    }
    v->raw = raw;
    v->dev = (struct pfs_blockdev){ v, h.data_blocks, v_read, v_write, v_flush };
    return CRYPT_OK;
}

void crypt_close(struct crypt_volume *v)
{
    if (v->buf) {
        secure_zero(v->buf, PFS_BLOCK);
        kfree(v->buf);
    }
    secure_zero(&v->key, sizeof v->key);
    v->buf = NULL;
}
