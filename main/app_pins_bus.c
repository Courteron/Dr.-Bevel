// Pins tools: I2C, serial (UART) and SPI windows, opened from the Pins program.
// Each tool is a small window: a few fields, a few buttons and a scrolling log (a list view with one line per row).
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdarg.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "hw.h"

extern const bitmap_t icon16_computer;
void pins_i2c_tool(void);
void pins_serial_tool(void);
void pins_spi_tool(void);

// ------------------------------------------------------------------ log (a list view fed from a ring of lines)
#define LOG_N 200
#define LOG_W 92
typedef struct {
    char (*line)[LOG_W];
    int n;                      // lines stored
    bool partial;               // the last line is still being received
    widget_t *lv;
} log_t;

static void log_get(widget_t *lv, int i, lv_item_t *it)
{
    log_t *g = lv->win->user;       // every tool struct starts with a log_t
    it->text = (i >= 0 && i < g->n) ? g->line[i] : "";
}

static bool log_init(log_t *g, window_t *w, int x, int y, int ww, int hh)
{
    g->line = calloc(LOG_N, LOG_W);
    if (!g->line) return false;
    g->lv = ui_listview(w, x, y, ww, hh, log_get);
    return true;
}

static void log_newline(log_t *g)
{
    if (g->n == LOG_N) { memmove(g->line[0], g->line[1], (LOG_N - 1) * LOG_W); g->n--; }
    g->line[g->n][0] = 0;
    g->n++;
}

static void log_show(log_t *g)
{
    ui_listview_set_count(g->lv, g->n);
    ui_listview_select(g->lv, g->n - 1);
}

static void log_add(log_t *g, const char *fmt, ...)
{
    if (g->partial) g->partial = false;
    log_newline(g);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->line[g->n - 1], LOG_W, fmt, ap);
    va_end(ap);
    log_show(g);
}

// text received from a serial line: appended to the last line, '\n' starts a new one
static void log_rx(log_t *g, const uint8_t *d, int n)
{
    for (int i = 0; i < n; i++) {
        if (d[i] == '\r') continue;
        if (!g->partial) { log_newline(g); g->partial = true; }
        char *l = g->line[g->n - 1];
        int len = strlen(l);
        if (d[i] == '\n') { g->partial = false; continue; }
        if (len >= LOG_W - 2) { g->partial = false; log_newline(g); g->partial = true; l = g->line[g->n - 1]; len = 0; }
        l[len] = (d[i] >= 32 && d[i] < 127) ? d[i] : '.';
        l[len + 1] = 0;
    }
    log_show(g);
}

// "A0 01 0xFF,12" -> bytes. Returns the count, -1 if something is not hex.
static int parse_hex(const char *s, uint8_t *out, int max)
{
    int n = 0;
    while (*s) {
        while (*s == ' ' || *s == ',' || *s == ';') s++;
        if (!*s) break;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        int digits = 0;
        const char *t = s;
        while (isxdigit((unsigned char)*t)) { t++; digits++; }
        if (digits == 0 || (*t && *t != ' ' && *t != ',' && *t != ';')) return -1;
        if (digits > 2 && (digits & 1)) return -1;
        for (int i = 0; i < digits; i += 2) {
            int len = digits - i >= 2 ? 2 : 1;
            char tmp[3] = {s[i], len == 2 ? s[i + 1] : 0, 0};
            if (n >= max) return -1;
            out[n++] = (uint8_t)strtol(tmp, NULL, 16);
        }
        s = t;
    }
    return n;
}

static int field_int(widget_t *f, int def)
{
    const char *t = ui_textfield_get(f);
    if (!t || !t[0]) return def;
    char *e;
    long v = strtol(t, &e, 10);
    return e == t ? def : (int)v;
}

static const char *bus_err(int r)
{
    switch (r) {
    case -1: return "pin not usable (in use or not allowed)";
    case -2: return "bad value";
    case -3: return "already open";
    case -4: return "driver error";
    default: return "error";
    }
}

