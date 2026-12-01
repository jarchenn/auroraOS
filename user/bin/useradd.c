/* useradd: create an account (1.3, root).
 *   useradd [-S] [--admin] [--quota BYTES[K|M]] NAME
 * Asks for the new password twice (once with -S, from standard input).
 * The kernel assigns the next uid from 1000, hashes the password with
 * Argon2id, writes /home/.aurora/accounts and creates /home/NAME (mode
 * 0700, owned by the new user). */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct aurora_account_req req;
    memset(&req, 0, sizeof req);
    bool from_stdin = false;
    const char *name = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-S"))
            from_stdin = true;
        else if (!strcmp(argv[i], "--admin"))
            req.flags |= AURORA_ACCT_ADMIN;
        else if (!strcmp(argv[i], "--quota") && i + 1 < argc) {
            char *end;
            unsigned long long v = strtoull(argv[++i], &end, 10);
            if (*end == 'K' || *end == 'k')
                v *= 1024;
            else if (*end == 'M' || *end == 'm')
                v *= 1024 * 1024;
            req.quota = v;
        } else if (argv[i][0] != '-' && !name)
            name = argv[i];
        else
            name = NULL, i = argc;
    }
    if (!name || strlen(name) >= sizeof req.name) {
        fprintf(stderr, "usage: useradd [-S] [--admin] [--quota BYTES[K|M]] NAME\n");
        return 2;
    }
    strcpy(req.name, name);
    char again[128];
    if (aurora_read_password("New password: ", req.password, sizeof req.password, from_stdin) <= 0) {
        fprintf(stderr, "useradd: no password given\n");
        return 1;
    }
    if (!from_stdin) {
        if (aurora_read_password("Repeat the password: ", again, sizeof again, false) <= 0 ||
            strcmp(again, req.password)) {
            fprintf(stderr, "useradd: the passwords differ\n");
            return 1;
        }
        memset(again, 0, sizeof again);
    }
    int uid = aurora_account_add(&req);
    memset(&req, 0, sizeof req);
    if (uid < 0) {
        fprintf(stderr, "useradd: %s: %s\n", name,
                errno == EEXIST ? "already exists" : errno == EINVAL ? "invalid name or password" : strerror(errno));
        return 1;
    }
    printf("useradd: %s created (uid %d, home /home/%s)\n", name, uid, name);
    return 0;
}
