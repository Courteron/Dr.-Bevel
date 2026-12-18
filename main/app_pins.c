// Pins: control the free GPIO pins and the external SD card by hand.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "hw.h"

extern const bitmap_t icon16_computer;
void pins_i2c_tool(void);
void pins_serial_tool(void);
void pins_spi_tool(void);

typedef struct {
    window_t *win;
    widget_t *list, *status, *sd_label;
    int timer;
} pins_t;

static pins_t *s_p;

static const char *const s_mode_name[HW_MODE_COUNT] = {"Input", "Input +pull-up", "Input +pull-down", "Output", "PWM", "Analog (ADC)"};

static int sel_pin(pins_t *p)
{
    int i = ui_listview_sel(p->list);
    return (i >= 0 && i < hw_pin_count()) ? hw_pin_at(i) : -1;
}

static void pins_get(widget_t *lv, int i, lv_item_t *it)
{
    static char b_pin[4][24], b_mode[4][24], b_val[4][32], b_note[4][24];
    static int rot;
    int k = rot++ & 3;
    int pin = hw_pin_at(i);
    snprintf(b_pin[k], sizeof(b_pin[k]), "GPIO %d", pin);
    int m = hw_pin_mode(pin);
    bool usable = hw_pin_usable(pin);
    snprintf(b_mode[k], sizeof(b_mode[k]), "%s", !usable ? "(in use)" : m < 0 ? "-" : s_mode_name[m]);
    b_val[k][0] = 0;
    if (usable && m >= 0) {
        if (m == HW_ADC) { int v = hw_gpio_analog(pin); snprintf(b_val[k], sizeof(b_val[k]), "%d  (%d mV)", v, v * 3100 / 4095); }
        else if (m == HW_PWM) {
            int f, d;
            if (hw_pwm_info(pin, &f, &d)) snprintf(b_val[k], sizeof(b_val[k]), "%d Hz, %d.%d %%", f, d / 10, d % 10);
            else snprintf(b_val[k], sizeof(b_val[k]), "off");
        } else snprintf(b_val[k], sizeof(b_val[k]), "%s", hw_gpio_read(pin) ? "HIGH" : "low");
    }
    const char *n = hw_pin_note(pin);
    snprintf(b_note[k], sizeof(b_note[k]), "%s", n ? n : (hw_pin_adc(pin) ? "ADC" : ""));
    it->text = b_pin[k];
    it->col[0] = b_mode[k];
    it->col[1] = b_val[k];
    it->col[2] = b_note[k];
}

static void refresh_sd(pins_t *p)
{
    char t[96];
    int tot, fr;
    if (hw_sd_info(&tot, &fr)) snprintf(t, sizeof(t), "SD card: mounted at /sd, %d MB total, %d MB free", tot, fr);
    else snprintf(t, sizeof(t), "SD card: not mounted  (MOSI %d, MISO %d, SCK %d, CS %d)", HW_SD_MOSI, HW_SD_MISO, HW_SD_SCK, HW_SD_CS);
    ui_set_text(p->sd_label, t);
}

static void say(pins_t *p, const char *s) { ui_set_text(p->status, s); }

static void tick(void *arg)
{
    if (!s_p) return;
    ui_invalidate(s_p->list);
    refresh_sd(s_p);
}

static void b_mode(widget_t *b, int code)
{
    pins_t *p = b->win->user;
    int pin = sel_pin(p);
    if (pin < 0 || !hw_pin_usable(pin)) { say(p, "Select a free pin first"); return; }
    int m = hw_pin_mode(pin);
    for (int tries = 0; tries < HW_MODE_COUNT; tries++) {
        m = (m + 1) % HW_MODE_COUNT;
        if (m == HW_ADC && !hw_pin_adc(pin)) continue;
        break;
    }
    if (m == HW_PWM) { int r = hw_gpio_mode(pin, HW_PWM); (void)r; }    // the next "PWM..." sets frequency and duty
    else hw_gpio_mode(pin, m);
    char t[64];
    snprintf(t, sizeof(t), "GPIO %d: %s", pin, s_mode_name[m]);
    say(p, t);
    ui_invalidate(p->list);
}

static void b_toggle(widget_t *b, int code)
{
    pins_t *p = b->win->user;
    int pin = sel_pin(p);
    if (pin < 0 || !hw_pin_usable(pin)) { say(p, "Select a free pin first"); return; }
    int m = hw_pin_mode(pin);
    if (m != HW_OUT) { say(p, "Set the pin to Output first (Mode button)"); return; }
    int lvl = hw_gpio_read(pin);
    hw_gpio_write(pin, lvl ? 0 : 1);
    ui_invalidate(p->list);
}

