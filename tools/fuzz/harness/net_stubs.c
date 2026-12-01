/* 0.9d: host stubs for the network fuzz harness. They give stack.c and
 * tcp.c the kernel services they call (scheduler, time, virtio-net, log)
 * as inert no-ops, so the parsers run without a kernel. The TCP state
 * machine's would-be transmissions are discarded. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

/* scheduler */
void sched_wake_all(const void *obj) { (void)obj; }
int sched_wake_n(const void *obj, int n) { (void)obj; return n; }
void sched_wake(void *t) { (void)t; }
int sched_wait_on(const void *obj, uint64_t timeout_ms)
{
    (void)obj;
    (void)timeout_ms;
    return 1; /* never actually block in the harness */
}
void *sched_current(void) { return (void *)1; }

/* time: a monotonic counter, advanced a little per call */
static uint64_t t_ms;
uint64_t time_ms(void) { return ++t_ms; }
uint64_t time_ticks(void) { return t_ms; }

/* virtio-net: no device */
int vnet_send(const void *frame, size_t len)
{
    (void)frame;
    (void)len;
    return 0;
}
int vnet_poll(void (*cb)(const uint8_t *, size_t))
{
    (void)cb;
    return 0;
}
int vnet_init(uint8_t mac[6])
{
    (void)mac;
    return 0;
}
int vnet_present(void) { return 0; }

/* log and test markers */
void klog(const char *fmt, ...) { (void)fmt; }
void test_event(const char *fmt, ...) { (void)fmt; }

/* process layer (sock_* reference it only on paths the fuzzer avoids) */
void *process_current(void) { return 0; }

/* interrupt save/restore (inline in the kernel; provided here for linkage) */
uint64_t irq_save(void) { return 0; }
void irq_restore(uint64_t f) { (void)f; }

/* task_interrupted: blocking loops exit immediately */
int task_interrupted(void *t) { (void)t; return 1; }
int process_kill_pending(const void *p) { (void)p; return 1; }
void sched_sleep_ms(uint64_t ms) { (void)ms; }
void *task_create(const char *name, void (*entry)(void *), void *arg, void *proc)
{
    (void)name;
    (void)entry;
    (void)arg;
    (void)proc;
    return (void *)1;
}

/* 0.8 additions to the stack (merge 0.8+0.9): the e1000e driver and the UDP
 * log streamer. No NIC in the harness; netlog is never configured. */
struct netdev;
int e1000e_init(uint8_t mac[6], struct netdev *out)
{
    (void)mac;
    (void)out;
    return 0;
}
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
void file_poll_wake(void) {}

/* 1.8 tracepoints in the stack: tracing is never enabled in the harness. */
volatile uint32_t g_trace_mask;
void trace_emit(uint32_t type, uint64_t a, uint64_t b)
{
    (void)type;
    (void)a;
    (void)b;
}
