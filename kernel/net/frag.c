/* 1.5: IP fragment reassembly (see net/frag.h for the policy). */
#include "net/frag.h"
#include "lib.h"

void reasm_init(struct reasm_table *t)
{
    for (int i = 0; i < REASM_SLOTS; i++) {
        t->slot[i].used = false;
        t->slot[i].poisoned = false;
    }
    memset(&t->stats, 0, sizeof t->stats);
}

static bool key_eq(const struct reasm_key *a, const struct reasm_key *b)
{
    return a->v6 == b->v6 && a->proto == b->proto && a->id == b->id && netaddr_eq(&a->src, &b->src) &&
           netaddr_eq(&a->dst, &b->dst);
}

static bool unit_get(const struct reasm_slot *s, uint32_t u) { return (s->units[u >> 3] >> (u & 7)) & 1; }
static void unit_set(struct reasm_slot *s, uint32_t u) { s->units[u >> 3] |= (uint8_t)(1u << (u & 7)); }

static void slot_reset(struct reasm_slot *s, const struct reasm_key *k, uint64_t now)
{
    s->used = true;
    s->poisoned = false;
    s->key = *k;
    s->created = now;
    s->expires = now + (k->v6 ? REASM_TIMEOUT_V6_MS : REASM_TIMEOUT_V4_MS);
    s->total = 0;
    s->received = 0;
    s->highest = 0;
    s->have_first = false;
    s->first_proto = 0;
    memset(s->units, 0, sizeof s->units);
}

static void poison(struct reasm_table *t, struct reasm_slot *s)
{
    UNUSED(t);
    s->poisoned = true; /* keeps eating fragments of this datagram until it expires */
}

int reasm_input(struct reasm_table *t, const struct reasm_key *k, uint32_t off, bool more, uint8_t proto,
                const uint8_t *data, size_t len, uint32_t max_len, uint64_t now, const uint8_t **out,
                size_t *out_len, uint8_t *out_proto)
{
    t->stats.fragments++;
    if (max_len > REASM_BUF)
        max_len = REASM_BUF;
    struct reasm_slot *s = NULL;
    for (int i = 0; i < REASM_SLOTS; i++)
        if (t->slot[i].used && key_eq(&t->slot[i].key, k)) {
            s = &t->slot[i];
            break;
        }
    if (s && now >= s->expires) {
        t->stats.timeouts++;
        s->used = false;
        s = NULL;
    }
    if (s && s->poisoned) {
        t->stats.poisoned_drops++;
        return REASM_E_POISONED;
    }
    /* Checks that do not depend on earlier fragments. */
    if ((more && (len == 0 || (len & 7))) || (off & 7)) {
        t->stats.bad_align++;
        return REASM_E_ALIGN; /* only this fragment is dropped */
    }
    if ((uint64_t)off + len > max_len) {
        t->stats.too_big++;
        if (s)
            poison(t, s);
        return REASM_E_TOOBIG;
    }
    if (!s) {
        int victim = -1;
        for (int i = 0; i < REASM_SLOTS; i++)
            if (!t->slot[i].used) {
                victim = i;
                break;
            }
        if (victim < 0) {
            uint64_t oldest = UINT64_MAX;
            for (int i = 0; i < REASM_SLOTS; i++)
                if (t->slot[i].created < oldest) {
                    oldest = t->slot[i].created;
                    victim = i;
                }
            t->stats.evicted++;
        }
        s = &t->slot[victim];
        slot_reset(s, k, now);
    }
    uint32_t end = off + (uint32_t)len;
    if (!more) {
        if ((s->total && s->total != end) || s->highest > end) {
            t->stats.inconsistent++;
            poison(t, s);
            return REASM_E_INCONSISTENT;
        }
        s->total = end;
    } else if (s->total && end > s->total) {
        t->stats.inconsistent++;
        poison(t, s);
        return REASM_E_INCONSISTENT;
    }
    if (len) {
        uint32_t u0 = off / 8, u1 = (end + 7) / 8;
        uint32_t seen = 0;
        for (uint32_t u = u0; u < u1; u++)
            seen += unit_get(s, u);
        if (seen) {
            /* A retransmitted fragment repeats bytes already held exactly:
             * ignore it. Anything else that overlaps is an attack or a
             * broken sender (RFC 5722): drop the datagram. */
            if (seen == u1 - u0 && !memcmp(s->data + off, data, len)) {
                t->stats.duplicates++;
                return REASM_E_DUPLICATE;
            }
            t->stats.overlaps++;
            poison(t, s);
            return REASM_E_OVERLAP;
        }
        memcpy(s->data + off, data, len);
        for (uint32_t u = u0; u < u1; u++)
            unit_set(s, u);
        s->received += (uint32_t)len;
    }
    if (end > s->highest)
        s->highest = end;
    if (off == 0) {
        s->have_first = true;
        s->first_proto = proto;
    }
    if (s->total && s->received == s->total && s->have_first) {
        s->used = false; /* the buffer stays valid until the next call */
        t->stats.reassembled++;
        *out = s->data;
        *out_len = s->total;
        if (out_proto)
            *out_proto = k->v6 ? s->first_proto : k->proto;
        return REASM_DONE;
    }
    return REASM_PENDING;
}

int reasm_expire(struct reasm_table *t, uint64_t now)
{
    int n = 0;
    for (int i = 0; i < REASM_SLOTS; i++)
        if (t->slot[i].used && now >= t->slot[i].expires) {
            t->slot[i].used = false;
            if (!t->slot[i].poisoned)
                t->stats.timeouts++;
            n++;
        }
    return n;
}

int reasm_pending(const struct reasm_table *t)
{
    int n = 0;
    for (int i = 0; i < REASM_SLOTS; i++)
        n += t->slot[i].used && !t->slot[i].poisoned;
    return n;
}
