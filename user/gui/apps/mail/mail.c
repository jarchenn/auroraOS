/* Mail (2.4): reads the INBOX over IMAP and sends over SMTP, both over
 * TLS (mailnet.c). Views: the account form (first start, or F2), the
 * inbox, a message, and a new message. Keyboard: in the inbox Up/Down
 * and Enter open, Ctrl+N writes, F5 refreshes; in a message Ctrl+R
 * replies and Escape goes back; in a new message Tab moves between To,
 * Subject and the text, Ctrl+Enter sends, Escape discards. Everything
 * runs in the app's own thread, so the window waits while the server
 * answers (status line says so first). */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "gui/i18n.h"
#include "apps/app_util.h"
#include "mailnet.h"
#include "lib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MSGS 50
enum view { V_ACCOUNT = 1, V_INBOX, V_MESSAGE, V_COMPOSE };

static struct {
    uint32_t win_id;
    int view;
    struct mail_account acct;
    struct tk_panel acc, inbox, comp;
    struct tk_widget *f_email, *f_pass, *f_imap, *f_smtp, *f_connect;
    struct tk_widget *list;
    struct tk_widget *c_to, *c_subj;
    struct mail_summary msgs[MAX_MSGS];
    int nmsgs, open;
    char body[MAIL_BODY_MAX];
    char compose[4096];
    bool body_focus;
    char status[200];
    bool status_err;
} M;

static struct window *win(void) { return wm_get(M.win_id); }

static void status(bool err, const char *s)
{
    snprintf(M.status, sizeof M.status, "%s", s);
    M.status_err = err;
    TEST_EVENT("MAIL_STATUS err=%d msg=%s", err, M.status);
}

static void show(int v)
{
    M.view = v;
    if (v == V_ACCOUNT)
        tk_focus(&M.acc, M.f_email);
    if (v == V_INBOX)
        tk_focus(&M.inbox, M.list);
    if (v == V_COMPOSE) {
        M.body_focus = false;
        tk_focus(&M.comp, M.c_to);
    }
    TEST_EVENT("MAIL_VIEW %s", v == V_ACCOUNT ? "account" : v == V_INBOX ? "inbox" : v == V_MESSAGE ? "message" : "compose");
    if (win())
        wm_invalidate(win());
}

static const char *item(void *ctx, int i, int *icon)
{
    (void)ctx;
    static char row[300];
    *icon = 2;
    const struct mail_summary *m = &M.msgs[M.nmsgs - 1 - i]; /* newest first */
    snprintf(row, sizeof row, "%s  -  %s", m->from, m->subject[0] ? m->subject : _("(no subject)"));
    return row;
}

static void refresh(void)
{
    status(false, _("Getting mail..."));
    char err[200];
    int n = mail_list(&M.acct, M.msgs, MAX_MSGS, err, sizeof err);
    if (n < 0) {
        status(true, err);
        M.nmsgs = 0;
    } else {
        M.nmsgs = n;
        char s[96];
        snprintf(s, sizeof s, n == 1 ? _("%d message") : _("%d messages"), n);
        status(false, s);
        for (int i = 0; i < n; i++)
            TEST_EVENT("MAIL_ITEM seq=%d from=\"%s\" subject=\"%s\"", M.msgs[i].seq, M.msgs[i].from, M.msgs[i].subject);
    }
    tk_list_set(M.list, M.nmsgs, item, NULL);
    tk_list_select(M.list, M.nmsgs ? 0 : -1);
}

static void open_msg(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = M.list->selected;
    if (i < 0 || i >= M.nmsgs)
        return;
    M.open = M.nmsgs - 1 - i;
    char err[200];
    status(false, _("Opening..."));
    if (mail_body(&M.acct, M.msgs[M.open].seq, M.body, sizeof M.body, err, sizeof err)) {
        status(true, err);
        return;
    }
    TEST_EVENT("MAIL_OPEN seq=%d len=%zu crc=%08x", M.msgs[M.open].seq, strlen(M.body),
               crc32_update(0, M.body, strlen(M.body)));
    status(false, "");
    show(V_MESSAGE);
}