static void hexline(char *out, int n, const char *prefix, const uint8_t *d, int len)
{
    int o = snprintf(out, n, "%s", prefix);
    for (int i = 0; i < len && o < n - 4; i++) o += snprintf(out + o, n - o, "%02X ", d[i]);
}

// ================================================================ I2C
typedef struct {
    log_t log;                  // must stay first
    window_t *win;
    widget_t *sda, *scl, *khz, *open, *addr, *wr, *rlen;
} i2c_t;
static i2c_t *s_i2c;

static void i2c_update(i2c_t *t) { ui_set_text(t->open, hw_i2c_is_open() ? "&Close bus" : "&Open bus"); }

static void i2c_open_close(widget_t *b, int c)
{
    i2c_t *t = b->win->user;
    if (hw_i2c_is_open()) { hw_i2c_close(); log_add(&t->log, "I2C closed"); }
    else {
        int sda = field_int(t->sda, 14), scl = field_int(t->scl, 21), khz = field_int(t->khz, 100);
        int r = hw_i2c_open(sda, scl, khz);
        if (r) log_add(&t->log, "Open failed: %s", bus_err(r));
        else log_add(&t->log, "I2C open: SDA=GPIO%d SCL=GPIO%d %d kHz", sda, scl, khz);
    }
    i2c_update(t);
}

static void i2c_scan_cb(widget_t *b, int c)
{
    i2c_t *t = b->win->user;
    if (!hw_i2c_is_open()) { log_add(&t->log, "Open the bus first"); return; }
    uint8_t f[112];
    wm_busy(true);
    int n = hw_i2c_scan(f, sizeof(f));
    wm_busy(false);
    if (n < 0) { log_add(&t->log, "Scan failed"); return; }
    if (n == 0) { log_add(&t->log, "No device answered (pull-ups? wiring?)"); return; }
    char s[LOG_W];
    int o = snprintf(s, sizeof(s), "%d device(s):", n);
    for (int i = 0; i < n && o < LOG_W - 6; i++) o += snprintf(s + o, sizeof(s) - o, " 0x%02X", f[i]);
    log_add(&t->log, "%s", s);
}

static bool i2c_args(i2c_t *t, int *addr, uint8_t *w, int *wn, int *rn)
{
    if (!hw_i2c_is_open()) { log_add(&t->log, "Open the bus first"); return false; }
    uint8_t a[1];
    if (parse_hex(ui_textfield_get(t->addr), a, 1) != 1 || a[0] > 0x7F) { log_add(&t->log, "Address: one hex byte 00-7F"); return false; }
    *addr = a[0];
    *wn = parse_hex(ui_textfield_get(t->wr), w, 64);
    if (*wn < 0) { log_add(&t->log, "Write bytes: hex values like A0 01 (max 64)"); return false; }
    *rn = field_int(t->rlen, 1);
    if (*rn < 0 || *rn > 64) *rn = 1;
    return true;
}

static void i2c_do(widget_t *b, int mode)      // 1 write, 2 read, 3 write then read
{
    i2c_t *t = b->win->user;
    int addr, wn, rn;
    uint8_t w[64], r[64];
    if (!i2c_args(t, &addr, w, &wn, &rn)) return;
    char s[LOG_W];
    int res;
    if (mode == 1) {
        if (!wn) { log_add(&t->log, "Nothing to write"); return; }
        res = hw_i2c_write(addr, w, wn);
        if (res) log_add(&t->log, "0x%02X: no answer", addr);
        else { snprintf(s, sizeof(s), "0x%02X <- ", addr); hexline(s, sizeof(s), s, w, wn); log_add(&t->log, "%s", s); }
    } else {
        res = mode == 2 ? hw_i2c_read(addr, r, rn) : hw_i2c_write_read(addr, w, wn, r, rn);
        if (res) log_add(&t->log, "0x%02X: no answer", addr);
        else { snprintf(s, sizeof(s), "0x%02X -> ", addr); hexline(s, sizeof(s), s, r, rn); log_add(&t->log, "%s", s); }
    }
}
static void i2c_write_cb(widget_t *b, int c) { i2c_do(b, 1); }
static void i2c_read_cb(widget_t *b, int c) { i2c_do(b, 2); }
static void i2c_wr_cb(widget_t *b, int c) { i2c_do(b, 3); }
static void i2c_close_win(widget_t *b, int c) { wm_close(b->win); }

