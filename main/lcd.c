// ST7796S 480x320 SPI screen. The system keeps drawing into its RGB222 framebuffer; every block the compositor
// updates is also converted to RGB565 and sent here. The pointer is drawn as a sprite while converting.
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "display.h"
#include "vga.h"
#include "hw.h"

static const char *TAG = "lcd";
#define CHUNK_ROWS 16

static esp_lcd_panel_io_handle_t s_io;
static SemaphoreHandle_t s_lock, s_done;
static uint8_t *s_fb;
static uint16_t s_lut[64];              // RGB222 -> RGB565, byte-swapped for the SPI
static uint16_t *s_dma;                 // LCD_W * CHUNK_ROWS pixels
static uint8_t *s_row;                  // one converted row with the pointer on it
static bool s_up;
static volatile int64_t s_last_us;           // time of the last transfer to the screen

// pointer sprite
static struct { uint8_t px[16 * 20]; int w, h, hx, hy, x, y; bool shown; } s_cur;

static bool IRAM_ATTR color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ev, void *ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &hp);
    return hp == pdTRUE;
}

#if LCD_KEEPALIVE_MS > 0
static void keepalive_task(void *arg);
#endif
static void cmd(uint8_t c, const uint8_t *d, size_t n) { esp_lcd_panel_io_tx_param(s_io, c, d, n); }
static void cmd1(uint8_t c, uint8_t v) { cmd(c, &v, 1); }
// A byte sent with the DC line high and no command before it (lcd_cmd = -1 means "no command phase").
// Only used by the original unlock order, see LCD_FIX_UNLOCK in display.h.
static void data_only(uint8_t v) { esp_lcd_panel_io_tx_param(s_io, -1, &v, 1); }

esp_err_t lcd_init(void)
{
    for (int i = 0; i < 64; i++) {
        int r = i & 3, g = (i >> 2) & 3, b = (i >> 4) & 3;
        uint16_t v = (uint16_t)(((r * 31 / 3) << 11) | ((g * 63 / 3) << 5) | (b * 31 / 3));
        s_lut[i] = (uint16_t)((v >> 8) | (v << 8));
    }
    s_lock = xSemaphoreCreateMutex();
    s_done = xSemaphoreCreateBinary();
    s_dma = heap_caps_malloc(LCD_W * CHUNK_ROWS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_row = heap_caps_malloc(LCD_W, MALLOC_CAP_INTERNAL);
    if (!s_lock || !s_done || !s_dma || !s_row) return ESP_ERR_NO_MEM;

    // the pins belong to the screen now: the Pins program and apps will not offer them
    static const struct { int pin; const char *name; } pins[] = {{LCD_SCK, "LCD SCK"}, {LCD_MOSI, "LCD MOSI"}, {LCD_CS, "LCD CS"},
                                                                  {LCD_DC, "LCD DC"}, {LCD_RST, "LCD RST"}, {LCD_BL, "LCD BL"}};
    for (int i = 0; i < 6; i++) if (pins[i].pin >= 0) hw_sys_claim(pins[i].pin, pins[i].name, -1);

    spi_bus_config_t bus = {.mosi_io_num = LCD_MOSI, .miso_io_num = -1, .sclk_io_num = LCD_SCK, .quadwp_io_num = -1,
                            .quadhd_io_num = -1, .max_transfer_sz = LCD_W * CHUNK_ROWS * 2};
    esp_err_t err = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;
    esp_lcd_panel_io_spi_config_t io = {.dc_gpio_num = LCD_DC, .cs_gpio_num = LCD_CS, .pclk_hz = LCD_SPI_HZ, .lcd_cmd_bits = 8,
                                        .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 4,
                                        .on_color_trans_done = color_done};
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &io, &s_io);
    if (err != ESP_OK) return err;

    // Hardware reset (10 ms high, 20 ms low, 150 ms to wake up). Without a reset pin, a software reset is used instead.
    if (LCD_RST >= 0) {
        gpio_set_direction(LCD_RST, GPIO_MODE_OUTPUT);
        gpio_set_level(LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(LCD_RST, 0); vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(150));
    }
#if LCD_FIX_SLEEP
    cmd(0x01, NULL, 0); vTaskDelay(pdMS_TO_TICKS(150));            // software reset
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));            // sleep out first
#else
    if (LCD_RST < 0) { cmd(0x01, NULL, 0); vTaskDelay(pdMS_TO_TICKS(150)); }
#endif

    // Extended command set. The original sequence (LCD_FIX_UNLOCK 0) sends each byte as data and then the command
    // alone, which is the order of the first working version; the vendor order is command then parameter.
#if LCD_FIX_UNLOCK
    cmd1(0xF0, 0xC3); cmd1(0xF0, 0x96);
#else
    data_only(0xC3); cmd(0xF0, NULL, 0);
    data_only(0x96); cmd(0xF0, NULL, 0);
