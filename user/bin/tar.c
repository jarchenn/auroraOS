/* tar - create, extract and list tape archives (1.1).
 *
 *   tar -c [-v] [-f ARCHIVE] [-C DIR] PATH...   create (ustar)
 *   tar -x [-v] [-f ARCHIVE] [-C DIR]           extract
 *   tar -t [-v] [-f ARCHIVE]                    list
 *
 * Options may be bundled ("-xvf a.tar", "xf a.tar"). ARCHIVE "-" (the
 * default) is standard input/output. The archive may be a raw disk
 * (/dev/disk/...): all I/O is in whole 512-byte blocks and reading stops at
 * the end-of-archive marker, so a disk image holding an archive works as
 * the archive. Reads ustar, GNU long names ('L') and pax headers ('x', the
 * path and size keys); writes ustar (names up to 255 bytes, split into
 * prefix + name). Regular files and directories only; links and devices
 * are skipped with a warning. Used to move trees in and out of /work
 * (tools/selfhost_test.py). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLK 512
#define IOBUF (256 * 1024)

static int verbose;
static int afd = -1;
static unsigned char *iob;
static size_t iolen, iopos; /* read: valid bytes / cursor; write: fill */
static unsigned long long total;

static void die(const char *msg, const char *arg)
{
    fprintf(stderr, "tar: %s%s%s%s%s\n", msg, arg ? ": " : "", arg ? arg : "", errno ? ": " : "", errno ? strerror(errno) : "");
    exit(2);
}

/* ---- block I/O ------------------------------------------------------------- */

static int refill(void)
{
    if (iopos == iolen) {
        iolen = 0;
        iopos = 0;
        while (iolen < IOBUF) {
            ssize_t n = read(afd, iob + iolen, IOBUF - iolen);
            if (n < 0)
                die("read error", NULL);
            if (n == 0)
                break;
            iolen += (size_t)n;
        }
        if (iolen < BLK)
            return 0;
        iolen -= iolen % BLK;
    }
    return 1;
}

static int rd_block(unsigned char *b)
{
    if (!refill())
        return 0;
    memcpy(b, iob + iopos, BLK);
    iopos += BLK;
    return 1;
}

/* Copies `size` bytes of member data (plus padding) to fd (-1: skip), in
 * runs as long as the buffer holds. */
static void rd_data(int fd, unsigned long long size, const char *name)
{
    unsigned long long left = (size + BLK - 1) / BLK * BLK, data = size;
    while (left) {
        if (!refill())
            die("truncated archive", name);
        size_t run = iolen - iopos;
        if (run > left)
            run = (size_t)left;
        size_t k = data < run ? (size_t)data : run;
        if (fd >= 0 && k && write(fd, iob + iopos, k) != (ssize_t)k)
            die("write error", name);
        iopos += run;
        left -= run;
        data -= k;
    }
}

static void wr_flush(void)
{
    size_t done = 0;
    while (done < iolen) {
        ssize_t n = write(afd, iob + done, iolen - done);
        if (n <= 0)
            die("write error", NULL);
        done += (size_t)n;
    }
    total += iolen;
    iolen = 0;
}

static void wr_block(const unsigned char *b)
{
    memcpy(iob + iolen, b, BLK);
    iolen += BLK;
    if (iolen == IOBUF)
        wr_flush();
}

/* ---- headers ---------------------------------------------------------------- */

static unsigned long long octal(const unsigned char *p, size_t n)
{
    unsigned long long v = 0;
    if (p[0] & 0x80) { /* GNU base-256 */
        for (size_t i = 1; i < n; i++)
            v = (v << 8) | p[i];
        return v;
    }
    size_t i = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0))
        i++;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++)
        v = v * 8 + (unsigned)(p[i] - '0');
    return v;
}

static void put_octal(unsigned char *p, size_t n, unsigned long long v)
{
    snprintf((char *)p, n, "%0*llo", (int)n - 1, v);
}

static int checksum_ok(const unsigned char *h)
{
    unsigned long sum = 0;
    for (int i = 0; i < BLK; i++)
        sum += (i >= 148 && i < 156) ? ' ' : h[i];
    return sum == octal(h + 148, 8);
}

static int mkdirs(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            if (mkdir(buf, 0755) < 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    if (mkdir(buf, 0755) < 0 && errno != EEXIST)
        return -1;
    errno = 0;
    return 0;
}

static void parent_dirs(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path);
    char *s = strrchr(buf, '/');
    if (s && s != buf) {
        *s = 0;
        mkdirs(buf);
    }
}

