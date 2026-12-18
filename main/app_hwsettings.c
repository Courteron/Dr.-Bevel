// Settings > Hardware: which screen to start on, the analog joystick, and the USB drive.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_system.h"
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "display.h"
#include "joystick.h"
#include "usb_storage.h"

extern const bitmap_t icon16_settings;
bool settings_save(void);

typedef struct {
    window_t *win;
    widget_t *r_vga, *r_lcd, *c_joy, *speed, *c_ix, *c_iy, *l_joy, *l_usb;
    int timer;
} hw_t;
static hw_t *s_h;

static void refresh(hw_t *h)
{
    char t[120];
    ui_set_text(h->l_joy, joystick_status());
    if (usb_storage_mounted()) {
        uint64_t tot, fr;
        char a[20] = "?";
        if (fs_df(USB_ROOT, &tot, &fr)) os_fmt_size(a, sizeof(a), fr);
        snprintf(t, sizeof(t), "Mounted at /usb%s%s, %s free", usb_storage_name()[0] ? ": " : "", usb_storage_name(), a);
    } else snprintf(t, sizeof(t), "%s", usb_storage_present() ? "A USB device is attached but not readable (FAT32?)" : "No USB drive");
    ui_set_text(h->l_usb, t);
}

static void tick(void *arg) { if (s_h) refresh(s_h); }

static void b_recentre(widget_t *b, int c)
{
    hw_t *h = b->win->user;
    if (!joystick_running()) { msgbox(h->win, "Joystick", "Turn the joystick on first (check the box, then OK).", MB_INFO, MB_OK); return; }
    joystick_recalibrate();
    refresh(h);
}

static void b_eject(widget_t *b, int c)
{
    hw_t *h = b->win->user;
    if (!usb_storage_eject()) msgbox(h->win, "USB drive", "There is no mounted USB drive.", MB_INFO, MB_OK);
    else msgbox(h->win, "USB drive", "You can now unplug the USB drive.", MB_INFO, MB_OK);
    refresh(h);
}

static void b_ok(widget_t *b, int c)
{
    hw_t *h = b->win->user;
    joy_cfg.enabled = ui_checked(h->c_joy);
    joy_cfg.speed = ui_slider_get(h->speed);
    joy_cfg.inv_x = ui_checked(h->c_ix);
    joy_cfg.inv_y = ui_checked(h->c_iy);
    if (!joystick_apply()) {
        msgbox(h->win, "Joystick", joystick_status(), MB_WARN, MB_OK);
        ui_set_checked(h->c_joy, false);
        refresh(h);
        return;
    }
    if (!settings_save()) msgbox(h->win, "Settings", "The settings are in use but could not be saved to the drive.", MB_WARN, MB_OK);
    disp_kind_t want = ui_radio_selected(h->win, 1) == 1 ? DISP_ST7796 : DISP_VGA;
    if (want != display_saved()) {
        if (!display_set_saved(want)) { msgbox(h->win, "Screen", "The choice could not be stored.", MB_ERROR, MB_OK); return; }
        if (msgbox(h->win, "Screen", want == DISP_ST7796 ? "The SPI screen will be used from the next start. Restart now?\n(If it stays dark: press BOOT once within 15 s of power-up to return to VGA.)"
                                                          : "The VGA monitor will be used from the next start. Restart now?",
                   MB_ASK, MB_YESNO) == ID_YES) {
            esp_restart();
        }
    }
    wm_close(h->win);
}

static void b_cancel(widget_t *b, int c) { wm_close(b->win); }

static void hw_destroy(window_t *w)
{
    hw_t *h = w->user;
    timer_del(h->timer);
    s_h = NULL;
    free(h);
}

void app_hwsettings(const char *arg)
{
    if (s_h) { wm_activate(s_h->win); return; }
    hw_t *h = calloc(1, sizeof(hw_t));
    if (!h) return;
    window_t *w = wm_create("Hardware", 400, 266, WIN_DIALOG);
    w->icon = &icon16_settings;
    w->user = h;
    h->win = w;

    char t[100];
    ui_groupbox(w, 10, 4, 380, 76, "Screen used at start-up");
    h->r_vga = ui_radio(w, 22, 22, 340, "&VGA monitor (640 x 480)", 1, display_saved() == DISP_VGA);
    h->r_lcd = ui_radio(w, 22, 40, 340, "SPI screen 480 x 320 (ST7796S)", 1, display_saved() == DISP_ST7796);
    snprintf(t, sizeof(t), "In use now: %s. Takes effect at the next start.", display_kind() == DISP_ST7796 ? "SPI screen" : "VGA");
    ui_label(w, 22, 60, 360, 14, t);

    ui_groupbox(w, 10, 84, 380, 96, "Mouse from an analog joystick");
    h->c_joy = ui_checkbox(w, 22, 100, 350, "Move the pointer with the &joystick (GPIO 1, 2, 8, 9)", joy_cfg.enabled);
    ui_label(w, 22, 122, 44, 14, "Speed:");
    h->speed = ui_slider(w, 66, 118, 120, 1, 10, joy_cfg.speed);
    h->c_ix = ui_checkbox(w, 200, 118, 80, "Flip &X", joy_cfg.inv_x);
    h->c_iy = ui_checkbox(w, 290, 118, 90, "Flip &Y", joy_cfg.inv_y);
    h->l_joy = ui_label(w, 22, 142, 250, 28, "");
    ui_button(w, 290, 142, 90, 24, "&Re-centre", b_recentre);

    ui_groupbox(w, 10, 184, 380, 44, "USB drive");
    h->l_usb = ui_label(w, 22, 204, 270, 14, "");
    ui_button(w, 300, 198, 80, 24, "&Eject", b_eject);

    widget_t *ok = ui_button(w, 228, 236, 78, 24, "OK", b_ok);
    widget_t *ca = ui_button(w, 312, 236, 78, 24, "Cancel", b_cancel);
    w->def_btn = ok; w->cancel_btn = ca;
    w->on_destroy = hw_destroy;
    s_h = h;
    refresh(h);
    h->timer = timer_add(500, true, tick, NULL);
    wm_show(w);
}
