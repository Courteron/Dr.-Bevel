// I2cDemo: I2C from an app (API version 3). Scans the bus on GPIO 14 (SDA) / 21 (SCL) and lists what answers.
// R: scan again    Esc: quit.    Pull-ups: 4.7k to 3.3 V on both wires.
#include <stdio.h>
#include <string.h>
#include "bevel.h"

#define SDA 14
#define SCL 21

int app_main(const bevel_api_t *os, const char *arg)
{
    if (os->version < 3) return 1;
    if (os->win_open("I2C demo", 340, 140) != 0) return 1;
    int r = os->i2c_open(SDA, SCL, 100);
    char line[64] = "";
    uint8_t found[16];
    int n = -1;
    for (;;) {
        if (r == 0 && n < 0) n = os->i2c_scan(found, sizeof(found));
        os->clear(BV_RGB(0, 0, 1));
        if (r != 0) snprintf(line, sizeof(line), "i2c_open failed: %d (pins free?)", r);
        else snprintf(line, sizeof(line), "%d device(s) on SDA=%d SCL=%d", n, SDA, SCL);
        os->text(8, 8, line, BV_FONT_MONO, BV_RGB(3, 3, 3));
        for (int i = 0; i < n && i < 16; i++) {
            snprintf(line, sizeof(line), "0x%02X", found[i]);
            os->text(8 + (i % 8) * 40, 30 + (i / 8) * 16, line, BV_FONT_MONO, BV_RGB(3, 3, 0));
        }
        os->text(8, 112, "R: scan again   Esc: quit", BV_FONT_MONO, BV_RGB(2, 2, 2));
        os->flush();
        bv_event_t e;
        if (!os->event(&e, 200)) continue;
        if (e.type == BV_CLOSE) break;
        if (e.type == BV_KEY_DOWN) {
            if (e.key == BV_K_ESC) break;
            if (e.key == BV_K_R) n = -1;
        }
    }
    os->i2c_close();
    return 0;
}
