/* Bond stores on the file system (see bondstore.h). */
#include "bondstore.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <aurora.h>

enum bt_store_scope bt_store_scope_for(const struct bt_bond *b)
{
    (void)b; /* 2.1 bonds only input devices; 2.2 audio devices will go to BT_STORE_USER */
    return BT_STORE_SYSTEM;
}

/* Merge of 2.1 with 1.3: the home directory from the account database
 * (/home/.aurora/accounts, through SYS_ACCOUNT). root has no per-user
 * store (its devices go to the system store); an unknown uid has none. */
const char *bt_store_user_home(unsigned uid)
{
    static char home[64];
    struct aurora_account a;
    if (uid == 0 || aurora_account_find(NULL, uid, &a) != 0 || !a.home[0])
        return NULL;
    snprintf(home, sizeof home, "%s", a.home);
    return home;
}

const char *bt_store_path(enum bt_store_scope scope, unsigned uid, char *buf, size_t cap)
{
    if (scope == BT_STORE_SYSTEM) {
        snprintf(buf, cap, "%s/bonds", BT_SYSTEM_STORE_DIR);
        return buf;
    }
    const char *home = bt_store_user_home(uid);
    if (!home)
        return NULL;
    snprintf(buf, cap, "%s/.bluetooth/bonds", home);
    return buf;
}

int bt_store_prepare(const char *path)
{
    char dir[160];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash)
        return -1;
    *slash = 0;
    /* Each missing component is created 0700; existing ones are tightened. */
    for (char *p = dir + 1;; p++) {
        if (*p == '/' || *p == 0) {
            char c = *p;
            *p = 0;
            struct stat st;
            if (stat(dir, &st) != 0 && mkdir(dir, 0700) != 0 && errno != EEXIST)
                return -1;
            if (strcmp(dir, "/home") != 0 && chmod(dir, 0700) != 0)
                return -1;
            *p = c;
            if (!c)
                break;
        }
    }
    return 0;
}

int bt_store_load(const char *path, struct bt_bond *out, int max)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return errno == ENOENT ? 0 : -1;
    static char line[2 * BT_RMAP_MAX + 512];
    int n = 0, lineno = 0;
    while (n < max && fgets(line, sizeof line, f)) {
        lineno++;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        if (bt_bond_parse_line(line, &out[n]))
            n++;
        else
            fprintf(stderr, "btd: %s:%d: malformed bond record skipped\n", path, lineno);
    }
    fclose(f);
    memset(line, 0, sizeof line);
    return n;
}

bool bt_store_save(const char *path, const struct bt_bond *b, int n)
{
    char tmp[176];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    fchmod(fd, 0600);
    static char line[2 * BT_RMAP_MAX + 512];
    bool ok = true;
    const char *head = "# Aurora Bluetooth bonds (root only). Format: docs/bluetooth.md\n";
    ok &= write(fd, head, strlen(head)) == (ssize_t)strlen(head);
    for (int i = 0; i < n && ok; i++) {
        if (!b[i].valid)
            continue;
        size_t len = bt_bond_format(&b[i], line, sizeof line);
        ok &= len && write(fd, line, len) == (ssize_t)len;
    }
    memset(line, 0, sizeof line);
    ok &= fsync(fd) == 0;
    ok &= close(fd) == 0;
    if (ok && rename(tmp, path) != 0) {
        unlink(path); /* rename over an existing file may be refused */
        ok = rename(tmp, path) == 0;
    }
    if (!ok)
        unlink(tmp);
    return ok;
}
