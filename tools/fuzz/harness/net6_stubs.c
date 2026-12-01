/* 1.5: host stubs for the fuzz_net6_rx target. They give the 1.5 network
 * stack (stack.c, ipv6.c, tcp.c and the portable modules) the kernel
 * services it calls as inert or deterministic stand-ins, so the real
 * receive path runs without a kernel. Nothing ever blocks: a wait returns
 * at once. Transmissions are counted and discarded. Randomness is a fixed
 * sequence, so a seed can complete a TCP handshake (ISN 0x12345678). */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>

struct task;
struct process;
struct pci_dev;
struct netdev;

static uint64_t t_ms;
uint64_t fuzz_tx_frames;

void fuzz_stubs_reset(void) { t_ms = 1000; fuzz_tx_frames = 0; }
void fuzz_clock_advance(uint64_t ms) { t_ms += ms; }

void sched_wake_all(const void *obj) { (void)obj; }
void sched_wake(struct task *t) { (void)t; }
bool sched_wait_on(const void *obj, uint64_t timeout_ms)
{
    (void)obj;
    t_ms += timeout_ms ? (timeout_ms < 1000 ? timeout_ms : 1000) : 1000;
    return false;
}
void sched_sleep_ms(uint64_t ms) { t_ms += ms; }
struct task *sched_current(void) { return NULL; }
struct task *task_create(const char *name, void (*entry)(void *), void *arg, struct process *proc)
{
    (void)name;
    (void)entry;
    (void)arg;
    (void)proc;
    return NULL;
}
uint64_t time_ms(void) { return t_ms; }
void file_poll_wake(void) {}
uint64_t file_random64(void) { return 0x1234567812345678ull; }
struct process *process_current(void) { return NULL; }
bool process_kill_pending(const struct process *p) { (void)p; return true; }
bool task_interrupted(struct task *t) { (void)t; return true; }
void klog(const char *fmt, ...) { (void)fmt; }
void test_event(const char *fmt, ...) { (void)fmt; }

/* the NIC: none, but a send succeeds so the stack exercises its paths */
bool vnet_init(uint8_t mac[6]) { (void)mac; return false; }
int vnet_send(const void *frame, size_t len) { (void)frame; (void)len; fuzz_tx_frames++; return 0; }
int vnet_poll(void (*cb)(const uint8_t *, size_t)) { (void)cb; return 0; }
bool e1000e_init(uint8_t mac[6], struct netdev *out) { (void)mac; (void)out; return false; }
void netlog_configure(void) {}
void netlog_poll(void) {}

/* merge 1.5 onto 0.9 (D-1.5-9): the stack's random source is the kernel
 * CSPRNG (netrand.c -> random_bytes); here a fixed pattern keeps runs
 * reproducible. file_poll_wake: socket readiness, nothing polls here. */
void random_bytes(void *out, size_t len)
{
    for (size_t i = 0; i < len; i++)
        ((uint8_t *)out)[i] = (uint8_t)(0x5A ^ i);
}

/* 1.8 tracepoints in the stack: tracing is never enabled in the harness. */
volatile uint32_t g_trace_mask;
void trace_emit(uint32_t type, uint64_t a, uint64_t b)
{
    (void)type;
    (void)a;
    (void)b;
}