static void save_account(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    struct mail_account a;
    memset(&a, 0, sizeof a);
    snprintf(a.email, sizeof a.email, "%s", M.f_email->text);
    snprintf(a.user, sizeof a.user, "%s", M.f_email->text);
    snprintf(a.password, sizeof a.password, "%s", M.f_pass->text);
    a.imap_port = 993;
    a.smtp_port = 465;
    char *c;
    snprintf(a.imap_host, sizeof a.imap_host, "%s", M.f_imap->text);
    if ((c = strrchr(a.imap_host, ':')))
        *c = 0, a.imap_port = atoi(c + 1);
    snprintf(a.smtp_host, sizeof a.smtp_host, "%s", M.f_smtp->text);
    if ((c = strrchr(a.smtp_host, ':')))
        *c = 0, a.smtp_port = atoi(c + 1);
    snprintf(a.connect, sizeof a.connect, "%s", M.f_connect->text);
    if (!strchr(a.email, '@') || !a.imap_host[0] || !a.smtp_host[0]) {
        status(true, _("Fill in the address and both servers."));
        wm_invalidate(win());
        return;
    }
    M.acct = a;
    if (mail_account_save(&a))
        status(true, _("Cannot save ~/.mailrc"));
    show(V_INBOX);
    refresh();
    wm_invalidate(win());
}

static void compose(const char *to, const char *subject, const char *quote)
{
    tk_set_text(M.c_to, to ? to : "");
    tk_set_text(M.c_subj, subject ? subject : "");
    M.compose[0] = 0;
    if (quote) { /* the reply quotes the message */
        str_append(M.compose, "\n\n", sizeof M.compose);
        for (const char *s = quote; *s;) {
            const char *nl = strchr(s, '\n');
            size_t l = nl ? (size_t)(nl - s) : strlen(s);
            if (strlen(M.compose) + l + 4 >= sizeof M.compose)
                break;
            str_append(M.compose, "> ", sizeof M.compose);
            strncat(M.compose, s, l);
            str_append(M.compose, "\n", sizeof M.compose);
            s = nl ? nl + 1 : s + l;
        }
    }
    show(V_COMPOSE);
    if (to && to[0]) {
        M.body_focus = true; /* a reply starts in the text */
        tk_focus(&M.comp, NULL);
    }
}

static void send(void)
{
    char err[200];
    status(false, _("Sending..."));
    if (mail_send(&M.acct, M.c_to->text, M.c_subj->text, M.compose, err, sizeof err)) {
        status(true, err);
        TEST_EVENT("MAIL_SENT ok=0");
    } else {
        status(false, _("Sent."));
        TEST_EVENT("MAIL_SENT ok=1 to=%s len=%zu crc=%08x", M.c_to->text, strlen(M.compose),
                   crc32_update(0, M.compose, strlen(M.compose)));
        show(V_INBOX);
    }
}

/* ---- drawing ------------------------------------------------------------------------- */

static void footer(struct surface *s, const char *hint)
{
    const struct theme *t = g_theme;
    int32_t fy = s->h - 26;
    draw_fill(s, rect_make(0, fy, s->w, 26), t->sidebar_bg);
    draw_hline(s, 0, fy, s->w, t->separator);
    text_draw_fit(s, FONT_SMALL, 12, fy + 6, M.status[0] ? M.status : hint, s->w - 24, M.status_err ? t->danger
                                                                                                    : t->text_dim);
}

static int32_t draw_text_block(struct surface *s, struct rect r, const char *text, uint32_t c)
{
    int32_t lh = text_height(FONT_UI) + 3, y = r.y;
    for (const char *p = text; *p && y + lh <= r.y + r.h;) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        if (l && p[l - 1] == '\r')
            l--;
        size_t fit = l ? text_fit(FONT_UI, p, l, r.w, true) : 0;
        if (l && !fit)
            fit = 1;
        text_draw_n(s, FONT_UI, r.x, y, p, fit, c);
        y += lh;
        p += fit;
        while (*p == ' ')
            p++;
        if (fit >= l)
            p = nl ? nl + 1 : p + (l - fit);
        if (*p == '\n' && fit < l)
            p++;
    }
    return y;
}

