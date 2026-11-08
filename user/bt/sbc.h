/* SBC encoder (2.2, A2DP 1.3 specification, appendix B "Technical
 * Specification of SBC"). Our own implementation, portable C11, no
 * allocation, no floating point.
 *
 * Only what Aurora sends is implemented: 8 subbands, 4/8/12/16 blocks,
 * stereo or joint stereo (mono and dual channel are refused by
 * sbc_cfg_valid), loudness or SNR allocation, any sampling frequency code.
 * Every A2DP sink must accept 8 subbands and joint stereo (A2DP 1.3,
 * 4.3.2), so this covers every sink.
 *
 * The analysis filter is the specification's (the 80-tap prototype window
 * of table 12.23 and the cosine matrix), computed in fixed point:
 * window coefficients and cosines in Q30, products in 64 bits, subband
 * samples in Q8 (1/256 of an input LSB). The arithmetic is exactly
 * defined (integer adds, multiplies and arithmetic right shifts), so the
 * independent Python implementation in tools/sbc_ref.py produces the same
 * bytes; that is what makes the CI's bit-exact check possible (D-2.2-3). */
#ifndef AURORA_SBC_H
#define AURORA_SBC_H
#include <stddef.h>
#include <stdint.h>

enum { SBC_FREQ_16000 = 0, SBC_FREQ_32000 = 1, SBC_FREQ_44100 = 2, SBC_FREQ_48000 = 3 };
enum { SBC_MODE_MONO = 0, SBC_MODE_DUAL = 1, SBC_MODE_STEREO = 2, SBC_MODE_JOINT = 3 };
enum { SBC_ALLOC_LOUDNESS = 0, SBC_ALLOC_SNR = 1 };

#define SBC_SYNC 0x9C
#define SBC_MAX_FRAME 520 /* 8 subbands, 16 blocks, stereo, bitpool 250 is 513 bytes */

struct sbc_cfg {
    uint8_t freq;     /* SBC_FREQ_* */
    uint8_t blocks;   /* 4, 8, 12 or 16 */
    uint8_t mode;     /* SBC_MODE_* */
    uint8_t alloc;    /* SBC_ALLOC_* */
    uint8_t subbands; /* 8 */
    uint8_t bitpool;  /* 2..250 (and <= 16 * subbands per channel, see sbc_cfg_valid) */
};

struct sbc_enc {
    struct sbc_cfg cfg;
    int channels;
    int32_t x[2][80];      /* analysis history per channel, x[0] newest (the spec's X) */
    uint32_t frames;
    uint64_t joint_bands;  /* subbands coded as mid/side (statistics) */
};

/* 1 if the encoder supports cfg (and the bitpool is legal for it). */
int sbc_cfg_valid(const struct sbc_cfg *cfg);
/* Bytes of one frame with this configuration (A2DP 12.9), 0 if invalid. */
int sbc_frame_length(const struct sbc_cfg *cfg);
/* PCM frames (samples per channel) in one SBC frame. */
static inline int sbc_frame_samples(const struct sbc_cfg *cfg) { return cfg->blocks * cfg->subbands; }

void sbc_enc_init(struct sbc_enc *e, const struct sbc_cfg *cfg);
/* Encodes blocks*subbands interleaved stereo frames (L R L R ...) into one
 * SBC frame; returns its length or -1 (cap too small or invalid config). */
int sbc_encode(struct sbc_enc *e, const int16_t *pcm, uint8_t *out, size_t cap);

/* ---- shared with the tests and the parsers ---------------------------------------- */
/* CRC-8 of the specification (x^8+x^4+x^3+x^2+1, initial 0x0F) over `bits`
 * bits of data, most significant bit first. */
uint8_t sbc_crc8(const uint8_t *data, size_t bits);
/* The bit allocation of A2DP 12.6.3 (normative: a decoder computes the
 * same). sf[ch][sb] are scale factors, bits[ch][sb] the result. */
void sbc_bit_alloc(const struct sbc_cfg *cfg, const uint8_t sf[2][8], int bits[2][8]);
/* Parses a frame header (4 bytes) into cfg; returns the frame length or -1. */
int sbc_parse_header(const uint8_t *d, size_t n, struct sbc_cfg *cfg);

#endif
