#ifndef AURORA_CRYPT_H
#define AURORA_CRYPT_H
#include "types.h"
#include "fs/pfs.h"
#include "lib/aes.h"
#include "lib/argon2.h"

/* 1.7: optional encryption of the /home device (D-1.7-6, D-1.7-7).
 *
 * Raw device layout (4 KiB blocks):
 *   block 0, block 1   header and its copy (identical, CRC-protected)
 *   blocks 2..N-1      PFS, every block XTS-AES-256 encrypted with the
 *                      raw block number as the data-unit number
 * Header (little-endian):
 *    0 char[8] "AURCRYPT"   8 u32 version (1)   12 u32 cipher (1 = AES-256-XTS, 4096-byte units)
 *   16 u32 kdf (1 = Argon2id v1.3)   20 u32 t_cost   24 u32 m_kib   28 u32 lanes
 *   32 u8[32] salt
 *   64 u8[64] wrapped master key = master key XOR KDF[0..64)
 *  128 u8[32] check = BLAKE2b-256(key = KDF[64..96], "AURCRYPT-check" || master key)
 *  160 u64 data blocks (N - 2)
 * 4092 u32 CRC-32 of bytes 0..4091
 * KDF = Argon2id(passphrase, salt, t_cost, m_kib, lanes) with a 96-byte
 * tag. A wrong passphrase gives a different check value; nothing else in
 * the header depends on the passphrase, and the header holds no plaintext
 * of the volume. Portable (host-tested in tests/host/test_crypt.c). */

#define CRYPT_MAGIC "AURCRYPT"
#define CRYPT_SALT 32
#define CRYPT_MK 64
#define CRYPT_DATA_START 2u
#define CRYPT_PASS_MAX 128

enum {
    CRYPT_OK = 0,
    CRYPT_NONE = 1,      /* probe: no header on the device */
    CRYPT_PRESENT = 2,   /* probe: a header (maybe damaged) is present */
    CRYPT_E_IO = -1,
    CRYPT_E_CORRUPT = -2, /* neither header copy is intact, or unknown version/parameters */
    CRYPT_E_PASS = -3,    /* the passphrase does not match */
    CRYPT_E_NOMEM = -4,
    CRYPT_E_SMALL = -5,
    CRYPT_E_PARAM = -6,
};

struct crypt_params {
    uint32_t t_cost, m_kib, lanes;
};
/* Sane bounds for parameters read from a header (untrusted). */
bool crypt_check_params(const struct crypt_params *p);

struct crypt_volume {
    struct pfs_blockdev dev; /* the decrypted view (nblocks = raw - 2) */
    struct pfs_blockdev *raw;
    struct xts_key key;
    uint8_t *buf;            /* one block of ciphertext */
    uint64_t reads, writes;
};

int crypt_probe(struct pfs_blockdev *raw);
/* Reads the KDF parameters of an existing header (for sizing memory). */
int crypt_header_params(struct pfs_blockdev *raw, struct crypt_params *out);
/* Writes a new header for a fresh volume. salt and master key come from
 * the caller's random source. The data blocks are not touched (PFS formats
 * them through the encrypted view). */
int crypt_format(struct pfs_blockdev *raw, const char *pass, size_t pass_len, const struct crypt_params *p,
                 const uint8_t salt[CRYPT_SALT], const uint8_t mk[CRYPT_MK], const struct argon2_mem *mem);
int crypt_open(struct crypt_volume *v, struct pfs_blockdev *raw, const char *pass, size_t pass_len,
               const struct argon2_mem *mem);
void crypt_close(struct crypt_volume *v);
const char *crypt_strerror(int err);

/* Kernel only (fs/crypt_boot.c): true when `raw` is (or, with crypt=new,
 * becomes) an encrypted /home; attaching then waits for
 * crypt_boot_unlock(), which runs after USB is up and asks for the
 * passphrase. */
bool crypt_boot_pending(struct pfs_blockdev *raw, const char *name);
void crypt_boot_unlock(void);

/* 1.3 (core/sys_users.c) shares the Argon2 memory and the key-material
 * pool: page-backed Argon2 memory of m_kib KiB (NULL when there is not
 * enough; free with crypt_kdf_mem_free, which zeroes it), and random bytes
 * for salts. */
struct argon2_mem;
void *crypt_kdf_mem_alloc(uint32_t m_kib, struct argon2_mem *am);
void crypt_kdf_mem_free(void *handle);
void crypt_random(uint8_t *out, size_t n);

#endif
