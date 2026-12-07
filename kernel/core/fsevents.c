/* 2.4: file-change notifications, /dev/fsevents (D-2.4-4).
 *
 * The VFS reports every change (fs/vfs.c vfs_set_notify) and this module
 * keeps the last EV_MAX as lines of text,
 *
 *     <seq> TAB <op> TAB <path> [TAB <path2>] LF
 *
 * with op one of create, mkdir, write, remove, rename (path2 = the new
 * name) and rescan (a mount appeared or went away: rescan below path).
 * Repeated writes to the same file are one event until something else
 * happens. Each open of /dev/fsevents reads the events after it opened;
 * a reader that falls more than EV_MAX behind gets "<seq> TAB dropped TAB
 * <count>" and should rescan. Reads block (unless O_NONBLOCK) and poll()
 * works. A reader only sees an event whose directory it may list: read
 * and search permission on the parent directory and search permission on
 * every ancestor (root sees everything). */
#include "core/fsevents.h"
#include "core/sched.h"
#include "core/devnode.h"
#include "core/file.h"
#include "core/process.h"
#include "core/spinlock.h"
#include "core/users.h"
#include "arch/x86_64/io.h"
#include "fs/vfs.h"
#include "abi/aurora_abi.h"
#include "lib.h"

#define EV_MAX 128
#define MAX_READERS 8

static const char *const op_names[] = { "", "create", "mkdir", "write", "remove", "rename", "rescan" };

struct fsev {
    uint64_t seq;
    uint8_t op;
    char a[VFS_PATH_MAX + 1], b[VFS_PATH_MAX + 1];
};
static struct fsev evs[EV_MAX];
static uint64_t ev_seq;
static DEFINE_SPINLOCK(ev_lock, "fsevents");

struct reader {
    bool used;
    uint64_t next;
};
static struct reader readers[MAX_READERS];

static void note(int op, const char *a, const char *b)
{
    if (op <= 0 || op >= (int)ARRAY_LEN(op_names))
        return;
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    bool active = false;
    for (int i = 0; i < MAX_READERS; i++)
        active |= readers[i].used;
    /* nobody listens: nothing to keep; a run of writes to one file is one event */
    if (!active || (op == VFS_EV_WRITE && ev_seq && evs[ev_seq % EV_MAX].op == VFS_EV_WRITE &&
                    !strcmp(evs[ev_seq % EV_MAX].a, a))) {
        spin_unlock_irqrestore(&ev_lock, fl);
        return;
    }
    uint64_t s = ++ev_seq;
    evs[s % EV_MAX].seq = s;
    evs[s % EV_MAX].op = (uint8_t)op;
    str_copy(evs[s % EV_MAX].a, a, sizeof evs[0].a);
    str_copy(evs[s % EV_MAX].b, b, sizeof evs[0].b);
    spin_unlock_irqrestore(&ev_lock, fl);
    sched_wake_all(&ev_seq);
    file_poll_wake();
}

/* May p list the directory holding `path`? */
static bool visible(const struct process *p, const char *path)
{
    if (!p || p->uid == 0)
        return true;
    char parent[VFS_PATH_MAX + 1], name[VFS_NAME_MAX + 1];
    struct vfs_stat st;
    if (!strcmp(path, "/"))
        return true;
    if (vfs_split(path, parent, sizeof parent, name, sizeof name) || users_walk(p, parent) ||
        vfs_stat(parent, &st) || st.type != VFS_DIR)
        return false;
    unsigned bits = st.uid == p->uid ? (st.mode >> 6) & 7 : st.gid == p->gid ? (st.mode >> 3) & 7 : st.mode & 7;
    return (bits & 5) == 5;
}

static int ev_open(void *ctx, struct file *f)
{
    UNUSED(ctx);
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    for (int i = 0; i < MAX_READERS; i++)
        if (!readers[i].used) {
            readers[i].used = true;
            readers[i].next = ev_seq + 1;
            f->dev8_priv = &readers[i];
            spin_unlock_irqrestore(&ev_lock, fl);
            return 0;
        }
    spin_unlock_irqrestore(&ev_lock, fl);
    return AE_BUSY;
}