static void i2c_destroy(window_t *w)
{
    i2c_t *t = w->user;
    hw_i2c_close();
    free(t->log.line);
    s_i2c = NULL;
    free(t);
}

void pins_i2c_tool(void)
{
    if (s_i2c) { wm_activate(s_i2c->win); return; }
    i2c_t *t = calloc(1, sizeof(i2c_t));
    if (!t) return;
    window_t *w = wm_create("I2C", 460, 330, WIN_DIALOG);
    w->icon = &icon16_computer;
    w->user = t;
    t->win = w;
    ui_label(w, 10, 12, 30, 14, "SDA");  t->sda = ui_textfield(w, 40, 8, 36, "14", 3);
    ui_label(w, 86, 12, 30, 14, "SCL");  t->scl = ui_textfield(w, 116, 8, 36, "21", 3);
    ui_label(w, 162, 12, 30, 14, "kHz"); t->khz = ui_textfield(w, 192, 8, 46, "100", 4);
    t->open = ui_button(w, 250, 6, 96, 24, "&Open bus", i2c_open_close);
    ui_button(w, 352, 6, 96, 24, "&Scan", i2c_scan_cb);
    ui_label(w, 10, 44, 50, 14, "Address");  t->addr = ui_textfield(w, 62, 40, 36, "3C", 4);
    ui_label(w, 108, 44, 40, 14, "Write"); t->wr = ui_textfield(w, 148, 40, 190, "00", 40);
    ui_label(w, 346, 44, 40, 14, "Read"); t->rlen = ui_textfield(w, 384, 40, 36, "1", 2);
    ui_button(w, 10, 68, 90, 24, "&Write", i2c_write_cb);
    ui_button(w, 106, 68, 90, 24, "&Read", i2c_read_cb);
    ui_button(w, 202, 68, 130, 24, "Write, then r&ead", i2c_wr_cb);
    ui_button(w, 372, 68, 76, 24, "Close", i2c_close_win);
    if (!log_init(&t->log, w, 10, 100, 438, 220)) { wm_close(w); return; }
    w->on_destroy = i2c_destroy;
    s_i2c = t;
    i2c_update(t);
    log_add(&t->log, "Values are hex. Pull-ups: use 4.7k to 3.3V on SDA and SCL.");
    wm_show(w);
}

// ================================================================ Serial (UART)
typedef struct {
    log_t log;
    window_t *win;
    widget_t *port, *tx, *rx, *baud, *open, *input, *crlf;
    int timer, opened_port;
} ser_t;
static ser_t *s_ser;

static void ser_update(ser_t *t) { ui_set_text(t->open, t->opened_port ? "&Close port" : "&Open port"); }

static void ser_open_close(widget_t *b, int c)
{
    ser_t *t = b->win->user;
    if (t->opened_port) { hw_uart_close(t->opened_port); log_add(&t->log, "UART%d closed", t->opened_port); t->opened_port = 0; }
    else {
        int port = field_int(t->port, 1), tx = field_int(t->tx, 38), rx = field_int(t->rx, 39), baud = field_int(t->baud, 115200);
        int r = hw_uart_open(port, tx, rx, baud);
        if (r) log_add(&t->log, "Open failed: %s", r == -2 ? "port must be 1 or 2, baud 300-2000000" : bus_err(r));
        else { t->opened_port = port; log_add(&t->log, "UART%d open: TX=GPIO%d RX=GPIO%d %d baud, 8N1", port, tx, rx, baud); }
    }
    ser_update(t);
}

