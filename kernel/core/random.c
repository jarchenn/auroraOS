/* 0.9f: kernel CSPRNG (see core/random.h). */
#include "core/random.h"
#include "core/spinlock.h"
#include "core/sched.h"
#include "core/process.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "lib/crypto.h"
#include "abi/aurora_abi.h"
#include "lib.h"

#define SEED_BITS 256u
#define IRQ_FOLD 64u /* interrupts per credited bit */

static DEFINE_SPINLOCK(pool_lock, "random_pool");
static DEFINE_SPINLOCK(crng_lock, "random_crng");

static struct blake2s pool;
static unsigned pool_bits;        /* estimated entropy in the pool */
static volatile bool seeded;
static bool hw_distrusted;        /* tests: only interrupt timing counts */
static uint32_t sources;          /* RANDOM_SRC_* that contributed */
static uint64_t seeded_ms, reseeds, total_credit, blocked_calls;
static int seed_wq;

static uint32_t key[8];
static uint64_t generation;

struct fast_pool {
    uint64_t w[4];
    uint32_t count;
};
static struct fast_pool fast[MAX_CPUS];

static void reseed_locked(void)
{
    /* pool_lock held. The pool is finalized into the key and restarted
     * with the digest, so it keeps everything it has seen. */
    uint8_t d[32];
    struct blake2s copy = pool;
    blake2s_final(&copy, d);
    blake2s_init(&pool);
    blake2s_update(&pool, d, sizeof d);
    uint64_t f = spin_lock_irqsave(&crng_lock);
    for (int i = 0; i < 8; i++) {
        uint32_t w;
        memcpy(&w, d + 4 * i, 4);
        key[i] ^= w;
    }
    spin_unlock_irqrestore(&crng_lock, f);
    memset(d, 0, sizeof d);
    reseeds++;
}

/* pool_lock held */
static void credit_locked(const void *data, size_t len, unsigned bits, uint32_t src)
{
    blake2s_update(&pool, data, len);
    if (bits) {
        sources |= src;
        total_credit += bits;
        pool_bits = MIN(pool_bits + bits, 4096u);
    }
    if (pool_bits >= SEED_BITS) {
        reseed_locked();
        pool_bits = 0;
        if (!seeded) {
            seeded_ms = time_ms();
            __atomic_store_n(&seeded, true, __ATOMIC_RELEASE);
        }
    }
}

void random_add_device(const void *data, size_t len, unsigned credit_bits, unsigned source_bit)
{
    if (hw_distrusted)
        credit_bits = 0;
    uint64_t f = spin_lock_irqsave(&pool_lock);
    bool was = seeded;
    credit_locked(data, len, credit_bits, source_bit);
    bool now = seeded;
    spin_unlock_irqrestore(&pool_lock, f);
    if (!was && now)
        klog("random: seeded at %llu ms (sources 0x%x)", (unsigned long long)seeded_ms, sources);
}

void random_add_interrupt(uint64_t v)
{
    struct cpu *c = this_cpu();
    struct fast_pool *fp = &fast[c->index];
    uint64_t t = rdtsc();
    /* Cheap mixing (a few rotates and multiplies); the pool hash does the
     * real work when the fast pool is folded in. */
    fp->w[fp->count & 3] ^= (t * 0x9E3779B97F4A7C15ull) ^ v;
    fp->w[(fp->count + 1) & 3] = (fp->w[(fp->count + 1) & 3] << 13 | fp->w[(fp->count + 1) & 3] >> 51) + t;
    if (++fp->count < IRQ_FOLD)
        return;
    if (!spin_trylock(&pool_lock))
        return; /* busy: keep accumulating, try at the next interrupt */
    bool was = seeded;
    credit_locked(fp->w, sizeof fp->w, 1, RANDOM_SRC_IRQ);
    fp->count = 0;
    spin_unlock(&pool_lock);
    if (!was && seeded)
        sched_wake_all(&seed_wq);
}

static bool rdseed64(uint64_t *v)
{
    for (int i = 0; i < 64; i++) {
        uint8_t ok;
        __asm__ volatile("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok)
            return true;
        cpu_pause();
    }
    return false;
}

static bool rdrand64(uint64_t *v)
{
    for (int i = 0; i < 16; i++) {
        uint8_t ok;
        __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok)
            return true;
    }
    return false;
}

/* Timing jitter of a memory-touching loop. Credits 1 bit per 64 samples,
 * and nothing unless the deltas vary. */
static unsigned jitter(struct blake2s *into)
{
    static uint8_t scratch[4096];
    uint64_t prev = rdtsc(), first = 0, varied = 0;
    for (unsigned i = 0; i < 2048; i++) {
        for (unsigned k = 0; k < 64; k++)
            scratch[(i * 67 + k * 131) & 4095] += (uint8_t)k;
        uint64_t now = rdtsc();
        uint64_t d = now - prev;
        prev = now;
        if (i == 0)
            first = d;
        else if (d != first)
            varied++;
        blake2s_update(into, &d, sizeof d);
    }
    return varied > 512 ? 2048 / 64 : 0;
}

