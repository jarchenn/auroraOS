/* Crash reporter (2.4): writes a report for every crash of the user's
 * programs and says so in the notification centre. The kernel records a
 * crash (/dev/crashlog, kernel/core/crashlog.c: signal, fault, registers,
 * the frame-pointer chain); this turns the addresses into function names
 * with /system/symbols/<program>.sym (built from the unstripped program,
 * tools/build.py symbol_files) and writes ~/CrashReports/<program>-<n>.txt.
 * Started by the display server at login, as the session user; it sees
 * only that user's crashes. A display client without a window. */
#include "desktop/desktop.h"
#include "gui/i18n.h"
#include "apps/app_util.h"
#include "lib.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_FRAMES 26

struct sym {
    uint64_t off;
    char *name;
};

/* The symbol containing offset `off` of `program` ("" if none). */
static const char *symbolize(const char *program, uint64_t off, uint64_t *delta)
{
    static char cached[32];
    static struct sym *syms;
    static size_t nsyms;
    static char *text;
    if (strcmp(cached, program)) {
        free(syms);
        free(text);
        syms = NULL;
        text = NULL;
        nsyms = 0;
        str_copy(cached, program, sizeof cached);
        char path[96];
        snprintf(path, sizeof path, "/system/symbols/%s.sym", program);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            text = n > 0 && n < (8 << 20) ? malloc((size_t)n + 1) : NULL;
            if (text && fread(text, 1, (size_t)n, f) == (size_t)n) {
                text[n] = 0;
                size_t lines = 0;
                for (long i = 0; i < n; i++)
                    lines += text[i] == '\n';
                syms = calloc(lines + 1, sizeof *syms);
                for (char *s = text; syms && *s;) {
                    char *nl = strchr(s, '\n');
                    if (nl)
                        *nl = 0;
                    char *sp = strchr(s, ' ');
                    if (sp) {
                        *sp = 0;
                        syms[nsyms].off = strtoull(s, NULL, 16);
                        syms[nsyms].name = sp + 1;
                        nsyms++;
                    }
                    if (!nl)
                        break;
                    s = nl + 1;
                }
            }
            fclose(f);
        }
    }
    /* sorted by address: the last symbol at or below off */
    size_t lo = 0, hi = nsyms;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (syms[mid].off <= off)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (!lo)
        return "";
    *delta = off - syms[lo - 1].off;
    return syms[lo - 1].name;
}

static const char *sig_name(int s)
{
    switch (s) {
    case 4: return "SIGILL";
    case 5: return "SIGTRAP";
    case 6: return "SIGABRT";
    case 8: return "SIGFPE";
    case 10: return "SIGBUS";
    case 11: return "SIGSEGV";
    case 12: return "SIGSYS";
    default: return "signal";
    }
}

static void report(char *line)
{
    unsigned long long seq = strtoull(line, NULL, 10);
    int pid = 0, sig = 0;
    unsigned uid = 0;
    char name[32] = "?";
    unsigned long long bias = 0, rip = 0, rsp = 0;
    char *frames = strstr(line, " frames="), *reason = strstr(line, " reason=");
    if (!frames || !reason || sscanf(line, "%*llu pid=%d uid=%u sig=%d name=%31s bias=%llx rip=%llx rsp=%llx", &pid,
                                     &uid, &sig, name, &bias, &rip, &rsp) != 7)
        return;
    *reason = 0;
    reason += 8;
    frames += 8;
    uint64_t addr[MAX_FRAMES];
    int n = 0;
    addr[n++] = rip;
    for (char *s = frames; *s && n < MAX_FRAMES;) {
        addr[n++] = strtoull(s, &s, 16);
        if (*s == ',')
            s++;
        else
            break;
    }
    char dir[160], path[224];
    snprintf(dir, sizeof dir, "%s/CrashReports", app_home());
    mkdir(dir, 0700);
    snprintf(path, sizeof path, "%s/%s-%llu-%d.txt", dir, name, seq, pid);
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "crashreport: %s: %s\n", path, strerror(errno));
        return;
    }
    fprintf(f, "Aurora crash report\n\nProgram:  %s (pid %d, uid %u)\nSignal:   %d (%s)\nReason:   %s\n"
               "Load bias: 0x%llx\nStack:    0x%llx\n\nBacktrace (innermost first):\n",
            name, pid, uid, sig, sig_name(sig), reason, bias, rsp);
    const char *top = "";
    for (int i = 0; i < n; i++) {
        /* a return address points after the call: look up the call itself */
        uint64_t off = addr[i] - bias - (i ? 1 : 0), delta = 0;
        const char *fn = addr[i] >= bias ? symbolize(name, off, &delta) : "";
        if (i == 0)
            top = fn;
        if (fn[0])
            fprintf(f, "  #%-2d 0x%016llx  %s+0x%llx\n", i, (unsigned long long)addr[i], fn,
                    (unsigned long long)(delta + (i ? 1 : 0)));
        else
            fprintf(f, "  #%-2d 0x%016llx  ?\n", i, (unsigned long long)addr[i]);
        TEST_EVENT("CRASH_FRAME seq=%llu i=%d fn=%s", seq, i, fn[0] ? fn : "?");
    }
    fclose(f);
    TEST_EVENT("CRASH_REPORT seq=%llu name=%s sig=%d frames=%d top=%s path=%s", seq, name, sig, n, top[0] ? top : "?",
               path);
    char title[96], body[200];
    snprintf(title, sizeof title, _("%s quit unexpectedly"), name);
    snprintf(body, sizeof body, _("Report: %s"), path);
    ui_notify(title, body);
}

static void readable(void *ctx, int revents)
{
    (void)revents;
    int fd = *(int *)ctx;
    static char buf[4096];
    long n;
    while ((n = read(fd, buf, sizeof buf - 1)) > 0) {
        buf[n] = 0;
        for (char *s = buf; *s;) {
            char *nl = strchr(s, '\n');
            if (!nl)
                break;
            *nl = 0;
            report(s);
            s = nl + 1;
        }
    }
}

int main(void)
{
    i18n_init("crashreport");
    static int fd;
    fd = open("/dev/crashlog", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "crashreport: /dev/crashlog: %s\n", strerror(errno));
        return 1;
    }
    if (!ui_init(APP_OTHER, "CrashReporter"))
        return 1;
    ui_keep_running(true);
    ui_watch_fd(fd, POLLIN, readable, &fd);
    return ui_run();
}
