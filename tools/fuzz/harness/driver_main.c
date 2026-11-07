/* 0.9d: deterministic mutation driver, used when the host clang has no
 * libFuzzer (decision D-0.9-11). It is a stand-in, not coverage-guided:
 *   <exe> <dir>...            run each seed, then fixed-seed mutations
 *   <exe> <dir> --replay      run every file once (CI regression)
 * ASan/UBSan still catch memory and UB errors. A crash aborts the process,
 * so a nonzero exit means a finding.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t xrand(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static void run(const uint8_t *d, size_t n) { LLVMFuzzerTestOneInput(d, n); }

static void mutate_and_run(const uint8_t *seed, size_t n, int rounds)
{
    size_t cap = n + 256;
    uint8_t *buf = malloc(cap ? cap : 1);
    for (int r = 0; r < rounds; r++) {
        size_t len = n;
        if (len > cap)
            len = cap;
        memcpy(buf, seed, len);
        int muts = 1 + (int)(xrand() % 16);
        for (int m = 0; m < muts && len; m++) {
            uint64_t x = xrand();
            size_t pos = (size_t)(x % len);
            switch (x % 4) {
            case 0: buf[pos] ^= (uint8_t)(x >> 8); break;
            case 1: buf[pos] = (uint8_t)(x >> 16); break;
            case 2: buf[pos] = 0; break;
            case 3:
                if (len < cap) {
                    memmove(buf + pos + 1, buf + pos, len - pos);
                    buf[pos] = (uint8_t)(x >> 24);
                    len++;
                }
                break;
            }
        }
        run(buf, len);
    }
    free(buf);
}

static int each_file(const char *dir, void (*fn)(const char *))
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    struct dirent *e;
    int count = 0;
    char path[4096];
    while ((e = readdir(d))) {
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            fn(path);
            count++;
        }
    }
    closedir(d);
    return count;
}

static int replay_only;
static int total_rounds;

static void handle(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || n > (8 << 20)) {
        fclose(f);
        return;
    }
    uint8_t *buf = malloc((size_t)n ? (size_t)n : 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return;
    }
    fclose(f);
    run(buf, (size_t)n);
    if (!replay_only)
        mutate_and_run(buf, (size_t)n, total_rounds);
    free(buf);
}

int main(int argc, char **argv)
{
    int seconds = 10;
    const char *dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--replay"))
            replay_only = 1;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9')
            seconds = atoi(argv[i]);
        else if (!dir)
            dir = argv[i];
    }
    if (!dir)
        return 0;
    /* Scale mutation rounds roughly with the requested seconds. */
    total_rounds = replay_only ? 0 : seconds * 2000;
    int n = each_file(dir, handle);
    printf("driver: %s %d corpus files%s\n", replay_only ? "replayed" : "fuzzed", n,
           replay_only ? "" : " (deterministic mutations)");
    return 0;
}