/* Parses pax "len key=value\n" records for path= and size=. */
static void pax(const char *d, size_t n, char *path, size_t pcap, unsigned long long *size, int *have_size)
{
    size_t i = 0;
    while (i < n) {
        size_t len = 0, j = i;
        while (j < n && d[j] >= '0' && d[j] <= '9')
            len = len * 10 + (size_t)(d[j++] - '0');
        if (!len || i + len > n || d[j] != ' ')
            break;
        const char *kv = d + j + 1, *end = d + i + len - 1; /* before '\n' */
        const char *eq = memchr(kv, '=', (size_t)(end - kv));
        if (eq) {
            size_t kl = (size_t)(eq - kv), vl = (size_t)(end - eq - 1);
            if (kl == 4 && !memcmp(kv, "path", 4) && vl < pcap) {
                memcpy(path, eq + 1, vl);
                path[vl] = 0;
            } else if (kl == 4 && !memcmp(kv, "size", 4)) {
                *size = strtoull(eq + 1, NULL, 10);
                *have_size = 1;
            }
        }
        i += len;
    }
}

static int extract(int list, const char *dir)
{
    if (dir && chdir(dir) < 0)
        die("cannot change to", dir);
    unsigned char h[BLK], b[BLK];
    char longname[1024] = "", paxpath[1024] = "";
    unsigned long long paxsize = 0;
    int have_paxsize = 0, zeros = 0, files = 0;
    while (rd_block(h)) {
        int empty = 1;
        for (int i = 0; i < BLK && empty; i++)
            empty = h[i] == 0;
        if (empty) {
            if (++zeros == 2)
                break;
            continue;
        }
        zeros = 0;
        if (!checksum_ok(h)) {
            errno = 0;
            die("bad header checksum (not a tar archive?)", NULL);
        }
        char type = (char)h[156];
        unsigned long long size = octal(h + 124, 12);
        if (have_paxsize) {
            size = paxsize;
            have_paxsize = 0;
        }
        char name[1024];
        if (longname[0]) {
            snprintf(name, sizeof name, "%s", longname);
            longname[0] = 0;
        } else if (paxpath[0]) {
            snprintf(name, sizeof name, "%s", paxpath);
        } else if (!memcmp(h + 257, "ustar", 5) && h[345]) {
            snprintf(name, sizeof name, "%.155s/%.100s", (char *)h + 345, (char *)h);
        } else {
            snprintf(name, sizeof name, "%.100s", (char *)h);
        }
        if (type != 'x' && type != 'g')
            paxpath[0] = 0;
        if (type == 'L' || type == 'x' || type == 'g') {
            char *data = malloc(size + 1);
            if (!data)
                die("out of memory", NULL);
            for (unsigned long long off = 0; off < size; off += BLK) {
                if (!rd_block(b))
                    die("truncated archive", NULL);
                memcpy(data + off, b, size - off < BLK ? size - off : BLK);
            }
            data[size] = 0;
            if (type == 'L')
                snprintf(longname, sizeof longname, "%s", data);
            else if (type == 'x')
                pax(data, size, paxpath, sizeof paxpath, &paxsize, &have_paxsize);
            free(data);
            continue;
        }
        while (name[0] == '/')
            memmove(name, name + 1, strlen(name));
        size_t nl = strlen(name);
        while (nl > 1 && name[nl - 1] == '/')
            name[--nl] = 0;
        if (strstr(name, "../") || !strcmp(name, "..")) {
            errno = 0;
            die("unsafe path in archive", name);
        }
        unsigned mode = (unsigned)octal(h + 100, 8) & 07777;
        if (list || verbose)
            printf("%s%s\n", name, type == '5' ? "/" : "");
        if (type == '5') {
            if (!list && mkdirs(name) < 0)
                die("cannot create directory", name);
            continue;
        }
        int fd = -1;
        if (!list && (type == '0' || type == 0 || type == '7')) {
            parent_dirs(name);
            fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, mode ? mode : 0644);
            if (fd < 0)
                die("cannot create", name);
        } else if (!list) {
            fprintf(stderr, "tar: %s: type '%c' not supported, skipped\n", name, type ? type : '0');
        }
        rd_data(fd, size, name);
        if (fd >= 0) {
            if (close(fd) < 0)
                die("write error", name);
            if (mode)
                chmod(name, mode);
            files++;
        }
    }
    if (verbose)
        fprintf(stderr, "tar: %d file(s)\n", files);
    return 0;
}

/* ---- create ----------------------------------------------------------------- */

