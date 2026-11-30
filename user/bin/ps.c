/* ps: lists every process (SYS_PROCLIST): pid, parent, uid, state
 * (R running, Z zombie) and the command line. */
#include <aurora.h>
#include <stdio.h>

static struct aurora_procs procs;

int main(void)
{
    if (aurora_proclist(&procs) != 0) {
        perror("ps");
        return 1;
    }
    printf("  PID  PPID   UID S COMMAND\n");
    for (unsigned i = 0; i < procs.n; i++) /* args holds the arguments after the name */
        printf("%5d %5d %5u %c %s%s%s\n", procs.p[i].pid, procs.p[i].ppid, procs.p[i].uid,
               procs.p[i].state == 2 ? 'Z' : 'R', procs.p[i].name, procs.p[i].args[0] ? " " : "", procs.p[i].args);
    return 0;
}
