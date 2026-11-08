/* 1.4: deterministic mutation driver for the power fuzzers, used when the
 * host clang has no libFuzzer (as 0.9's driver_main.c, D-0.9-11). Not
 * coverage-guided: every corpus file runs once, then fixed-seed mutations
 * (bit flips, byte sets, inserts, deletes, splices of two corpus files) run
 * until the time is up. ASan/UBSan abort on a finding; the input that was
 * running is written to FINDINGS/crash-<n> first (death callback).
 *   <exe> CORPUS FINDINGS SECONDS     fuzz
 *   <exe> CORPUS --replay             run every file once (CI) */
#include <dirent.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void __sanitizer_set_death_callback(void (*cb)(void));

static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t xrand(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

#define MAXF 512
static uint8_t *files[MAXF];
static size_t lens[MAXF];
static int nfiles;
static const uint8_t *cur;
static size_t cur_len;
static const char *findings;

static void on_death(void)
{
    if (!findings || !cur)
        return;
    char path[4096];
    snprintf(path, sizeof path, "%s/crash-%llu", findings, (unsigned long long)(time(NULL)));
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(cur, 1, cur_len, f);
        fclose(f);
        fprintf(stderr, "driver: input written to %s\n", path);
    }
}

static void run(const uint8_t *d, size_t n)
{
    cur = d;
    cur_len = n;
    LLVMFuzzerTestOneInput(d, n);
    cur = NULL;
}

static void load(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    char path[4096];
    while ((e = readdir(d)) && nfiles < MAXF) {
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size > (1 << 20))
            continue;
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        size_t n = (size_t)st.st_size;
        uint8_t *buf = malloc(n ? n : 1);
        if (buf && fread(buf, 1, n, f) == n) {
            files[nfiles] = buf;
            lens[nfiles++] = n;
        } else {
            free(buf);
        }
        fclose(f);
    }
    closedir(d);
}

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
    load(argv[1]);
    __sanitizer_set_death_callback(on_death);
    if (!strcmp(argv[2], "--replay")) {
        for (int i = 0; i < nfiles; i++)
            run(files[i], lens[i]);
        printf("driver: replayed %d corpus files\n", nfiles);
        return 0;
    }
    findings = argv[2];
    int seconds = argc > 3 ? atoi(argv[3]) : 60;
    for (int i = 0; i < nfiles; i++)
        run(files[i], lens[i]);
    if (!nfiles)
        return 0;
    time_t end = time(NULL) + seconds;
    uint64_t execs = 0;
    size_t cap = 0;
    uint8_t *buf = NULL;
    while (time(NULL) < end) {
        int a = (int)(xrand() % (uint64_t)nfiles);
        size_t len = lens[a];
        if (cap < len + 512) {
            cap = len + 512;
            buf = realloc(buf, cap);
            if (!buf)
                return 1;
        }
        memcpy(buf, files[a], len);
        int muts = 1 + (int)(xrand() % 8);
        for (int m = 0; m < muts; m++) {
            uint64_t x = xrand();
            size_t pos = len ? (size_t)(x % len) : 0;
            switch (x % 6) {
            case 0: if (len) buf[pos] ^= (uint8_t)(1u << ((x >> 8) & 7)); break;
            case 1: if (len) buf[pos] = (uint8_t)(x >> 16); break;
            case 2: if (len) buf[pos] = (uint8_t)((x >> 24) & 1 ? 0xFF : 0); break;
            case 3:
                if (len + 1 < cap) {
                    memmove(buf + pos + 1, buf + pos, len - pos);
                    buf[pos] = (uint8_t)(x >> 32);
                    len++;
                }
                break;
            case 4:
                if (len > 1) {
                    memmove(buf + pos, buf + pos + 1, len - pos - 1);
                    len--;
                }
                break;
            case 5: {
                int b = (int)(xrand() % (uint64_t)nfiles);
                size_t from = lens[b] ? (size_t)(xrand() % lens[b]) : 0;
                size_t n = lens[b] - from;
                if (n > 64)
                    n = 64;
                if (pos + n <= len)
                    memcpy(buf + pos, files[b] + from, n);
                break;
            }
            }
        }
        run(buf, len);
        execs++;
    }
    printf("driver: %d corpus files, %llu mutated executions in %d s (deterministic, not coverage-guided)\n", nfiles,
           (unsigned long long)execs, seconds);
    free(buf);
    return 0;
}
