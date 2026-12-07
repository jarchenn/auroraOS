#ifndef AURORA_CRASHDUMP_H
#define AURORA_CRASHDUMP_H
#include "types.h"

/* 1.8 crash dumps (core/crashdump.c, D-1.8-4). A panic writes an ELF core
 * file (ET_CORE: one NT_PRSTATUS per CPU, the kernel image and the stacks
 * the CPUs were on) to a GPT partition of type
 * 6A5B3C2D-8E1F-4A7B-9C0D-43524153484B ("Aurora crash dump") on a disk
 * whose driver can write without interrupts (NVMe). Layout: a 512-byte
 * header at the partition's first sector, the ELF file from byte 4096. */

#define CRASHDUMP_MAGIC "AURDUMP1"
#define CRASHDUMP_ELF_OFFSET 4096

struct crashdump_header {
    char magic[8];
    uint32_t version, header_size;
    uint64_t elf_size;
    uint32_t elf_crc32, cpu;
    uint64_t uptime_ms;
    char build_id[16];
    char message[256];
    uint32_t ncpus, header_crc32; /* CRC of the bytes before header_crc32 */
};

struct interrupt_frame;

void crashdump_init(void); /* after the disks are registered */
/* A CPU stopped by a panic elsewhere (halt IPI or NMI): saves its frame
 * for the dump and halts. */
NORETURN void crash_cpu_stop(struct interrupt_frame *f);
bool crash_nmi(struct interrupt_frame *f);
/* Panic path, other CPUs already asked to stop: NMIs the ones that did
 * not (interrupts off), then writes the dump. f = the panicking CPU's
 * registers. */
void crashdump_write(const struct interrupt_frame *f, const char *message);

/* /dev/kdebug (root): "bp" calls gdbstub_test_target, "crash" panics
 * through crashtest_level1 -> 2 -> 3 (a known backtrace). */
void kdebug_init(void);

#endif
