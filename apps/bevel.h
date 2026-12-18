// Bevel OS application interface. An app needs only this header.
//
//   #include "bevel.h"
//   int app_main(const bevel_api_t *os, const char *arg) { ... }
//
// Build with tools/build_apps.sh, which produces Apps/<name>.elf for the drive. The app runs in
// its own task. It draws into its window's canvas with the calls below and receives input
// through os->event(). All coordinates are canvas pixels; colours are RGB222 (see BV_RGB).
#pragma once
#include <stdint.h>

#define BEVEL_API_VERSION 4
#define BV_RGB(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))  // each 0..3

enum { BV_NONE = 0, BV_KEY_DOWN, BV_KEY_UP, BV_MOUSE_DOWN, BV_MOUSE_UP, BV_MOUSE_MOVE, BV_CLOSE };
enum { BV_FONT_UI = 0, BV_FONT_BOLD = 1, BV_FONT_MONO = 2 };
enum { BV_MOD_CTRL = 1, BV_MOD_SHIFT = 2, BV_MOD_ALT = 4 };
// key codes are USB HID usages
enum { BV_K_A = 0x04, BV_K_D = 0x07, BV_K_L = 0x0F, BV_K_M = 0x10, BV_K_N = 0x11, BV_K_P = 0x13, BV_K_R = 0x15, BV_K_S = 0x16, BV_K_W = 0x1A,
       BV_K_ENTER = 0x28, BV_K_ESC = 0x29, BV_K_SPACE = 0x2C,
       BV_K_RIGHT = 0x4F, BV_K_LEFT = 0x50, BV_K_DOWN = 0x51, BV_K_UP = 0x52 };
enum { BV_MB_OK = 1, BV_MB_YESNO = 3, BV_ID_OK = 1, BV_ID_YES = 3, BV_ID_NO = 4 };

// ---- API version 2: pins, SD card, network (check os->version >= 2 before using them) ----
// Pin modes for gpio_mode()
enum { BV_PIN_IN = 0, BV_PIN_IN_PULLUP, BV_PIN_IN_PULLDOWN, BV_PIN_OUT, BV_PIN_PWM, BV_PIN_ADC };
// Return value of net_status()
enum { BV_NET_OFF = 0, BV_NET_CONNECTING = 1, BV_NET_CONNECTED = 2 };
// Errors returned by the functions below (negative values)
enum { BV_E_NOTREADY = -1, BV_E_FAILED = -2, BV_E_TOOBIG = -3, BV_E_NOMEM = -5, BV_E_BADARG = -22 };

typedef struct {
    uint8_t type;       // BV_*
    uint8_t key;        // HID usage (key events)
    char ch;            // printable character, or 0
    uint8_t mods;       // BV_MOD_*
    uint8_t button;     // 1 left, 2 right, 4 middle
    uint8_t repeat;     // key auto-repeat
    int16_t x, y;       // mouse position in the canvas
} bv_event_t;