#endif
    cmd1(0x36, LCD_MADCTL);
    cmd1(0x3A, 0x55);                                              // 16 bits per pixel
    cmd1(0xB0, 0x80);
    { static const uint8_t d[] = {0x00, 0x02}; cmd(0xB6, d, sizeof(d)); }
    { static const uint8_t d[] = {0x02, 0x03, 0x00, 0x04}; cmd(0xB5, d, sizeof(d)); }
    { static const uint8_t d[] = {0x80, 0x10}; cmd(0xB1, d, sizeof(d)); }
    cmd1(0xB4, 0x00);
    cmd1(0xB7, 0xC6);
    cmd1(0xC5, 0x24);                                              // VCOM
    cmd1(0xE4, 0x31);
    { static const uint8_t d[] = {0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33}; cmd(0xE8, d, sizeof(d)); }
#if LCD_FIX_C2
    cmd1(0xC2, 0xA7);
#else
    cmd(0xC2, NULL, 0); cmd(0xA7, NULL, 0);                        // two bare commands, as in the vendor table
#endif
    { static const uint8_t d[] = {0xF0, 0x09, 0x13, 0x12, 0x12, 0x2B, 0x3C, 0x44, 0x4B, 0x1B, 0x18, 0x17, 0x1D, 0x21}; cmd(0xE0, d, sizeof(d)); }
    { static const uint8_t d[] = {0xF0, 0x09, 0x13, 0x0C, 0x0D, 0x27, 0x3B, 0x44, 0x4D, 0x0B, 0x17, 0x17, 0x1D, 0x21}; cmd(0xE1, d, sizeof(d)); }
    cmd1(0x36, LCD_MADCTL);
    cmd1(0xF0, 0xC3); cmd1(0xF0, 0x69);
    cmd(0x13, NULL, 0);                                            // normal display mode
#if !LCD_FIX_SLEEP
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));            // sleep out, at the end of the sequence
#endif
    cmd(LCD_INVERT ? 0x21 : 0x20, NULL, 0);
    cmd(0x29, NULL, 0);                                            // display on
    vTaskDelay(pdMS_TO_TICKS(50));
    // Full brightness. After a reset the controller's brightness block is at 0 and the picture stays very dim:
    // 0x55 content-adaptive control off, 0x53 manual brightness + dimming (fades in) + backlight, 0x51 level 255.
    cmd1(0x55, 0x00);
    cmd1(0x53, LCD_CTRLD);
    cmd1(0x51, LCD_BRIGHTNESS);
    s_up = true;
    // black screen first
    memset(s_dma, 0, LCD_W * CHUNK_ROWS * 2);
    for (int y = 0; y < LCD_H; y += CHUNK_ROWS) {
        uint8_t ca[4] = {0, 0, (LCD_W - 1) >> 8, (LCD_W - 1) & 255}, ra[4] = {y >> 8, y & 255, (y + CHUNK_ROWS - 1) >> 8, (y + CHUNK_ROWS - 1) & 255};
        cmd(0x2A, ca, 4); cmd(0x2B, ra, 4);
        esp_lcd_panel_io_tx_color(s_io, 0x2C, s_dma, LCD_W * CHUNK_ROWS * 2);
        xSemaphoreTake(s_done, pdMS_TO_TICKS(200));
    }
    if (LCD_BL >= 0) { gpio_set_direction(LCD_BL, GPIO_MODE_OUTPUT); gpio_set_level(LCD_BL, 1); }
#if LCD_KEEPALIVE_MS > 0
    xTaskCreate(keepalive_task, "lcd_keep", 3072, NULL, 2, NULL);
#endif
    ESP_LOGI(TAG, "ST7796S %dx%d up at %d MHz", LCD_W, LCD_H, LCD_SPI_HZ / 1000000);
    return ESP_OK;
}

void lcd_set_fb(uint8_t *fb) { s_fb = fb; }

