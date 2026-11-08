/* Login (1.3): the login screen. The display server starts it (as the
 * unprivileged uid 65534) whenever no session runs. It lists nothing
 * secret: the account names come from SYS_ACCOUNT list. The password goes
 * to the server, which asks the kernel (SYS_AUTH login: Argon2id, rate
 * limited, audited) and starts the session's apps as that user.
 *
 * On a system where no account can log in yet (first boot) it asks for
 * the first account instead: a name and the password twice; that account
 * is an administrator (it may use sudo). */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "apps/app_util.h"
#include "lib.h"
#include <aurora.h>
#include <stdio.h>
#include <string.h>

static struct {
    struct tk_panel panel;
    struct tk_widget *title, *hint, *user, *pass, *again, *go, *status, *power;
    bool create, busy;
} L;

static void set_status(const char *text, bool error)
{
    tk_set_text(L.status, text);
    L.status->style = error ? 4 : 1;
    wm_invalidate(L.panel.win);
}

static void done(const struct m_login_result *r)
{
    L.busy = false;
    L.go->enabled = true;
    aurora_test_event("LOGIN_RESULT ok=%d err=%d user=%s", r->ok, r->err, L.user->text);
    if (r->ok) {
        tk_set_text(L.pass, "");
        if (L.again)
            tk_set_text(L.again, "");
        wm_request_close(L.panel.win); /* the session starts; the server restarts us at log out */
        return;
    }
    tk_set_text(L.pass, "");
    if (L.again)
        tk_set_text(L.again, "");
    set_status(r->message[0] ? r->message : "Login failed.", true);
    tk_focus(&L.panel, L.pass);
}

static void submit(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    if (L.busy)
        return;
    if (!L.user->text[0]) {
        set_status("Enter a user name.", true);
        tk_focus(&L.panel, L.user);
        return;
    }
    if (!L.pass->text[0]) {
        set_status("Enter the password.", true);
        tk_focus(&L.panel, L.pass);
        return;
    }
    if (L.create && strcmp(L.pass->text, L.again->text)) {
        tk_set_text(L.pass, "");
        tk_set_text(L.again, "");
        set_status("The passwords differ. Type them again.", true);
        tk_focus(&L.panel, L.pass);
        return;
    }
    L.busy = true;
    L.go->enabled = false;
    set_status(L.create ? "Creating the account..." : "Checking the password...", false);
    aurora_test_event("LOGIN_SUBMIT user=%s create=%d", L.user->text, L.create ? 1 : 0);
    ui_login(L.user->text, L.pass->text, L.create, done);
}

static void next_field(struct tk_widget *w, void *ctx)
{
    (void)ctx;
    if (w == L.user)
        tk_focus(&L.panel, L.pass);
    else if (w == L.pass && L.create)
        tk_focus(&L.panel, L.again);
    else
        submit(w, NULL);
    wm_invalidate(L.panel.win);
}

static void power_off(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    ui_power(2);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    draw_fill(s, rect_make(0, 0, s->w, s->h), g_theme->win_bg);
    tk_render(&L.panel, s);
}

static void key(struct window *w, const struct key_event *e)
{
    if (tk_key(&L.panel, e))
        wm_invalidate(w);
}

static void text(struct window *w, const char *utf8)
{
    if (tk_text(&L.panel, utf8))
        wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (tk_mouse(&L.panel, m))
        wm_invalidate(w);
}

static void tick(struct window *w, uint64_t now)
{
    (void)w;
    tk_tick(&L.panel, now);
}

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick };

static struct window *login_open(const char *arg)
{
    (void)arg;
    if (L.panel.win)
        return L.panel.win;
    struct aurora_account a[32];
    int n = aurora_account_list(a, 32);
    const char *first = "";
    for (int i = 0; i < n && i < 32; i++)
        if (a[i].uid != 0 && !(a[i].flags & AURORA_ACCT_LOCKED)) {
            first = a[i].name;
            break;
        }
    L.create = !first[0];
    int32_t h = L.create ? 300 : 260;
    struct window *w = wm_create_ex(APP_OTHER, "Log In", 440, h, WINF_DIALOG, 0, 0, 0, 0, &ops, NULL); /* centred */
    if (!w)
        return NULL;
    tk_init(&L.panel, w);
    L.title = tk_add(&L.panel, TK_LABEL, rect_make(28, 20, 384, 28), L.create ? "Welcome to Aurora" : "Aurora");
    L.title->style = 3;
    L.hint = tk_add(&L.panel, TK_LABEL, rect_make(28, 52, 384, 22),
                    L.create ? "Create the first account. It can administer this computer."
                             : "Log in with your user name and password.");
    L.hint->style = 1;
    int32_t y = 86;
    tk_add(&L.panel, TK_LABEL, rect_make(28, y + 4, 110, 22), "User name");
    L.user = tk_add(&L.panel, TK_FIELD, rect_make(140, y, 272, 28), first);
    L.user->on_activate = next_field;
    y += 40;
    tk_add(&L.panel, TK_LABEL, rect_make(28, y + 4, 110, 22), "Password");
    L.pass = tk_add(&L.panel, TK_FIELD, rect_make(140, y, 272, 28), "");
    L.pass->secret = true;
    L.pass->on_activate = next_field;
    y += 40;
    L.again = NULL;
    if (L.create) {
        tk_add(&L.panel, TK_LABEL, rect_make(28, y + 4, 110, 22), "Repeat");
        L.again = tk_add(&L.panel, TK_FIELD, rect_make(140, y, 272, 28), "");
        L.again->secret = true;
        L.again->on_activate = next_field;
        y += 40;
    }
    L.status = tk_add(&L.panel, TK_LABEL, rect_make(28, y + 4, 384, 22), "");
    L.status->style = 1;
    y += 36;
    L.power = tk_add(&L.panel, TK_BUTTON, rect_make(28, y, 120, 30), "Shut Down");
    L.power->on_activate = power_off;
    L.go = tk_add(&L.panel, TK_BUTTON, rect_make(272, y, 140, 30), L.create ? "Create Account" : "Log In");
    L.go->style = BTN_PRIMARY;
    L.go->on_activate = submit;
    tk_focus(&L.panel, first[0] ? L.pass : L.user);
    aurora_test_event("LOGIN_SCREEN mode=%s users=%d first=%s", L.create ? "create" : "login", n, first[0] ? first : "-");
    return w;
}

int main(int argc, char **argv) { return app_main(APP_OTHER, "Login", login_open, argc, argv); }