static void ser_send(widget_t *b, int c)
{
    ser_t *t = b->win->user;
    if (!t->opened_port) { log_add(&t->log, "Open the port first"); return; }
    char buf[132];
    snprintf(buf, sizeof(buf), "%s", ui_textfield_get(t->input));
    int n = strlen(buf);
    if (ui_checked(t->crlf) && n < (int)sizeof(buf) - 3) { buf[n++] = '\r'; buf[n++] = '\n'; }
    hw_uart_write(t->opened_port, (uint8_t *)buf, n);
    log_add(&t->log, "> %s", ui_textfield_get(t->input));
    ui_textfield_set(t->input, "");
    ui_focus(t->input);
}

static void ser_tick(void *arg)
{
    ser_t *t = s_ser;
    if (!t || !t->opened_port) return;
    uint8_t buf[200];
    int n = hw_uart_read(t->opened_port, buf, sizeof(buf), 0);
    if (n > 0) log_rx(&t->log, buf, n);
}

static void ser_clear(widget_t *b, int c)
{
    ser_t *t = b->win->user;
    t->log.n = 0; t->log.partial = false;
    log_show(&t->log);
}
static void ser_close_win(widget_t *b, int c) { wm_close(b->win); }

static void ser_destroy(window_t *w)
{
    ser_t *t = w->user;
    timer_del(t->timer);
    if (t->opened_port) hw_uart_close(t->opened_port);
    free(t->log.line);
    s_ser = NULL;
    free(t);
}

void pins_serial_tool(void)
{
    if (s_ser) { wm_activate(s_ser->win); return; }
    ser_t *t = calloc(1, sizeof(ser_t));
    if (!t) return;
    window_t *w = wm_create("Serial", 480, 330, WIN_DIALOG);
    w->icon = &icon16_computer;
    w->user = t;
    t->win = w;
    ui_label(w, 10, 12, 30, 14, "UART"); t->port = ui_textfield(w, 44, 8, 24, "1", 1);
    ui_label(w, 78, 12, 24, 14, "TX");   t->tx = ui_textfield(w, 100, 8, 36, "38", 3);
    ui_label(w, 146, 12, 24, 14, "RX");  t->rx = ui_textfield(w, 168, 8, 36, "39", 3);
    ui_label(w, 214, 12, 34, 14, "Baud"); t->baud = ui_textfield(w, 250, 8, 70, "115200", 7);
    t->open = ui_button(w, 330, 6, 138, 24, "&Open port", ser_open_close);
    if (!log_init(&t->log, w, 10, 38, 458, 226)) { wm_close(w); return; }
    t->input = ui_textfield(w, 10, 272, 300, "", 120);
    ui_button(w, 318, 270, 70, 24, "&Send", ser_send);
    t->crlf = ui_checkbox(w, 396, 274, 80, "CR+LF", true);
    ui_button(w, 330, 298, 70, 24, "C&lear", ser_clear);
    ui_button(w, 408, 298, 60, 24, "Close", ser_close_win);
    w->on_destroy = ser_destroy;
    s_ser = t;
    t->timer = timer_add(100, true, ser_tick, NULL);
    ser_update(t);
    log_add(&t->log, "UART 1 or 2. Crossed wires: this TX to the other RX. Common ground.");
    wm_show(w);
}

// ================================================================ SPI
typedef struct {
    log_t log;
    window_t *win;
    widget_t *sck, *mosi, *miso, *cs, *khz, *mode, *open, *data;
} spi_t;
static spi_t *s_spi;

static void spi_update(spi_t *t) { ui_set_text(t->open, hw_spi_is_open() ? "&Close bus" : "&Open bus"); }

