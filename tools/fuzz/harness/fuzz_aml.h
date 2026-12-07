/* 1.4: shared state of the AML fuzzer (fuzz_aml.c, aml_host_os.c). */
#ifndef FUZZ_AML_H
#define FUZZ_AML_H
#include <stddef.h>
#include <stdint.h>
#include <uacpi/types.h>

#define FUZZ_MAX_BLOBS 8
struct fuzz_blob {
    void *p;
    size_t len;
};
extern uint64_t fuzz_rsdp_addr;
extern struct fuzz_blob fuzz_blobs[FUZZ_MAX_BLOBS];
extern int fuzz_nblobs;
extern uint32_t fuzz_io_seed;
extern uacpi_interrupt_handler fuzz_sci_fn;
extern uacpi_handle fuzz_sci_ctx;
void fuzz_aml_drain_work(void);
void fuzz_aml_free_scratch(void);

#endif