static void render(struct window *w, struct surface *s)
{
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    switch (M.view) {
    case V_ACCOUNT:
        text_draw(s, FONT_TITLE, 24, 18, _("Mail account"), t->text);
        text_draw(s, FONT_UI, 24, 50, _("IMAP and SMTP over TLS. The password is kept in ~/.mailrc (only you can read it)."),
                  t->text_dim);
        {
            static const char *const labels[] = { N_("Address"), N_("Password"), N_("IMAP server"), N_("SMTP server"),
                                                  N_("Connect to (optional)") };
            for (int i = 0; i < 5; i++)
                text_draw(s, FONT_UI, 24, 86 + i * 40, _(labels[i]), t->text);
        }
        tk_render(&M.acc, s);
        footer(s, _("Tab: next field  Enter: save"));
        break;
    case V_INBOX:
        text_draw(s, FONT_UI_BOLD, 16, 12, _("Inbox"), t->text);
        text_draw_fit(s, FONT_UI, 80, 12, M.acct.email, s->w - 96, t->text_dim);
        tk_render(&M.inbox, s);
        footer(s, _("Enter: open  Ctrl+N: new message  F5: get mail  F2: account"));
        break;
    case V_MESSAGE: {
        const struct mail_summary *m = &M.msgs[M.open];
        char l[256];
        snprintf(l, sizeof l, "%s %s", _("From:"), m->from);
        text_draw_fit(s, FONT_UI, 16, 12, l, s->w - 32, t->text);
        snprintf(l, sizeof l, "%s %s", _("Date:"), m->date);
        text_draw_fit(s, FONT_UI, 16, 32, l, s->w - 32, t->text_dim);
        text_draw_fit(s, FONT_UI_BOLD, 16, 54, m->subject, s->w - 32, t->text);
        draw_hline(s, 12, 78, s->w - 24, t->separator);
        draw_text_block(s, rect_make(16, 88, s->w - 32, s->h - 88 - 32), M.body, t->text);
        footer(s, _("Ctrl+R: reply  Escape: back to the inbox"));
        break;
    }
    case V_COMPOSE: {
        text_draw(s, FONT_UI, 16, 18, _("To:"), t->text);
        text_draw(s, FONT_UI, 16, 54, _("Subject:"), t->text);
        tk_render(&M.comp, s);
        struct rect b = rect_make(16, 88, s->w - 32, s->h - 88 - 34);
        widget_field(s, b, "", M.body_focus, false);
        if (M.body_focus)
            draw_round_frame(s, rect_inset(b, -2), 6, t->focus_ring, 255);
        int32_t y = draw_text_block(s, rect_inset(b, 8), M.compose, t->text);
        if (M.body_focus && w->focused) {
            /* the caret after the last character */
            const char *last = strrchr(M.compose, '\n');
            const char *ln = last ? last + 1 : M.compose;
            int32_t lh = text_height(FONT_UI) + 3;
            int32_t cx = b.x + 8 + MIN(text_width(FONT_UI, ln), b.w - 16);
            int32_t cy = M.compose[0] ? y - lh : b.y + 8;
            if (last && !last[1])
                cx = b.x + 8;
            draw_fill(s, rect_make(cx, cy, 2, lh - 2), t->accent);
        }
        footer(s, _("Tab: next field  Ctrl+Enter: send  Escape: discard"));
        break;
    }
    }
}

/* ---- input ------------------------------------------------------------------------------ */

static struct tk_panel *panel(void)
{
    return M.view == V_ACCOUNT ? &M.acc : M.view == V_INBOX ? &M.inbox : M.view == V_COMPOSE ? &M.comp : NULL;
}

static void key(struct window *w, const struct key_event *e)
{
    bool ctrl = (e->mods & MOD_CTRL) != 0;
    char ch = e->key == KEY_CHAR ? (char)(e->ascii | 0x20) : 0;
    M.status[0] = 0;
    if (e->key == KEY_F2) {
        show(V_ACCOUNT);
        return;
    }
    switch (M.view) {
    case V_INBOX:
        if (e->key == KEY_F5)
            refresh();
        else if (ctrl && ch == 'n')
            compose(NULL, NULL, NULL);
        else if (e->key == KEY_ESC)
            wm_request_close(w);
        else
            tk_key(&M.inbox, e);
        break;
    case V_MESSAGE:
        if (e->key == KEY_ESC) {
            show(V_INBOX);
        } else if (ctrl && ch == 'r') {
            const struct mail_summary *m = &M.msgs[M.open];
            char to[96], subj[140];
            const char *lt = strchr(m->from, '<'), *gt = lt ? strchr(lt, '>') : NULL;
            if (lt && gt && gt > lt + 1)
                snprintf(to, sizeof to, "%.*s", (int)(gt - lt - 1), lt + 1);
            else
                snprintf(to, sizeof to, "%s", m->from);
            snprintf(subj, sizeof subj, "%s%s", strncmp(m->subject, "Re: ", 4) ? "Re: " : "", m->subject);
            compose(to, subj, M.body);
        }
        break;
    case V_COMPOSE:
        if (e->key == KEY_ESC) {
            status(false, _("Message discarded."));
            show(V_INBOX);
        } else if (e->key == KEY_ENTER && ctrl) {
            send();
        } else if (e->key == KEY_TAB) {
            bool back = (e->mods & MOD_SHIFT) != 0;
            if (M.body_focus) {
                M.body_focus = false;
                tk_focus(&M.comp, back ? M.c_subj : M.c_to);
            } else if (tk_focused(&M.comp) == (back ? M.c_to : M.c_subj)) {
                M.body_focus = true;
                tk_focus(&M.comp, NULL);
            } else {
                tk_key(&M.comp, e);
            }
        } else if (M.body_focus) {
            size_t n = strlen(M.compose);
            if (e->key == KEY_ENTER && n + 1 < sizeof M.compose)
                str_append(M.compose, "\n", sizeof M.compose);
            else if (e->key == KEY_BACKSPACE && n)
                M.compose[utf8_prev(M.compose, n)] = 0;
        } else {
            tk_key(&M.comp, e);
        }
        break;
    case V_ACCOUNT:
        if (e->key == KEY_ESC && M.acct.email[0])
            show(V_INBOX);
        else
            tk_key(&M.acc, e);
        break;
    }
    wm_invalidate(w);
}