static void header(const char *name, char type, unsigned mode, unsigned long long size, long long mtime)
{
    unsigned char h[BLK];
    memset(h, 0, sizeof h);
    size_t nl = strlen(name);
    if (nl <= 100) {
        memcpy(h, name, nl);
    } else {
        /* split at a '/' so that prefix <= 155 and name <= 100 */
        const char *cut = NULL;
        for (const char *s = name; *s; s++)
            if (*s == '/' && (size_t)(s - name) <= 155 && strlen(s + 1) <= 100 && s > name)
                cut = s;
        if (!cut) {
            errno = 0;
            die("name too long for ustar", name);
        }
        memcpy(h, cut + 1, strlen(cut + 1));
        memcpy(h + 345, name, (size_t)(cut - name));
    }
    put_octal(h + 100, 8, mode & 07777);
    put_octal(h + 108, 8, 0);
    put_octal(h + 116, 8, 0);
    put_octal(h + 124, 12, size);
    put_octal(h + 136, 12, (unsigned long long)(mtime < 0 ? 0 : mtime));
    memset(h + 148, ' ', 8);
    h[156] = (unsigned char)type;
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    unsigned long sum = 0;
    for (int i = 0; i < BLK; i++)
        sum += h[i];
    snprintf((char *)h + 148, 8, "%06lo", sum);
    h[155] = ' ';
    wr_block(h);
}

static int add(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0) {
        fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (verbose)
        fprintf(stderr, "%s\n", path);
    if (S_ISDIR(st.st_mode)) {
        char name[1024];
        snprintf(name, sizeof name, "%s/", path);
        header(name, '5', st.st_mode, 0, st.st_mtime);
        DIR *d = opendir(path);
        if (!d) {
            fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
            return 1;
        }
        /* sorted, so archives do not depend on directory order */
        char **names = NULL;
        size_t n = 0, cap = 0;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            if (n == cap) {
                cap = cap ? cap * 2 : 64;
                names = realloc(names, cap * sizeof *names);
            }
            names[n++] = strdup(e->d_name);
        }
        closedir(d);
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
                char *t = names[j];
                names[j] = names[j - 1];
                names[j - 1] = t;
            }
        int r = 0;
        for (size_t i = 0; i < n; i++) {
            char child[1024];
            snprintf(child, sizeof child, "%s/%s", path, names[i]);
            r |= add(child);
            free(names[i]);
        }
        free(names);
        return r;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
        return 1;
    }
    header(path, '0', st.st_mode, (unsigned long long)st.st_size, st.st_mtime);
    unsigned long long left = (unsigned long long)st.st_size;
    while (left) {
        /* read straight into the output buffer, as much as fits */
        size_t room = IOBUF - iolen;
        size_t want = left < room ? (size_t)left : room;
        size_t got = 0;
        while (got < want) {
            ssize_t r = read(fd, iob + iolen + got, want - got);
            if (r <= 0)
                die("read error", path);
            got += (size_t)r;
        }
        left -= want;
        iolen += want;
        if (iolen % BLK) { /* last piece of the file: pad the block */
            size_t pad = BLK - iolen % BLK;
            memset(iob + iolen, 0, pad);
            iolen += pad;
        }
        if (iolen == IOBUF)
            wr_flush();
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    int mode = 0;
    const char *file = "-", *dir = NULL;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (i > 1 && a[0] != '-')
            break;
        for (const char *p = a + (a[0] == '-'); *p; p++) {
            switch (*p) {
            case 'c': case 'x': case 't': mode = *p; break;
            case 'v': verbose = 1; break;
            case 'f':
                if (++i >= argc)
                    die("-f needs an argument", NULL);
                file = argv[i];
                break;
            case 'C':
                if (++i >= argc)
                    die("-C needs an argument", NULL);
                dir = argv[i];
                break;
            default:
                fprintf(stderr, "usage: tar -c|-x|-t [-v] [-f ARCHIVE] [-C DIR] [PATH...]\n");
                return 2;
            }
        }
    }
    if (!mode) {
        fprintf(stderr, "usage: tar -c|-x|-t [-v] [-f ARCHIVE] [-C DIR] [PATH...]\n");
        return 2;
    }
    iob = malloc(IOBUF);
    if (!iob)
        die("out of memory", NULL);
    if (mode == 'c') {
        int dev = !strncmp(file, "/dev/", 5); /* a raw disk: no create/truncate */
        afd = strcmp(file, "-") ? open(file, dev ? O_WRONLY : O_WRONLY | O_CREAT | O_TRUNC, 0644) : 1;
        if (afd < 0)
            die("cannot create", file);
        if (dir && chdir(dir) < 0)
            die("cannot change to", dir);
        int r = 0;
        for (; i < argc; i++)
            r |= add(argv[i]);
        unsigned char z[BLK];
        memset(z, 0, sizeof z);
        wr_block(z);
        wr_block(z);
        while (iolen % (20 * BLK))
            wr_block(z); /* whole 10 KiB records */
        wr_flush();
        if (afd != 1 && close(afd) < 0)
            die("write error", file);
        if (verbose)
            fprintf(stderr, "tar: wrote %llu bytes\n", total);
        return r;
    }
    afd = strcmp(file, "-") ? open(file, O_RDONLY) : 0;
    if (afd < 0)
        die("cannot open", file);
    return extract(mode == 't', dir);
}
