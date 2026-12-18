// Which screen the system draws on, chosen at start-up: the 480x320 SPI screen (ST7796S, the default) or the VGA monitor.
// The default is stored in NVS and read before the video starts, so changing it takes effect at the next restart.
// Pressing BOOT within the first 30 s starts the VGA monitor for that run only.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

typedef enum { DISP_VGA = 0, DISP_ST7796 = 1 } disp_kind_t;

// Logical screen size of the screen in use (640x480 for VGA, 480x320 for the SPI screen). The framebuffer always has
// a row stride of VGA_W bytes, whichever screen is used.
extern int scr_w, scr_h;
#define SCR_W scr_w
#define SCR_H scr_h

void display_early_init(void);          // reads the saved choice; call before vga_init()
disp_kind_t display_kind(void);         // the screen in use during this run
disp_kind_t display_saved(void);        // the screen chosen for the next start
bool display_set_saved(disp_kind_t k);  // stores the choice (false: could not be stored)
const char *display_name(disp_kind_t k);
// With the SPI screen in use: during the first 30 s after start-up, pressing the BOOT button restarts the board on the VGA
// monitor, for that run only; the next start is on the SPI screen again.
void display_recovery_start(void);

// ---- SPI screen wiring (ST7796S, 4-wire SPI, write only). Change here if you wire it differently.
#define LCD_W        480
#define LCD_H        320
#define LCD_SCK      40
#define LCD_MOSI     42
#define LCD_CS       2
#define LCD_DC       39
#define LCD_RST      38
#define LCD_BL       14        // backlight on/off; -1 if the BL pin of the module is tied to 3.3 V
#define LCD_SPI_HZ   40000000  // lower it (20000000) if the picture shows noise with long wires
#define LCD_MADCTL   0xE8      // orientation/colour order; 0x28 turns the picture by 180 degrees
#define LCD_INVERT   0         // 1 if the colours look inverted (negative)
#define LCD_BRIGHTNESS 0xFF    // controller brightness 0..255 (register 0x51). Leave at 0xFF: the screen starts at 0 after a reset
// Init sequence variants. 0 = the sequence that was tested and works; 1 = the vendor / datasheet order.
#define LCD_FIX_UNLOCK 0       // 1: extended command set unlocked with F0 C3 / F0 96 (command then parameter)
#define LCD_FIX_C2     0       // 1: C2 sent with the parameter A7 (0: C2 and A7 as two bare commands)
#define LCD_FIX_SLEEP  0       // 1: software reset and sleep out first, then the settings (0: sleep out at the end)
#define LCD_CTRLD      0x2E    // register 0x53: 0x2E brightness fades in; 0x24 = same without the fade
#define LCD_KEEPALIVE_MS 10    // when nothing was sent for this long, re-send pixel (0,0) unchanged so the screen stays "in
                               // writing" (the picture went dark while idle); 0 = off
#define LCD_BIG_FONT   1       // 1: the SPI screen draws the UI fonts with the 8x16 font (bigger); 0: same fonts as VGA

esp_err_t lcd_init(void);
void lcd_set_fb(uint8_t *fb);
// Sends a block of RGB222 pixels (src, row stride in bytes) to the screen at (x, y); the pointer sprite is drawn on top.
void lcd_push(int x, int y, int w, int h, const uint8_t *src, int stride);

// Pointer sprite (same meaning as the vga_cursor_* functions, which call these when the SPI screen is in use).
void lcd_cursor_shape(const uint8_t *px, int w, int h, int hot_x, int hot_y);
void lcd_cursor_move(int x, int y);
void lcd_cursor_show(bool on);
void lcd_cursor_get(int *x, int *y, bool *shown);
void lcd_cursor_overlay(uint8_t *fb_copy);

// Colour balance: maximum level (0..255) of each channel R,G,B on the SPI screen; 255 = unchanged.
extern int display_bal[3];
extern uint8_t display_bal_lut[64];
extern bool display_bal_id;
void display_balance_update(void);      // rebuild the lookup table after changing display_bal
