/* Portable DMAR table parser (see drivers/dmar.h). */
#include "drivers/dmar.h"
#include "lib.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

const char *dmar_strerror(int err)
{
    switch (err) {
    case DMAR_OK: return "ok";
    case DMAR_E_SHORT: return "table too short";
    case DMAR_E_SIG: return "bad signature";
    case DMAR_E_LENGTH: return "bad length";
    case DMAR_E_CHECKSUM: return "bad checksum";
    case DMAR_E_NOUNIT: return "no usable remapping unit";
    default: return "unknown error";
    }
}

/* Device scopes from [p, end): each is type, length, 2 reserved, enum id,
 * start bus, then (device, function) pairs. Returns the number stored. */
static int parse_scopes(const uint8_t *p, const uint8_t *end, struct dmar_scope *out, int max, uint32_t *skipped)
{
    int n = 0;
    while (end - p >= 2) {
        uint8_t type = p[0], len = p[1];
        if (len < 6 || len > end - p || (len - 6) % 2) {
            (*skipped)++;
            return n; /* a broken length makes the rest unparseable */
        }
        int hops = (len - 6) / 2;
        if (type < DMAR_SCOPE_ENDPOINT || type > DMAR_SCOPE_ACPI || hops < 1 || hops > DMAR_MAX_PATH ||
            n >= max) {
            (*skipped)++;
        } else {
            struct dmar_scope *s = &out[n++];
            memset(s, 0, sizeof *s);
            s->type = type;
            s->enum_id = p[4];
            s->bus = p[5];
            s->npath = (uint8_t)hops;
            bool ok = true;
            for (int i = 0; i < hops; i++) {
                s->path[i][0] = p[6 + 2 * i];
                s->path[i][1] = p[7 + 2 * i];
                if (s->path[i][0] > 31 || s->path[i][1] > 7)
                    ok = false;
            }
            if (!ok) {
                n--;
                (*skipped)++;
            }
        }
        p += len;
    }
    if (p != end)
        (*skipped)++;
    return n;
}

int dmar_parse(const uint8_t *t, uint32_t len, struct dmar_info *o)
{
    memset(o, 0, sizeof *o);
    if (!t || len < 48)
        return DMAR_E_SHORT;
    if (memcmp(t, "DMAR", 4))
        return DMAR_E_SIG;
    uint32_t tlen = rd32(t + 4);
    if (tlen < 48 || tlen > len)
        return DMAR_E_LENGTH;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < tlen; i++)
        sum = (uint8_t)(sum + t[i]);
    if (sum)
        return DMAR_E_CHECKSUM;
    o->haw = (uint8_t)(t[36] + 1);
    o->flags = t[37];
    const uint8_t *end = t + tlen;
    const uint8_t *p = t + 48;
    while (end - p >= 4) {
        uint16_t type = rd16(p), slen = rd16(p + 2);
        if (slen < 4 || slen > end - p) {
            o->skipped++;
            break;
        }
        const uint8_t *send = p + slen;
        switch (type) {
        case 0: { /* DRHD */
            if (slen < 16 || o->nunits >= DMAR_MAX_UNITS) {
                o->skipped++;
                break;
            }
            uint16_t seg = rd16(p + 6);
            uint64_t base = rd64(p + 8);
            if (seg != 0 || !base || (base & 0xFFF) || base >= (1ull << 52)) {
                o->skipped++;
                break;
            }
            struct dmar_unit *u = &o->units[o->nunits++];
            u->base = base;
            u->segment = seg;
            u->include_all = p[4] & 1;
            unsigned sz = p[5] & 0x0F; /* 2^N pages (DMAR revision 3); 0 in older tables */
            u->reg_pages = sz > 4 ? 16 : 1u << sz;
            u->nscopes = parse_scopes(p + 16, send, u->scopes, DMAR_MAX_SCOPES, &o->skipped);
            break;
        }
        case 1: { /* RMRR */
            if (slen < 24 || o->nrmrr >= DMAR_MAX_RMRR) {
                o->skipped++;
                break;
            }
            uint16_t seg = rd16(p + 6);
            uint64_t base = rd64(p + 8), limit = rd64(p + 16);
            if (seg != 0 || (base & 0xFFF) || ((limit + 1) & 0xFFF) || limit < base || limit >= (1ull << 52)) {
                o->skipped++;
                break;
            }
            struct dmar_rmrr *r = &o->rmrr[o->nrmrr++];
            r->segment = seg;
            r->base = base;
            r->limit = limit;
            r->nscopes = parse_scopes(p + 24, send, r->scopes, DMAR_MAX_SCOPES, &o->skipped);
            if (!r->nscopes) {
                o->nrmrr--; /* reserved memory for nobody */
                o->skipped++;
            }
            break;
        }
        case 2: /* ATSR: ATS-capable root ports (device-TLBs are not used) */
            o->has_atsr = true;
            break;
        default: /* RHSA, ANDD, SATC, SIDP and future types */
            o->skipped++;
            break;
        }
        p = send;
    }
    if (p != end)
        o->skipped++;
    return o->nunits ? DMAR_OK : DMAR_E_NOUNIT;
}