static void ev_close(void *ctx, struct file *f)
{
    UNUSED(ctx);
    struct reader *r = f->dev8_priv;
    if (r) {
        uint64_t fl = spin_lock_irqsave(&ev_lock);
        r->used = false;
        spin_unlock_irqrestore(&ev_lock, fl);
    }
}

static size_t line(char *buf, size_t cap, uint64_t seq, const char *op, const char *a, const char *b)
{
    int k = b[0] ? k_snprintf(buf, cap, "%llu\t%s\t%s\t%s\n", (unsigned long long)seq, op, a, b)
                 : k_snprintf(buf, cap, "%llu\t%s\t%s\n", (unsigned long long)seq, op, a);
    return k > 0 && (size_t)k < cap ? (size_t)k : 0;
}

/* Whole lines of pending events the reader may see; 0 if none (yet).
 * Each event is copied out under the lock and checked outside it (the
 * permission check stats directories). */
static size_t take(struct reader *r, const struct process *p, char *buf, size_t len)
{
    static char tmp[2 * VFS_PATH_MAX + 40]; /* under the BKL, like every read */
    static struct fsev e;
    size_t n = 0;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&ev_lock);
        if (r->next > ev_seq) {
            spin_unlock_irqrestore(&ev_lock, fl);
            return n;
        }
        if (ev_seq >= EV_MAX && r->next <= ev_seq - EV_MAX) {
            char cnt[24];
            k_snprintf(cnt, sizeof cnt, "%llu", (unsigned long long)(ev_seq - EV_MAX + 1 - r->next));
            size_t l = line(tmp, sizeof tmp, ev_seq - EV_MAX, "dropped", cnt, "");
            if (n + l > len) {
                spin_unlock_irqrestore(&ev_lock, fl);
                return n;
            }
            memcpy(buf + n, tmp, l);
            n += l;
            r->next = ev_seq - EV_MAX + 1;
        }
        e = evs[r->next % EV_MAX];
        spin_unlock_irqrestore(&ev_lock, fl);
        bool va = visible(p, e.a), vb = e.b[0] && visible(p, e.b);
        size_t l = 0;
        if (e.op == VFS_EV_RENAME && va && vb)
            l = line(tmp, sizeof tmp, e.seq, "rename", e.a, e.b);
        else if (e.op == VFS_EV_RENAME && vb)
            l = line(tmp, sizeof tmp, e.seq, "create", e.b, "");
        else if (e.op == VFS_EV_RENAME && va)
            l = line(tmp, sizeof tmp, e.seq, "remove", e.a, "");
        else if (e.op != VFS_EV_RENAME && va)
            l = line(tmp, sizeof tmp, e.seq, op_names[e.op], e.a, "");
        if (n + l > len)
            return n;
        memcpy(buf + n, tmp, l);
        n += l;
        fl = spin_lock_irqsave(&ev_lock);
        if (r->next == e.seq) /* not overtaken by a drop meanwhile */
            r->next++;
        spin_unlock_irqrestore(&ev_lock, fl);
    }
}

static long ev_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(pos);
    struct reader *r = f->dev8_priv;
    const struct process *p = sched_current()->proc;
    if (len < 2 * VFS_PATH_MAX + 40)
        return AE_INVAL; /* room for one whole line at least */
    for (;;) {
        uint64_t fl = irq_save();
        sched_set_wait(&ev_seq);
        uint64_t before = r->next;
        size_t n = take(r, p, buf, len);
        if (n) {
            sched_set_wait(NULL);
            irq_restore(fl);
            return (long)n;
        }
        if (r->next != before) { /* only events this reader may not see: look again */
            sched_set_wait(NULL);
            irq_restore(fl);
            continue;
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

static int ev_poll(void *ctx, struct file *f, int events)
{
    UNUSED(ctx);
    struct reader *r = f->dev8_priv;
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    bool ready = r && r->next <= ev_seq;
    spin_unlock_irqrestore(&ev_lock, fl);
    return ready ? (events & AURORA_POLLIN) : 0;
}

static const struct dev8_ops ev_ops = { .open = ev_open, .close = ev_close, .read = ev_read, .poll = ev_poll };

void fsevents_init(void)
{
    vfs_set_notify(note);
    dev8_register("/dev/fsevents", &ev_ops, NULL, DEV8_STREAM);
}
