/* users: list the accounts (1.3), or delete one (root).
 *   users              name, uid, home, admin / locked
 *   users delete NAME  remove the account (its home directory is kept) */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "delete")) {
        if (aurora_account_delete(argv[2]) != 0) {
            fprintf(stderr, "users delete: %s: %s\n", argv[2], strerror(errno));
            return 1;
        }
        printf("users: %s deleted (its home directory was kept)\n", argv[2]);
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: users | users delete NAME\n");
        return 2;
    }
    struct aurora_account a[32];
    int n = aurora_account_list(a, 32);
    if (n < 0) {
        fprintf(stderr, "users: %s\n", strerror(errno));
        return 1;
    }
    for (int i = 0; i < n && i < 32; i++)
        printf("%-12s uid=%-5u home=%-20s%s%s\n", a[i].name, a[i].uid, a[i].home,
               (a[i].flags & AURORA_ACCT_ADMIN) ? " admin" : "", (a[i].flags & AURORA_ACCT_LOCKED) ? " locked" : "");
    return 0;
}
