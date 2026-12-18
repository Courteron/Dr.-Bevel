// Analog joystick -> mouse pointer. A small task samples the two axes every 10 ms; the stick position gives a speed
// (dead zone in the middle, finer control for small deflections) that moves the pointer; the buttons are the mouse buttons.
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "hw.h"
#include "input.h"
#include "os.h"
#include "joystick.h"

static const char *TAG = "joy";

joy_cfg_t joy_cfg = {.enabled = false, .speed = 5, .inv_x = false, .inv_y = false};

static volatile bool s_stop, s_running;
static int s_cx = 2048, s_cy = 2048;
static char s_status[96] = "Joystick: off";

static bool claim_pins(void)
{
    if (hw_sys_claim(JOY_PIN_X, "Joystick X", HW_ADC) == 0 && hw_sys_claim(JOY_PIN_Y, "Joystick Y", HW_ADC) == 0 &&
        hw_sys_claim(JOY_PIN_SW, "Joystick button", HW_IN_PULLUP) == 0 && hw_sys_claim(JOY_PIN_SW2, "Joystick button 2", HW_IN_PULLUP) == 0)
        return true;
    hw_sys_release(JOY_PIN_X); hw_sys_release(JOY_PIN_Y); hw_sys_release(JOY_PIN_SW); hw_sys_release(JOY_PIN_SW2);
    return false;
}

static void release_pins(void)
{
    hw_sys_release(JOY_PIN_X); hw_sys_release(JOY_PIN_Y); hw_sys_release(JOY_PIN_SW); hw_sys_release(JOY_PIN_SW2);
}

// Average of n readings of an axis; range = spread between the extreme readings (a floating or noisy pin has a large spread)
static int axis_avg(int pin, int n, int *range)
{
    int sum = 0, lo = 4095, hi = 0;
    for (int i = 0; i < n; i++) {
        int v = hw_sys_analog(pin);
        if (v < 0) v = 0;
        sum += v;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        vTaskDelay(pdMS_TO_TICKS(4));
    }
    if (range) *range = hi - lo;
    return sum / n;
}

static bool calibrate(void)
{
    int rx, ry;
    int cx = axis_avg(JOY_PIN_X, 32, &rx), cy = axis_avg(JOY_PIN_Y, 32, &ry);
    if (rx > 150 || ry > 150) { snprintf(s_status, sizeof(s_status), "Joystick: signal not stable (wiring? stick released?)"); return false; }
    if (cx < 500 || cx > 3600 || cy < 500 || cy > 3600) { snprintf(s_status, sizeof(s_status), "Joystick: centre out of range (X=%d, Y=%d): not connected?", cx, cy); return false; }
    s_cx = cx; s_cy = cy;
    snprintf(s_status, sizeof(s_status), "Joystick: on, centre X=%d Y=%d", cx, cy);
    return true;
}

static float shape(int raw, int centre, bool invert)
{
    float v = (float)(raw - centre) / (raw >= centre ? (4095 - centre) : centre);    // -1 .. +1
    float a = fabsf(v);
    const float dead = 0.12f;
    if (a < dead) return 0;
    a = (a - dead) / (1 - dead);
    if (a > 1) a = 1;
    a = 0.15f * a + 0.85f * a * a;              // fine control near the centre, fast at the edge
    if (v < 0) a = -a;
    return invert ? -a : a;
}

static void task(void *arg)
{
    float ax = 0, ay = 0;
    uint8_t held = 0;
    while (!s_stop) {
        int rx = hw_sys_analog(JOY_PIN_X), ry = hw_sys_analog(JOY_PIN_Y);
        if (rx >= 0 && ry >= 0) {
            float max_px_s = 120.0f * joy_cfg.speed;
            ax += shape(rx, s_cx, joy_cfg.inv_x) * max_px_s * 0.01f;
            ay += shape(ry, s_cy, joy_cfg.inv_y) * max_px_s * 0.01f;
            int dx = (int)ax, dy = (int)ay;
            if (dx || dy) {
                ax -= dx; ay -= dy;
                int x, y;
                input_mouse_pos(&x, &y);
                input_mouse_abs(x + dx, y + dy);
            }
        }
        uint8_t now = (hw_sys_read(JOY_PIN_SW) == 0 ? BTN_LEFT : 0) | (hw_sys_read(JOY_PIN_SW2) == 0 ? BTN_RIGHT : 0);
        if (now != held) {
            input_mouse_buttons((input_buttons() & ~held) | now);      // swap our old buttons for the new ones
            held = now;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (held) input_mouse_buttons(input_buttons() & ~held);
    s_running = false;
    vTaskDelete(NULL);
}

bool joystick_running(void) { return s_running; }
const char *joystick_status(void) { return s_status; }

bool joystick_apply(void)
{
    if (joy_cfg.enabled && !s_running) {
        if (!claim_pins()) { snprintf(s_status, sizeof(s_status), "Joystick: pins 1, 2, 8, 9 are not free"); joy_cfg.enabled = false; return false; }
        if (!calibrate()) { release_pins(); joy_cfg.enabled = false; return false; }
        s_stop = false;
        s_running = true;
        xTaskCreatePinnedToCore(task, "joystick", 3072, NULL, 4, NULL, SYS_CORE);
        ESP_LOGI(TAG, "%s", s_status);
    } else if (!joy_cfg.enabled && s_running) {
        s_stop = true;
        for (int i = 0; i < 50 && s_running; i++) vTaskDelay(pdMS_TO_TICKS(10));
        release_pins();
        snprintf(s_status, sizeof(s_status), "Joystick: off");
    }
    return true;
}

bool joystick_recalibrate(void)
{
    if (!s_running) return false;
    return calibrate();
}

void joystick_start(void)
{
    if (joy_cfg.enabled) joystick_apply();
}
