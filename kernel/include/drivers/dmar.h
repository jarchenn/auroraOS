#ifndef AURORA_DMAR_H
#define AURORA_DMAR_H
#include "types.h"

/* 2.0a: portable parser for the ACPI DMA Remapping Reporting table (DMAR,
 * Intel VT-d specification chapter 8). Host-tested and fuzzed
 * (tools/fuzz/harness/fuzz_dmar.c). Like the other ACPI parsers it trusts
 * nothing: the table is length- and checksum-checked, every remapping
 * structure and device scope is bounds-checked against its parent, and
 * anything malformed or unsupported is skipped and counted.
 *
 * Only PCI segment 0 is supported (Aurora's PCI code uses configuration
 * mechanism #1, which reaches segment 0 only); units and RMRRs of other
 * segments are skipped. */

#define DMAR_MAX_UNITS 8
#define DMAR_MAX_SCOPES 16 /* per unit / per RMRR */
#define DMAR_MAX_RMRR 8
#define DMAR_MAX_PATH 6    /* (device, function) hops below the start bus */

/* Device scope types */
enum {
    DMAR_SCOPE_ENDPOINT = 1,
    DMAR_SCOPE_BRIDGE = 2, /* PCI sub-hierarchy */
    DMAR_SCOPE_IOAPIC = 3,
    DMAR_SCOPE_HPET = 4,
    DMAR_SCOPE_ACPI = 5,
};

struct dmar_scope {
    uint8_t type;
    uint8_t enum_id; /* IOAPIC ID / HPET number for types 3 and 4 */
    uint8_t bus;     /* start bus */
    uint8_t npath;
    uint8_t path[DMAR_MAX_PATH][2]; /* device, function */
};

struct dmar_unit { /* DRHD: one remapping hardware unit */
    uint64_t base;      /* register set, page aligned */
    uint32_t reg_pages; /* size of the register set in 4 KiB pages */
    uint16_t segment;
    bool include_all;   /* INCLUDE_PCI_ALL: every device not claimed by another unit */
    int nscopes;
    struct dmar_scope scopes[DMAR_MAX_SCOPES];
};

struct dmar_rmrr { /* reserved memory a device keeps using (firmware DMA) */
    uint16_t segment;
    uint64_t base, limit; /* [base, limit], 4 KiB aligned, inclusive limit */
    int nscopes;
    struct dmar_scope scopes[DMAR_MAX_SCOPES];
};

struct dmar_info {
    uint8_t haw;   /* host address width (bits) */
    uint8_t flags; /* bit 0 INTR_REMAP, bit 1 X2APIC_OPT_OUT, bit 2 DMA_CTRL_PLATFORM_OPT_IN */
    int nunits;
    struct dmar_unit units[DMAR_MAX_UNITS];
    int nrmrr;
    struct dmar_rmrr rmrr[DMAR_MAX_RMRR];
    bool has_atsr;
    uint32_t skipped; /* malformed, unsupported or excess structures and scopes */
};

#define DMAR_FLAG_INTR_REMAP 1u
#define DMAR_FLAG_X2APIC_OPT_OUT 2u

enum {
    DMAR_OK = 0,
    DMAR_E_SHORT = -1,    /* shorter than the fixed header */
    DMAR_E_SIG = -2,      /* not "DMAR" */
    DMAR_E_LENGTH = -3,   /* header length disagrees with the buffer */
    DMAR_E_CHECKSUM = -4,
    DMAR_E_NOUNIT = -5,   /* no usable DRHD */
};

int dmar_parse(const uint8_t *table, uint32_t len, struct dmar_info *out);
const char *dmar_strerror(int err);

#endif