static void b_pwm(widget_t *b, int code)
{
    pins_t *p = b->win->user;
    int pin = sel_pin(p);
    if (pin < 0 || !hw_pin_usable(pin)) { say(p, "Select a free pin first"); return; }
    int f = 1000, d = 500;
    hw_pwm_info(pin, &f, &d);
    char buf[32];
    snprintf(buf, sizeof(buf), "%d,%d", f, d / 10);
    if (!inputbox(p->win, "PWM", "Frequency in Hz (1-40000), duty in % : e.g. 1000,50", buf, sizeof(buf))) return;
    int nf = 0, nd = 0;
    if (sscanf(buf, "%d%*[ ,;/]%d", &nf, &nd) != 2 || nf < 1 || nf > 40000 || nd < 0 || nd > 100) {
        msgbox(p->win, "PWM", "Type two numbers: frequency (1-40000) and duty (0-100), for example 1000,50", MB_WARN, MB_OK);
        return;
    }
    int r = hw_gpio_pwm(pin, nf, nd * 10);
    if (r) { char t[64]; snprintf(t, sizeof(t), "PWM failed (%d): at most 8 pins can use PWM", r); say(p, t); }
    else say(p, "PWM running");
    ui_invalidate(p->list);
}

static void b_sd(widget_t *b, int code)
{
    pins_t *p = b->win->user;
    if (hw_sd_mounted()) { hw_sd_unmount(); say(p, "SD card unmounted: you can remove it"); }
    else {
        wm_busy(true);
        int r = hw_sd_mount();
        wm_busy(false);
        if (r == 0) say(p, "SD card mounted at /sd");
        else say(p, r == -3 ? "No SD card answered: check the wiring and the card" : r == -4 ? "The card is not formatted as FAT32" : "SD bus error");
    }
    refresh_sd(p);
    ui_invalidate(p->list);
}

static void b_i2c(widget_t *b, int code) { pins_i2c_tool(); }
static void b_serial(widget_t *b, int code) { pins_serial_tool(); }
static void b_spi(widget_t *b, int code) { pins_spi_tool(); }
static void b_close(widget_t *b, int code) { wm_close(b->win); }

static void pins_destroy(window_t *w)
{
    pins_t *p = w->user;
    timer_del(p->timer);
    s_p = NULL;
    free(p);
}

void app_pins(const char *arg)
{
    if (s_p) { wm_activate(s_p->win); return; }
    pins_t *p = calloc(1, sizeof(pins_t));
    if (!p) return;
    window_t *w = wm_create("Pins", 470, 396, WIN_DIALOG);
    w->icon = &icon16_computer;
    w->user = p;
    p->win = w;
    ui_label(w, 10, 6, 450, 14, "Free pins of the board (&list):");
    p->list = ui_listview(w, 10, 22, 448, 236, pins_get);
    static const char *const titles[] = {"Pin", "Function", "Value", "Note"};
    static const int widths[] = {70, 120, 130, 110};
    ui_listview_columns(p->list, 4, titles, widths);
    ui_listview_set_count(p->list, hw_pin_count());
    ui_listview_select(p->list, 0);
    ui_button(w, 10, 264, 96, 24, "&Mode >", b_mode);
    ui_button(w, 112, 264, 96, 24, "&Toggle", b_toggle);
    ui_button(w, 214, 264, 96, 24, "&PWM...", b_pwm);
    ui_label(w, 322, 270, 140, 14, "Buses on free pins:");
    ui_button(w, 10, 294, 96, 24, "&I2C...", b_i2c);
    ui_button(w, 112, 294, 96, 24, "S&erial...", b_serial);
    ui_button(w, 214, 294, 96, 24, "S&PI...", b_spi);
    p->sd_label = ui_label(w, 10, 328, 450, 14, "");
    ui_button(w, 10, 346, 140, 24, "&SD card on/off", b_sd);
    widget_t *c = ui_button(w, 382, 346, 76, 24, "Close", b_close);
    w->cancel_btn = c;
    p->status = ui_label(w, 160, 352, 214, 14, "Mode: Input / Pull-up / Pull-down / Output / PWM / ADC");
    w->on_destroy = pins_destroy;
    s_p = p;
    refresh_sd(p);
    p->timer = timer_add(300, true, tick, NULL);
    w->focus = p->list;
    wm_show(w);
}