// Converts and sends a block. Takes the lock itself unless 'locked'.
static void send_block(int x, int y, int w, int h, const uint8_t *src, int stride)
{
    if (!s_up || w <= 0 || h <= 0) return;
    for (int cy = 0; cy < h; cy += CHUNK_ROWS) {
        int rows = h - cy < CHUNK_ROWS ? h - cy : CHUNK_ROWS;
        uint16_t *o = s_dma;
        for (int r = 0; r < rows; r++) {
            const uint8_t *line = src + (size_t)(cy + r) * stride;
            int wy = y + cy + r;
            if (s_cur.shown && wy >= s_cur.y - s_cur.hy && wy < s_cur.y - s_cur.hy + s_cur.h &&
                x < s_cur.x - s_cur.hx + s_cur.w && x + w > s_cur.x - s_cur.hx) {
                memcpy(s_row, line, w);
                const uint8_t *sp = s_cur.px + (wy - (s_cur.y - s_cur.hy)) * s_cur.w;
                for (int i = 0; i < s_cur.w; i++) {
                    int wx = s_cur.x - s_cur.hx + i;
                    if (wx >= x && wx < x + w && sp[i] != 0xFF) s_row[wx - x] = sp[i];
                }
                line = s_row;
            }
            for (int i = 0; i < w; i++) *o++ = s_lut[line[i] & 63];
        }
        uint8_t ca[4] = {x >> 8, x & 255, (x + w - 1) >> 8, (x + w - 1) & 255};
        int y0 = y + cy, y1 = y0 + rows - 1;
        uint8_t ra[4] = {y0 >> 8, y0 & 255, y1 >> 8, y1 & 255};
        cmd(0x2A, ca, 4);
        cmd(0x2B, ra, 4);
        esp_lcd_panel_io_tx_color(s_io, 0x2C, s_dma, (size_t)w * rows * 2);
        xSemaphoreTake(s_done, pdMS_TO_TICKS(200));
    }
    s_last_us = esp_timer_get_time();
}

#if LCD_KEEPALIVE_MS > 0
// Keeps the screen "in writing": after LCD_KEEPALIVE_MS without any transfer, the pixel (0,0) is sent again with the value
// it already has in the framebuffer, so nothing changes on the picture.
static void keepalive_task(void *arg)
{
    const TickType_t period = pdMS_TO_TICKS(LCD_KEEPALIVE_MS) ? pdMS_TO_TICKS(LCD_KEEPALIVE_MS) : 1;
    for (;;) {
        vTaskDelay(period);
        if (!s_up || !s_fb) continue;
        if (esp_timer_get_time() - s_last_us < (int64_t)LCD_KEEPALIVE_MS * 1000) continue;
        if (xSemaphoreTake(s_lock, 0) != pdTRUE) continue;      // busy: a real transfer is going on
        send_block(0, 0, 1, 1, s_fb, VGA_W);
        xSemaphoreGive(s_lock);
    }
}
#endif

void lcd_push(int x, int y, int w, int h, const uint8_t *src, int stride)
{
    if (!s_up) return;
    if (x < 0 || y < 0) return;
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    send_block(x, y, w, h, src, stride);
    xSemaphoreGive(s_lock);
}

// re-sends the part of the screen under the pointer from the framebuffer
static void refresh_cursor_rect(int cx, int cy)
{
    if (!s_fb || !s_up) return;
    int x = cx - s_cur.hx, y = cy - s_cur.hy, w = s_cur.w, h = s_cur.h;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w > 0 && h > 0) send_block(x, y, w, h, s_fb + (size_t)y * VGA_W + x, VGA_W);
}

void lcd_cursor_shape(const uint8_t *px, int w, int h, int hot_x, int hot_y)
{
    if (!s_lock || w > 16 || h > 20) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was = s_cur.shown;
    int ox = s_cur.x, oy = s_cur.y;
    if (was) { s_cur.shown = false; refresh_cursor_rect(ox, oy); }
    memcpy(s_cur.px, px, w * h);
    s_cur.w = w; s_cur.h = h; s_cur.hx = hot_x; s_cur.hy = hot_y;
    if (was) { s_cur.shown = true; refresh_cursor_rect(ox, oy); }
    xSemaphoreGive(s_lock);
}

void lcd_cursor_move(int x, int y)
{
    if (!s_lock) { s_cur.x = x; s_cur.y = y; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int ox = s_cur.x, oy = s_cur.y;
    s_cur.x = x; s_cur.y = y;
    if (s_cur.shown && s_cur.w) {
        // one update covering the old and the new position when they overlap, two small ones otherwise
        refresh_cursor_rect(ox, oy);
        refresh_cursor_rect(x, y);
    }
    xSemaphoreGive(s_lock);
}

void lcd_cursor_show(bool on)
{
    if (!s_lock) { s_cur.shown = on; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_cur.shown != on) { s_cur.shown = on; if (s_cur.w) refresh_cursor_rect(s_cur.x, s_cur.y); }
    xSemaphoreGive(s_lock);
}

void lcd_cursor_get(int *x, int *y, bool *shown) { if (x) *x = s_cur.x; if (y) *y = s_cur.y; if (shown) *shown = s_cur.shown; }

void lcd_cursor_overlay(uint8_t *dst)
{
    if (!s_cur.shown) return;
    for (int j = 0; j < s_cur.h; j++)
        for (int i = 0; i < s_cur.w; i++) {
            uint8_t p = s_cur.px[j * s_cur.w + i];
            int sx = s_cur.x - s_cur.hx + i, sy = s_cur.y - s_cur.hy + j;
            if (p != 0xFF && sx >= 0 && sx < LCD_W && sy >= 0 && sy < LCD_H) dst[sy * VGA_W + sx] = p;
        }
}
