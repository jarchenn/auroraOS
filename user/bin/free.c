/* free [-w SECONDS]: physical memory and kernel heap use, one line; with
 * -w, again every SECONDS seconds until killed (1.1: watches long
 * self-hosted builds). */
#include <aurora.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int report(void)
{
    struct aurora_sysinfo si;
    struct aurora_klog k;
    memset(&si, 0, sizeof si);
    memset(&k, 0, sizeof k);
    if (aurora_sysinfo(&si) < 0 || aurora_klog(&k) < 0) {
        fprintf(stderr, "free: cannot read system information\n");
        return 1;
    }
    printf("free: pages %llu of %llu free (%llu MiB); procs %u threads %u; heap %llu KiB used in %llu allocs, "
           "%llu KiB mapped, peak %llu KiB, limit %llu KiB; RAM files %u bytes in %u nodes, %u open\n",
           (unsigned long long)si.free_pages, (unsigned long long)si.total_pages,
           (unsigned long long)(si.free_pages * 4096 >> 20), si.procs, si.threads,
           (unsigned long long)(k.heap_used >> 10), (unsigned long long)k.heap_allocs,
           (unsigned long long)(k.heap_mapped >> 10), (unsigned long long)(k.heap_peak >> 10),
           (unsigned long long)(k.heap_limit >> 10), k.ram_bytes, k.ram_nodes, k.open_files);
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "-w")) {
        unsigned secs = (unsigned)atoi(argv[2]);
        for (;;) {
            if (report())
                return 1;
            sleep(secs ? secs : 1);
        }
    }
    return report();
}
