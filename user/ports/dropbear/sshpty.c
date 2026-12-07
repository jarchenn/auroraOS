/* SSH server: Aurora's replacement for Dropbear's src/sshpty.c (D-SSH-2).
 * A pseudo-terminal is /dev/ptmx plus AURORA_TIOCOPENSLAVE. The slave side
 * has no name in the file system: only the holder of the master can open it,
 * so there is no owner or mode to change, and once it is the controlling
 * terminal it is reached as /dev/tty (which ttyname() reports). */
#include "includes.h"
#include "sshpty.h"
#include "dbutil.h"
#include <aurora.h>

int pty_allocate(int *ptyfd, int *ttyfd, char *namebuf, int namebuflen)
{
    *ptyfd = open("/dev/ptmx", O_RDWR);
    if (*ptyfd < 0) {
        dropbear_log(LOG_WARNING, "pty_allocate: /dev/ptmx: %.100s", strerror(errno));
        return 0;
    }
    *ttyfd = ioctl(*ptyfd, AURORA_TIOCOPENSLAVE, NULL);
    if (*ttyfd < 0) {
        dropbear_log(LOG_WARNING, "pty_allocate: slave: %.100s", strerror(errno));
        close(*ptyfd);
        return 0;
    }
    strlcpy(namebuf, "/dev/tty", namebuflen);
    return 1;
}

void pty_release(const char *tty_name) { (void)tty_name; }

void pty_make_controlling_tty(int *ttyfd, const char *tty_name)
{
    (void)tty_name;
    if (setsid() < 0)
        dropbear_log(LOG_ERR, "setsid: %.100s", strerror(errno));
    if (ioctl(*ttyfd, AURORA_TIOCSCTTY, NULL) < 0)
        dropbear_log(LOG_ERR, "ioctl(TIOCSCTTY): %.100s", strerror(errno));
}

void pty_change_window_size(int ptyfd, int row, int col, int xpixel, int ypixel)
{
    struct winsize w = { (unsigned short)row, (unsigned short)col, (unsigned short)xpixel, (unsigned short)ypixel };
    (void)ioctl(ptyfd, TIOCSWINSZ, &w);
}

void pty_setowner(struct passwd *pw, const char *tty_name)
{
    (void)pw;
    (void)tty_name;
}