static void spi_open_close(widget_t *b, int c)
{
    spi_t *t = b->win->user;
    if (hw_spi_is_open()) { hw_spi_close(); log_add(&t->log, "SPI closed"); }
    else {
        int sck = field_int(t->sck, 40), mosi = field_int(t->mosi, 41), miso = field_int(t->miso, 42), cs = field_int(t->cs, 2);
        int khz = field_int(t->khz, 1000), mode = field_int(t->mode, 0);
        int r = hw_spi_open(sck, mosi, miso, cs, khz, mode);
        if (r) log_add(&t->log, "Open failed: %s", r == -2 ? "speed 1-40000 kHz, mode 0-3" : bus_err(r));
        else log_add(&t->log, "SPI open: SCK=%d MOSI=%d MISO=%d CS=%d, %d kHz, mode %d", sck, mosi, miso, cs, khz, mode);
    }
    spi_update(t);
}

static void spi_go(widget_t *b, int c)
{
    spi_t *t = b->win->user;
    if (!hw_spi_is_open()) { log_add(&t->log, "Open the bus first"); return; }
    uint8_t tx[64], rx[64];
    int n = parse_hex(ui_textfield_get(t->data), tx, sizeof(tx));
    if (n < 1) { log_add(&t->log, "Bytes to send: hex values like 9F 00 00 (max 64)"); return; }
    if (hw_spi_transfer(tx, rx, n)) { log_add(&t->log, "Transfer failed"); return; }
    char s[LOG_W];
    hexline(s, sizeof(s), "TX ", tx, n);
    log_add(&t->log, "%s", s);
    hexline(s, sizeof(s), "RX ", rx, n);
    log_add(&t->log, "%s", s);
}
static void spi_close_win(widget_t *b, int c) { wm_close(b->win); }

static void spi_destroy(window_t *w)
{
    spi_t *t = w->user;
    hw_spi_close();
    free(t->log.line);
    s_spi = NULL;
    free(t);
}

void pins_spi_tool(void)
{
    if (s_spi) { wm_activate(s_spi->win); return; }
    spi_t *t = calloc(1, sizeof(spi_t));
    if (!t) return;
    window_t *w = wm_create("SPI", 480, 330, WIN_DIALOG);
    w->icon = &icon16_computer;
    w->user = t;
    t->win = w;
    ui_label(w, 10, 12, 30, 14, "SCK");  t->sck = ui_textfield(w, 40, 8, 34, "40", 3);
    ui_label(w, 82, 12, 40, 14, "MOSI"); t->mosi = ui_textfield(w, 124, 8, 34, "41", 3);
    ui_label(w, 166, 12, 38, 14, "MISO"); t->miso = ui_textfield(w, 206, 8, 34, "42", 3);
    ui_label(w, 248, 12, 24, 14, "CS");  t->cs = ui_textfield(w, 274, 8, 34, "2", 3);
    ui_label(w, 10, 44, 30, 14, "kHz"); t->khz = ui_textfield(w, 40, 40, 56, "1000", 5);
    ui_label(w, 106, 44, 40, 14, "Mode"); t->mode = ui_textfield(w, 146, 40, 24, "0", 1);
    t->open = ui_button(w, 330, 6, 138, 24, "&Open bus", spi_open_close);
    ui_label(w, 10, 76, 90, 14, "Send (hex)"); t->data = ui_textfield(w, 90, 72, 280, "9F 00 00 00", 60);
    ui_button(w, 380, 70, 88, 24, "&Transfer", spi_go);
    if (!log_init(&t->log, w, 10, 102, 458, 190)) { wm_close(w); return; }
    ui_button(w, 408, 298, 60, 24, "Close", spi_close_win);
    w->on_destroy = spi_destroy;
    s_spi = t;
    spi_update(t);
    log_add(&t->log, "CS is driven by the system when it is a pin number; -1 = you handle it.");
    wm_show(w);
}