void random_init(void)
{
    uint64_t f = spin_lock_irqsave(&pool_lock);
    blake2s_init(&pool);
    uint64_t stamp[2] = { rdtsc(), time_ms() };
    blake2s_update(&pool, stamp, sizeof stamp);
    spin_unlock_irqrestore(&pool_lock, f);

    unsigned got = 0;
    uint64_t w[8];
    if (g_cpu.rdseed) {
        int n = 0;
        for (int i = 0; i < 8; i++)
            n += rdseed64(&w[i]);
        if (n == 8) {
            random_add_device(w, sizeof w, SEED_BITS, RANDOM_SRC_RDSEED);
            got |= RANDOM_SRC_RDSEED;
        }
    }
    if (g_cpu.rdrand) {
        int n = 0;
        for (int i = 0; i < 8; i++)
            n += rdrand64(&w[i]);
        /* RDRAND is a DRBG output: credited only when RDSEED is absent. */
        if (n == 8)
            random_add_device(w, sizeof w, (got & RANDOM_SRC_RDSEED) ? 0 : SEED_BITS, RANDOM_SRC_RDRAND);
    }
    struct blake2s j;
    blake2s_init(&j);
    unsigned jb = jitter(&j);
    uint8_t jd[32];
    blake2s_final(&j, jd);
    random_add_device(jd, sizeof jd, jb, RANDOM_SRC_JITTER);
    memset(w, 0, sizeof w);
    klog("random: rdseed=%d rdrand=%d jitter=%u bits, %s", g_cpu.rdseed, g_cpu.rdrand, jb,
         seeded ? "seeded" : "not yet seeded (waiting for interrupts / virtio-rng)");
}

void random_bytes(void *out, size_t len)
{
    uint8_t *o = out;
    while (len) {
        uint8_t blk[64];
        uint64_t f = spin_lock_irqsave(&crng_lock);
        uint32_t nonce[3] = { (uint32_t)generation, (uint32_t)(generation >> 32), 0x41555241u };
        generation++;
        chacha20_block(key, 0, nonce, blk);
        memcpy(key, blk, 32); /* fast key erasure */
        size_t n = MIN(len, (size_t)32);
        memcpy(o, blk + 32, n);
        o += n;
        len -= n;
        /* Larger requests: further blocks under the new key, then erase it
         * again on the next round. */
        for (uint32_t ctr = 1; len && ctr < 64; ctr++) {
            chacha20_block(key, ctr, nonce, blk);
            n = MIN(len, (size_t)64);
            memcpy(o, blk, n);
            o += n;
            len -= n;
        }
        chacha20_block(key, 64, nonce, blk);
        memcpy(key, blk, 32);
        spin_unlock_irqrestore(&crng_lock, f);
        memset(blk, 0, sizeof blk);
    }
}

uint64_t random_u64(void)
{
    uint64_t v;
    random_bytes(&v, sizeof v);
    return v;
}

uint64_t random_below(uint64_t n)
{
    if (n <= 1)
        return 0;
    uint64_t lim = -n % n; /* reject the low (2^64 mod n) values: no bias */
    for (;;) {
        uint64_t v = random_u64();
        if (v >= lim)
            return v % n;
    }
}

bool random_seeded(void) { return __atomic_load_n(&seeded, __ATOMIC_ACQUIRE); }

int random_wait_seeded(bool nonblock)
{
    if (random_seeded())
        return 0;
    if (nonblock)
        return AE_AGAIN;
    blocked_calls++;
    while (!random_seeded()) {
        if (task_interrupted(sched_current()))
            return AE_INTR;
        uint64_t f = irq_save();
        if (!random_seeded())
            sched_wait_on(&seed_wq, 50);
        irq_restore(f);
    }
    return 0;
}

void random_status(struct aurora_harden_status *s)
{
    s->random_seeded = random_seeded();
    s->random_sources = sources;
    s->random_seeded_ms = seeded_ms;
    s->random_entropy_bits = total_credit;
    s->random_reseeds = reseeds;
    s->getrandom_blocked = blocked_calls;
}

void random_test_unseed(void)
{
    uint64_t f = spin_lock_irqsave(&pool_lock);
    hw_distrusted = true;
    __atomic_store_n(&seeded, false, __ATOMIC_RELEASE);
    pool_bits = 0;
    sources = 0;
    seeded_ms = 0;
    blocked_calls = 0;
    spin_unlock_irqrestore(&pool_lock, f);
    klog("random: test: seed forgotten; only interrupt timing is credited now");
}