static void text(struct window *w, const char *utf8)
{
    if (M.view == V_COMPOSE && M.body_focus) {
        if (strlen(M.compose) + strlen(utf8) + 1 < sizeof M.compose)
            str_append(M.compose, utf8, sizeof M.compose);
    } else if (panel()) {
        tk_text(panel(), utf8);
    }
    wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (M.view == V_COMPOSE && m->kind == WM_MOUSE_DOWN && m->y >= 88) {
        M.body_focus = true;
        tk_focus(&M.comp, NULL);
        wm_invalidate(w);
        return;
    }
    if (panel() && tk_mouse(panel(), m))
        wm_invalidate(w);
}

static void tick(struct window *w, uint64_t now)
{
    (void)w;
    if (panel())
        tk_tick(panel(), now);
}

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    int n = panel() ? tk_a11y(panel(), out, max, 1) : 0;
    if (M.view == V_MESSAGE && n < max)
        a11y_node_set(&out[n++], A11Y_TEXT_AREA, 1, rect_make(16, 88, w->content.w - 32, w->content.h - 120),
                      M.msgs[M.open].subject, M.body, A11Y_FOCUSED);
    if (M.view == V_COMPOSE && n < max)
        a11y_node_set(&out[n++], A11Y_TEXT_AREA, 1, rect_make(16, 88, w->content.w - 32, w->content.h - 122),
                      _("Message"), M.compose, M.body_focus ? A11Y_FOCUSED : 0);
    return n;
}

static void destroyed(struct window *w)
{
    (void)w;
    M.win_id = 0;
}

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick,
                                       .a11y = a11y, .destroyed = destroyed };

static struct window *mail_open(const char *arg)
{
    struct window *w = win();
    if (!w) {
        w = wm_create(APP_OTHER, _("Mail"), 620, 440, &ops, NULL);
        if (!w)
            return NULL;
        M.win_id = w->id;
        tk_init(&M.acc, w);
        M.f_email = tk_add(&M.acc, TK_FIELD, rect_make(200, 80, 380, 28), "");
        str_copy(M.f_email->placeholder, "you@example.org", sizeof M.f_email->placeholder);
        M.f_pass = tk_add(&M.acc, TK_FIELD, rect_make(200, 120, 380, 28), "");
        M.f_pass->secret = true;
        M.f_imap = tk_add(&M.acc, TK_FIELD, rect_make(200, 160, 380, 28), "");
        str_copy(M.f_imap->placeholder, "imap.example.org:993", sizeof M.f_imap->placeholder);
        M.f_smtp = tk_add(&M.acc, TK_FIELD, rect_make(200, 200, 380, 28), "");
        str_copy(M.f_smtp->placeholder, "smtp.example.org:465", sizeof M.f_smtp->placeholder);
        M.f_connect = tk_add(&M.acc, TK_FIELD, rect_make(200, 240, 380, 28), "");
        str_copy(M.f_connect->placeholder, "the servers' address, if DNS cannot find them", sizeof M.f_connect->placeholder);
        struct tk_widget *b = tk_add(&M.acc, TK_BUTTON, rect_make(480, 290, 100, 30), _("Save"));
        b->style = BTN_PRIMARY;
        b->on_activate = save_account;
        M.f_email->on_activate = M.f_pass->on_activate = M.f_imap->on_activate = M.f_smtp->on_activate =
            M.f_connect->on_activate = save_account;
        tk_init(&M.inbox, w);
        M.list = tk_add(&M.inbox, TK_LIST, rect_make(12, 38, 596, 440 - 38 - 36), NULL);
        M.list->on_activate = open_msg;
        tk_init(&M.comp, w);
        M.c_to = tk_add(&M.comp, TK_FIELD, rect_make(90, 12, 514, 28), "");
        M.c_subj = tk_add(&M.comp, TK_FIELD, rect_make(90, 48, 514, 28), "");
        if (mail_account_load(&M.acct)) {
            show(V_INBOX);
            refresh();
        } else {
            show(V_ACCOUNT);
        }
    }
    if (arg && !strncmp(arg, "mailto:", 7) && M.acct.email[0])
        compose(arg + 7, NULL, NULL);
    wm_focus(w);
    return w;
}

int main(int argc, char **argv)
{
    i18n_init("mail");
    return app_main(APP_OTHER, "Mail", mail_open, argc, argv);
}
