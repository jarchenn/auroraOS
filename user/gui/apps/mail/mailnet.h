#ifndef AURORA_MAILNET_H
#define AURORA_MAILNET_H
/* 2.4: the Mail app's IMAP and SMTP client over TLS (mailnet.c). */
#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>

#define MAIL_BODY_MAX 16384
#define MIN_(a, b) ((a) < (b) ? (a) : (b))

struct mail_account {
    char email[96], user[96], password[96];
    char imap_host[96], smtp_host[96];
    int imap_port, smtp_port;
    char connect[48];  /* dial this address instead of resolving the host names (optional) */
};

struct mail_summary {
    int seq;
    char from[96], subject[128], date[48];
};

/* ~/.mailrc (mode 0600). load: false if the account is incomplete. */
bool mail_account_load(struct mail_account *a);
int mail_account_save(const struct mail_account *a);
/* The newest `max` messages of INBOX (oldest first); -1 and err on failure. */
int mail_list(const struct mail_account *a, struct mail_summary *out, int max, char *err, size_t ecap);
int mail_body(const struct mail_account *a, int seq, char *buf, size_t cap, char *err, size_t ecap);
int mail_send(const struct mail_account *a, const char *to, const char *subject, const char *text, char *err,
              size_t ecap);

#endif
