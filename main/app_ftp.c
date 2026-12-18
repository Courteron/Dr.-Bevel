// FTP Server window: switch the server on, set the login, see the address to type in the PC's FTP client.
#include <stdio.h>
#include <string.h>
#include "wm.h"
#include "apps.h"
#include "net.h"
#include "ftpd.h"

bool settings_save(void);

static struct { window_t *win; widget_t *run, *auto_, *user, *pass, *status, *addr; int timer; } s_f;

static void refresh(void)
{
    char t[120];
    net_status_t ns;
    net_status(&ns);
    if (ns.state == NET_CONNECTED && ns.ip[0]) snprintf(t, sizeof(t), "Address: ftp://%s", ns.ip);
    else snprintf(t, sizeof(t), "Address: (connect to Wi-Fi first)");
    ui_set_text(s_f.addr, t);
    ui_set_text(s_f.status, ftpd_status());
}

// Takes the fields over and starts or stops the server.
static void apply(widget_t *w, int code)
{
    strlcpy(ftpd_user, ui_textfield_get(s_f.user), sizeof(ftpd_user));
    strlcpy(ftpd_pass, ui_textfield_get(s_f.pass), sizeof(ftpd_pass));
    ftpd_autostart = ui_checked(s_f.auto_);
    bool want = ui_checked(s_f.run);
    if (want && !ftpd_running()) {
        if (!ftpd_pass[0] || !ftpd_user[0]) {
            msgbox(s_f.win, "FTP Server", "Type a user name and a password first: there is no anonymous access.", MB_WARN, MB_OK);
            ui_set_checked(s_f.run, false);
        } else if (!ftpd_start(21)) {
            msgbox(s_f.win, "FTP Server", "The server could not be started.", MB_ERROR, MB_OK);
            ui_set_checked(s_f.run, false);
        }
    } else if (!want && ftpd_running()) ftpd_stop();
    settings_save();
    refresh();
}

static void tick(void *arg) { if (s_f.win && wm_valid(s_f.win)) refresh(); }
static void close_click(widget_t *b, int code) { wm_close(b->win); }
static void destroy(window_t *w)
{
    // the login typed but not applied is still kept for the next time
    strlcpy(ftpd_user, ui_textfield_get(s_f.user), sizeof(ftpd_user));
    strlcpy(ftpd_pass, ui_textfield_get(s_f.pass), sizeof(ftpd_pass));
    settings_save();
    timer_del(s_f.timer);
    s_f.win = NULL;
}

void app_ftp(const char *arg)
{
    if (s_f.win && wm_valid(s_f.win)) { wm_activate(s_f.win); return; }
    window_t *w = wm_create("FTP Server", 340, 232, WIN_DIALOG);
    w->icon = &icon16_computer;
    w->on_destroy = destroy;
    s_f.win = w;
    ui_label(w, 12, 10, 316, 28, "Reach the files of this board from a PC. FTP is not encrypted: use it on a network you trust.");
    ui_label(w, 12, 52, 80, 14, "&User name:");
    s_f.user = ui_textfield(w, 100, 48, 220, ftpd_user, 32);
    ui_label(w, 12, 80, 80, 14, "&Password:");
    s_f.pass = ui_textfield(w, 100, 76, 220, ftpd_pass, 32);
    ui_textfield_mask(s_f.pass, true);
    s_f.run = ui_checkbox(w, 12, 108, 316, "&Run the FTP server now", ftpd_running());
    s_f.run->on_action = apply;
    s_f.auto_ = ui_checkbox(w, 12, 130, 316, "Start it when &Wi-Fi is up", ftpd_autostart != 0);
    s_f.auto_->on_action = apply;
    s_f.addr = ui_label(w, 12, 158, 316, 14, "");
    s_f.status = ui_label(w, 12, 176, 316, 14, "");
    widget_t *c = ui_button(w, 250, 198, 78, 24, "Close", close_click);
    w->def_btn = c; w->cancel_btn = c;
    refresh();
    s_f.timer = timer_add(1000, true, tick, NULL);
    wm_show(w);
}
