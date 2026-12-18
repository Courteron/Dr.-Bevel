// GpioDemo: how an app uses the pins (API version 2).
//   GPIO 14: output, blinks once a second       GPIO 21: input with pull-up (connect it to GND to see it change)
//   GPIO 38: PWM, fades up and down (LED + resistor)       Space: pause the blink      Esc: quit
#include <stdio.h>
#include <string.h>
#include "bevel.h"

#define LED   14
#define BTN   21
#define FADER 38

static const bevel_api_t *os;

static void line(int y, const char *s, int color) { os->text(8, y, s, BV_FONT_MONO, color); }

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->version < 2) return 1;                       // an older firmware: no pins
    if (os->win_open("GPIO demo", 300, 130) != 0) return 1;
    int have_led = os->gpio_usable(LED) && os->gpio_mode(LED, BV_PIN_OUT) == 0;
    int have_btn = os->gpio_usable(BTN) && os->gpio_mode(BTN, BV_PIN_IN_PULLUP) == 0;
    int have_pwm = os->gpio_usable(FADER) && os->gpio_pwm(FADER, 1000, 0) == 0;
    int level = 0, paused = 0, duty = 0, dd = 25;
    uint32_t next_blink = os->ticks_ms();
    for (;;) {
        bv_event_t e;
        while (os->event(&e, 30)) {
            if (e.type == BV_CLOSE) goto done;
            if (e.type == BV_KEY_DOWN) {
                if (e.key == BV_K_ESC) goto done;
                if (e.key == BV_K_SPACE) paused = !paused;
            }
        }
        uint32_t now = os->ticks_ms();
        if (have_led && !paused && now >= next_blink) { level = !level; os->gpio_write(LED, level); next_blink = now + 500; }
        if (have_pwm) { duty += dd; if (duty >= 1000 || duty <= 0) dd = -dd; if (duty > 1000) duty = 1000; if (duty < 0) duty = 0; os->gpio_pwm(FADER, 1000, duty); }
        char t[64];
        os->clear(BV_RGB(0, 0, 1));
        snprintf(t, sizeof(t), "GPIO %d out : %s", LED, !have_led ? "not available" : level ? "HIGH" : "low");
        line(10, t, BV_RGB(3, 3, 3));
        snprintf(t, sizeof(t), "GPIO %d in  : %s", BTN, !have_btn ? "not available" : os->gpio_read(BTN) ? "HIGH (open)" : "LOW (to GND)");
        line(30, t, BV_RGB(3, 3, 3));
        snprintf(t, sizeof(t), "GPIO %d pwm : %d.%d %%", FADER, duty / 10, duty % 10);
        line(50, have_pwm ? t : "GPIO 38 pwm : not available", BV_RGB(3, 3, 3));
        line(80, "Space pauses the blink, Esc quits", BV_RGB(2, 2, 2));
        os->flush();
    }
done:
    if (have_led) os->gpio_mode(LED, BV_PIN_IN);          // leave the pins quiet
    if (have_pwm) os->gpio_mode(FADER, BV_PIN_IN);
    return 0;
}
