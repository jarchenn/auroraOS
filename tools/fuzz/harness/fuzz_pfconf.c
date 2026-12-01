/* 1.5: fuzz the pf.conf parser and the rule engine (kernel/net/pf.c).
 * The input up to the first NUL byte is a rule set; the bytes after it
 * become packets (16 bytes each) tested against it. Every rule the parser
 * accepts must pass the kernel's validation, and formatting a rule and
 * parsing the text again must give the same rule. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net/pf.h"

static struct pf P;
static struct aurora_pf_rule R[PF_MAX_RULES], R2[PF_MAX_RULES];

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static char text[8192];
    size_t n = 0;
    while (n < size && n < sizeof text - 1 && data[n])
        n++;
    memcpy(text, data, n);
    text[n] = 0;
    bool def;
    int line;
    char err[128];
    int count = pf_parse(text, R, PF_MAX_RULES, &def, &line, err, sizeof err);
    if (count < 0)
        return 0;
    pf_init(&P);
    if (pf_load(&P, R, count, def) != 0)
        __builtin_trap(); /* the parser produced a rule the kernel would refuse */
    for (int i = 0; i < count; i++) {
        char buf[300];
        pf_format_rule(&R[i], buf, sizeof buf);
        bool d2;
        if (pf_parse(buf, R2, 1, &d2, &line, err, sizeof err) != 1 || memcmp(&R[i], &R2[0], sizeof R[i]) != 0)
            __builtin_trap();
    }
    P.enabled = true;
    const uint8_t *p = data + n + (n < size);
    size_t left = size - n - (n < size);
    uint64_t now = 0;
    for (; left >= 16; p += 16, left -= 16) {
        struct pf_pkt k;
        memset(&k, 0, sizeof k);
        k.dir = (p[0] & 1) ? PF_DIR_IN : PF_DIR_OUT;
        k.af = (p[0] & 2) ? 6 : 4;
        static const uint8_t protos[4] = { 6, 17, 1, 58 };
        k.proto = protos[(p[0] >> 2) & 3];
        if (k.af == 4) {
            k.src = netaddr_from_v4((uint32_t)p[1] | (uint32_t)p[2] << 8 | 10u << 16 | 10u << 24);
            k.dst = netaddr_from_v4((uint32_t)p[3] | (uint32_t)p[4] << 8 | 10u << 16 | 10u << 24);
        } else {
            k.src.b[0] = 0xFE;
            k.src.b[1] = 0x80;
            k.src.b[15] = p[1];
            k.dst.b[0] = 0xFE;
            k.dst.b[1] = 0x80;
            k.dst.b[15] = p[3];
        }
        k.sport = (uint16_t)(p[5] << 8 | p[6]);
        k.dport = (uint16_t)(p[7] << 8 | p[8]);
        k.tcp_flags = p[9];
        k.icmp_type = p[10];
        now += (uint64_t)p[11] * 1000;
        int r = pf_test(&P, &k, now);
        if (r != PF_PASS && r != PF_BLOCK)
            __builtin_trap();
        if (pf_state_count(&P, now) > PF_MAX_STATES)
            __builtin_trap();
    }
    return 0;
}