typedef struct bevel_api {
    uint32_t version;
    // window: one per app, with a canvas of w x h pixels
    int  (*win_open)(const char *title, int w, int h);          // 0 on success
    void (*win_title)(const char *title);
    // input: waits up to timeout_ms (0 = poll, -1 = forever). Returns 1 and fills ev, or 0.
    int  (*event)(bv_event_t *ev, int timeout_ms);
    // drawing (into the canvas; call flush to show it)
    void (*clear)(int color);
    void (*fill)(int x, int y, int w, int h, int color);
    void (*frame)(int x, int y, int w, int h, int color);
    void (*pixel)(int x, int y, int color);
    void (*line)(int x0, int y0, int x1, int y1, int color);
    int  (*text)(int x, int y, const char *s, int font, int color);  // returns the width drawn
    int  (*text_width)(const char *s, int font);
    void (*blit)(int x, int y, int w, int h, const uint8_t *pixels); // 0xFF = transparent
    void (*bevel)(int x, int y, int w, int h, int raised);
    void (*flush)(void);
    void (*flush_rect)(int x, int y, int w, int h);
    // files (paths are relative to the drive root, e.g. "/Documents/score.txt")
    int  (*file_read)(const char *path, void *buf, int max);     // bytes read, or -1
    int  (*file_write)(const char *path, const void *buf, int len); // 0 on success
    // time and misc
    uint32_t (*ticks_ms)(void);
    void (*sleep_ms)(int ms);
    uint32_t (*random)(void);
    void *(*alloc)(int bytes);                                   // freed automatically when the app ends
    void (*free)(void *p);
    int  (*msgbox)(const char *title, const char *text, int buttons);
    void (*log)(const char *text);                               // to the serial console
    // direct access to the canvas: w x h bytes, one RGB222 pixel each, row stride = w
    uint8_t *(*canvas)(int *w, int *h);

    // ===== API version 2 (new entries are only ever added at the end, so version 1 programs still run) =====
    // --- pins. Only the pins listed by gpio_usable() can be used (see docs/API-APPS.md). ---
    int  (*gpio_usable)(int pin);                         // 1 if the pin is free for apps right now
    int  (*gpio_mode)(int pin, int mode);                 // BV_PIN_*; 0 on success, negative on error
    int  (*gpio_write)(int pin, int level);               // pin must be in BV_PIN_OUT mode; 0 / 1
    int  (*gpio_read)(int pin);                           // 0 or 1; negative on error (works on inputs and outputs)
    int  (*gpio_pwm)(int pin, int freq_hz, int duty_permille); // 1..40000 Hz, duty 0..1000; sets the mode itself
    int  (*gpio_analog)(int pin);                         // BV_PIN_ADC mode, pins 1,2,8,9,10: 0..4095
    // --- external SD card (SPI). Files are then reachable as /sd/... with file_read, file_write and fopen. ---
    int  (*sd_mount)(void);                               // 0 on success, negative: no card / not FAT
    void (*sd_unmount)(void);
    int  (*sd_status)(int *mb_total, int *mb_free);       // 1 if mounted (sizes filled in), else 0
    int  (*sd_list)(const char *dir, char *out, int max); // "/sd/..." (and, from version 4, "/usb/...") names separated by '\n', folders end with '/'; returns count or <0
    // --- internet. The user joins Wi-Fi in the Network program; the app only uses it. ---
    int  (*net_status)(char *ssid, int ssid_n, char *ip, int ip_n);   // BV_NET_*; ssid / ip may be NULL
    int  (*net_get)(const char *url, void *buf, int max, int *http_status); // http:// or https:// GET into buf (NUL ended); returns bytes or <0
    int  (*sock_open)(const char *host, int port, int timeout_ms);     // TCP; returns a handle >= 1 or <0
    int  (*sock_send)(int sock, const void *buf, int len);             // bytes sent or <0
    int  (*sock_recv)(int sock, void *buf, int max, int timeout_ms);   // bytes read, 0 on timeout, <0 closed / error
    void (*sock_close)(int sock);

    // ===== API version 3: I2C, serial (UART) and SPI on free pins (check os->version >= 3) =====
    // Pins must satisfy gpio_usable(); while a bus is open its pins are no longer usable as GPIO.
    // Everything an app opens is closed automatically when it ends.
    int  (*i2c_open)(int sda, int scl, int khz);                 // 0 ok; -1 pin not usable, -2 bad speed, -3 already open, -4 driver error
    void (*i2c_close)(void);
    int  (*i2c_scan)(uint8_t *found, int max);                   // 7-bit addresses 0x08..0x77 that answer; returns the count (<0 error)
    int  (*i2c_write)(int addr, const void *data, int len);      // 0 ok, <0 no acknowledge / error
    int  (*i2c_read)(int addr, void *data, int len);
    int  (*i2c_write_read)(int addr, const void *w, int wlen, void *r, int rlen);
    int  (*uart_open)(int port, int tx, int rx, int baud);       // port 1 or 2, 8N1; tx or rx may be -1
    void (*uart_close)(int port);
    int  (*uart_write)(int port, const void *buf, int len);      // bytes written or <0
    int  (*uart_read)(int port, void *buf, int max, int timeout_ms);  // bytes read (0 = nothing yet) or <0
    int  (*spi_open)(int sck, int mosi, int miso, int cs, int khz, int mode); // mode 0..3; cs = -1: you drive chip select
    void (*spi_close)(void);
    int  (*spi_transfer)(const void *tx, void *rx, int len);     // up to 256 bytes, tx or rx may be NULL; 0 ok

    // ===== API version 4: USB flash drive (check os->version >= 4) =====
    // A FAT32 flash drive plugged into the USB port (a hub is fine) is mounted as /usb: file_read, file_write, fopen and
    // sd_list (which accepts "/usb/...") work on it like on /sd. It can appear and disappear at any time: always check.
    int  (*usb_status)(int *mb_total, int *mb_free);             // 1 if a drive is mounted (sizes filled in), else 0
} bevel_api_t;

int app_main(const bevel_api_t *os, const char *arg);
