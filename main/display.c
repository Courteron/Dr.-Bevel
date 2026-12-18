// Choice of screen. The SPI screen (ST7796S) is the default. Pressing BOOT during the first 30 s after power-up restarts the
// board on the VGA monitor for that run only (a flag kept in RTC memory across the software restart); the next start is back
// on the SPI screen. The default itself lives in NVS ("bevel" / "disp_def"), so it can still be changed in Hardware settings.
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "nvs_flash.h"
#include "esp_heap_caps.h"
#include <string.h>
#include "nvs.h"
#include "display.h"
#include "vga.h"

extern int comp_beam_race;
static const char *TAG = "display";

int scr_w = VGA_W, scr_h = VGA_H;
static disp_kind_t s_kind = DISP_ST7796;
#define FORCE_VGA_MAGIC 0x56474131u            // "VGA1"
static RTC_NOINIT_ATTR uint32_t s_force_vga;   // survives esp_restart(); garbage after a power-up, so only trusted after a software reset

const char *display_name(disp_kind_t k) { return k == DISP_ST7796 ? "SPI screen 480 x 320 (ST7796S)" : "VGA monitor 640 x 480"; }

static bool nvs_ready(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); err = nvs_flash_init(); }
    return err == ESP_OK;
}

disp_kind_t display_saved(void)
{
    nvs_handle_t h;
    uint8_t v = DISP_ST7796;                   // nothing stored: the SPI screen
    if (nvs_ready() && nvs_open("bevel", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "disp_def", &v); nvs_close(h); }
    return v == DISP_VGA ? DISP_VGA : DISP_ST7796;
}

bool display_set_saved(disp_kind_t k)
{
    nvs_handle_t h;
    if (!nvs_ready() || nvs_open("bevel", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "disp_def", (uint8_t)k) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

void display_early_init(void)
{
    bool once = esp_reset_reason() == ESP_RST_SW && s_force_vga == FORCE_VGA_MAGIC;   // BOOT was pressed before this restart
    s_force_vga = 0;
    s_kind = once ? DISP_VGA : display_saved();
    if (s_kind == DISP_ST7796) { scr_w = LCD_W; scr_h = LCD_H; comp_beam_race = 0; }
    ESP_LOGI(TAG, "screen: %s", display_name(s_kind));
}

disp_kind_t display_kind(void) { return s_kind; }

// BOOT pressed (about 0.2 s) within 30 s of power-up while the SPI screen is in use: restart on the VGA monitor, this run only.
// (Do not hold the button while the board resets: that starts the ROM download mode instead.)
static void recovery_task(void *arg)
{
    gpio_config_t c = {.pin_bit_mask = 1ULL << 0, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&c);
    int low_ms = 0;
    for (int t = 0; t < 3000; t++) {                    // 30 s in 10 ms steps
        vTaskDelay(pdMS_TO_TICKS(10));
        low_ms = gpio_get_level(0) == 0 ? low_ms + 10 : 0;
        if (low_ms >= 200) {
            ESP_LOGW(TAG, "BOOT pressed: restarting on the VGA monitor (this run only)");
            s_force_vga = FORCE_VGA_MAGIC;
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        }
    }
    vTaskDelete(NULL);
}

void display_recovery_start(void)
{
    if (s_kind == DISP_ST7796) xTaskCreate(recovery_task, "disp_rec", 3072, NULL, 3, NULL);
}


// ---------------------------------------------------------------- colour balance
// display_bal[] limits each channel (0..255). gfx.c maps every colour it draws through display_bal_lut (RGB222 -> RGB222),
// so the balance works on the SPI screen and on VGA alike. Call display_balance_update() after changing display_bal.
int display_bal[3] = {255, 255, 255};
uint8_t display_bal_lut[64];
bool display_bal_id = true;

void display_balance_update(void)
{
    bool id = true;
    for (int p = 0; p < 64; p++) {
        int r = ((p & 3) * display_bal[0] + 127) / 255;
        int g = (((p >> 2) & 3) * display_bal[1] + 127) / 255;
        int b = (((p >> 4) & 3) * display_bal[2] + 127) / 255;
        display_bal_lut[p] = (uint8_t)((b << 4) | (g << 2) | r);
        if (display_bal_lut[p] != p) id = false;
    }
    display_bal_id = id;
}
