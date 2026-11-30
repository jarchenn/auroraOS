/* 2.4: user-process crash records, /dev/crashlog (D-2.4-10).
 *
 * When a process dies of a core signal (SIGSEGV, SIGILL, SIGFPE, SIGBUS,
 * SIGTRAP, SIGABRT, SIGSYS) the kernel keeps, in its own context and
 * before the process is torn down: pid, uid, name, signal, the fault
 * description, the program's load bias, the registers that locate the
 * crash and up to CRASH_FRAMES return addresses from the frame-pointer
 * chain (every user program is built with frame pointers). 1.8's crash
 * dumps cover the kernel; this covers user space. Each open of
 * /dev/crashlog reads the records after it opened, one text line each,
 *
 *   <seq> pid=N uid=N sig=N name=NAME bias=HEX rip=HEX rsp=HEX
 *         frames=HEX,HEX,... reason=TEXT
 *
 * (one line), blocking or with poll(); a non-root reader sees only its
 * own uid's records (addresses are the process's own ASLR layout). The
 * crash reporter (user/gui/apps/crashreport) symbolizes them. */
#include "core/crashlog.h"
#include "core/sched.h"
#include "core/devnode.h"
#include "core/file.h"
#include "core/process.h"
#include "core/spinlock.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "abi/aurora_abi.h"
#include "lib.h"

#define RECS 8
#define CRASH_FRAMES 24
#define MAX_READERS 4

struct crashrec {
    uint64_t seq;
    int pid, sig;
    uint32_t uid;
    char name[32], reason[96];
    uint64_t bias, rip, rsp, frames[CRASH_FRAMES];
    int nframes;
};

static struct crashrec recs[RECS];
static uint64_t rec_seq;
static DEFINE_SPINLOCK(rec_lock, "crashlog");

struct reader {
    bool used;
    uint64_t next;
};
static struct reader readers[MAX_READERS];

bool crashlog_signal(int sig)
{
    return sig == AURORA_SIGSEGV || sig == AURORA_SIGILL || sig == AURORA_SIGFPE || sig == AURORA_SIGBUS ||
           sig == AURORA_SIGTRAP || sig == AURORA_SIGABRT || sig == AURORA_SIGSYS;
}

void crashlog_record(struct process *p, const struct interrupt_frame *f, int sig)
{
    static struct crashrec r; /* under the BKL (signal delivery) */
    memset(&r, 0, sizeof r);
    r.pid = p->pid;
    r.sig = sig;
    r.uid = p->uid;
    str_copy(r.name, p->name, sizeof r.name);
    str_copy(r.reason, p->fault[0] && p->fault_sig == sig ? p->fault : "killed by a signal", sizeof r.reason);
    r.bias = p->load_bias;
    r.rip = f->rip;
    r.rsp = f->rsp;
    /* The frame-pointer chain: [rbp] = caller's rbp, [rbp+8] = return
     * address. Read through copy_from_user (an unmapped or hostile chain
     * just ends the walk); frames must move up the stack. */
    uint64_t fp = f->rbp;
    for (int i = 0; i < CRASH_FRAMES && fp && !(fp & 7); i++) {
        uint64_t pair[2];
        if (copy_from_user(p, pair, fp, sizeof pair) || !pair[1])
            break;
        r.frames[r.nframes++] = pair[1];
        if (pair[0] <= fp)
            break;
        fp = pair[0];
    }
    uint64_t fl = spin_lock_irqsave(&rec_lock);
    r.seq = ++rec_seq;
    recs[r.seq % RECS] = r;
    spin_unlock_irqrestore(&rec_lock, fl);
    TEST_EVENT("CRASHLOG seq=%llu pid=%d name=%s sig=%d frames=%d", (unsigned long long)r.seq, r.pid, r.name, sig,
               r.nframes);
    sched_wake_all(&rec_seq);
    file_poll_wake();
}

static int cl_open(void *ctx, struct file *f)
{
    UNUSED(ctx);
    uint64_t fl = spin_lock_irqsave(&rec_lock);
    for (int i = 0; i < MAX_READERS; i++)
        if (!readers[i].used) {
            readers[i].used = true;
            readers[i].next = rec_seq + 1;
            f->dev8_priv = &readers[i];
            spin_unlock_irqrestore(&rec_lock, fl);
            return 0;
        }
    spin_unlock_irqrestore(&rec_lock, fl);
    return AE_BUSY;
}

static void cl_close(void *ctx, struct file *f)
{
    UNUSED(ctx);
    struct reader *r = f->dev8_priv;
    if (r) {
        uint64_t fl = spin_lock_irqsave(&rec_lock);
        r->used = false;
        spin_unlock_irqrestore(&rec_lock, fl);
    }
}

static size_t format(const struct crashrec *c, char *out, size_t cap)
{
    size_t n = (size_t)k_snprintf(out, cap, "%llu pid=%d uid=%u sig=%d name=%s bias=%llx rip=%llx rsp=%llx frames=",
                                  (unsigned long long)c->seq, c->pid, c->uid, c->sig, c->name,
                                  (unsigned long long)c->bias, (unsigned long long)c->rip,
                                  (unsigned long long)c->rsp);
    for (int i = 0; i < c->nframes && n < cap; i++)
        n += (size_t)k_snprintf(out + n, cap - n, "%s%llx", i ? "," : "", (unsigned long long)c->frames[i]);
    if (n < cap)
        n += (size_t)k_snprintf(out + n, cap - n, " reason=%s\n", c->reason);
    return n < cap ? n : 0;
}

/* The next record this reader may see, as a line; 0 if none (yet). */
static size_t take(struct reader *rd, const struct process *p, char *buf, size_t len)
{
    for (;;) {
        static struct crashrec c;
        uint64_t fl = spin_lock_irqsave(&rec_lock);
        if (rd->next > rec_seq) {
            spin_unlock_irqrestore(&rec_lock, fl);
            return 0;
        }
        if (rec_seq >= RECS && rd->next <= rec_seq - RECS)
            rd->next = rec_seq - RECS + 1; /* older ones were overwritten */
        c = recs[rd->next % RECS];
        rd->next++;
        spin_unlock_irqrestore(&rec_lock, fl);
        if (p && p->uid != 0 && p->uid != c.uid)
            continue;
        return format(&c, buf, len);
    }
}

static long cl_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(pos);
    struct reader *rd = f->dev8_priv;
    const struct process *p = sched_current()->proc;
    if (len < 1024)
        return AE_INVAL; /* room for a whole record */
    for (;;) {
        uint64_t fl = irq_save();
        sched_set_wait(&rec_seq);
        size_t n = take(rd, p, buf, len);
        if (n) {
            sched_set_wait(NULL);
            irq_restore(fl);
            return (long)n;
        }
        if (file_nonblock(f)) {
            sched_set_wait(NULL);
            irq_restore(fl);
            return AE_AGAIN;
        }
        sched_block(0);
        irq_restore(fl);
        if (task_interrupted(sched_current()))
            return AE_INTR;
    }
}

static int cl_poll(void *ctx, struct file *f, int events)
{
    UNUSED(ctx);
    struct reader *rd = f->dev8_priv;
    uint64_t fl = spin_lock_irqsave(&rec_lock);
    bool ready = rd && rd->next <= rec_seq;
    spin_unlock_irqrestore(&rec_lock, fl);
    return ready ? (events & AURORA_POLLIN) : 0;
}

static const struct dev8_ops cl_ops = { .open = cl_open, .close = cl_close, .read = cl_read, .poll = cl_poll };

void crashlog_init(void) { dev8_register("/dev/crashlog", &cl_ops, NULL, DEV8_STREAM); }
