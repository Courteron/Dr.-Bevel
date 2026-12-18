// Hardware access for the system and for apps: GPIO pins and an external SD card.
#pragma once
#include <stdbool.h>

// Pin modes (the same numbers are used by the app API, see apps/bevel.h)
enum { HW_IN = 0, HW_IN_PULLUP, HW_IN_PULLDOWN, HW_OUT, HW_PWM, HW_ADC, HW_MODE_COUNT };

// SD card wiring (SPI mode). Change these four numbers to use other free pins.
#define HW_SD_MOSI 11
#define HW_SD_MISO 13
#define HW_SD_SCK  12
#define HW_SD_CS   10
#define SD_ROOT    "/sd"

// Pins that apps and the Pins program may use, in display order.
int  hw_pin_count(void);
int  hw_pin_at(int index);                 // GPIO number
bool hw_pin_usable(int pin);               // free for use right now (not used by the system or the SD card)
const char *hw_pin_note(int pin);          // short remark ("SD CS", "1.8 V"...) or NULL
bool hw_pin_adc(int pin);                  // can read analog values

int  hw_pin_mode(int pin);                 // current mode, -1 if never configured
int  hw_gpio_mode(int pin, int mode);      // 0 ok, <0 error
int  hw_gpio_write(int pin, int level);    // output (or PWM pin switched to output)
int  hw_gpio_read(int pin);                // 0 / 1, <0 error
int  hw_gpio_pwm(int pin, int freq_hz, int duty_permille);   // 1..40000 Hz, 0..1000
int  hw_gpio_analog(int pin);              // 0..4095 (ADC1 pins), <0 error
int  hw_pwm_info(int pin, int *freq_hz, int *duty_permille);

int  hw_sd_mount(void);                    // 0 ok, <0 no card / error
void hw_sd_unmount(void);
bool hw_sd_mounted(void);
int  hw_sd_info(int *total_mb, int *free_mb);   // 1 mounted, 0 not

// ---- Buses on free pins. The caller picks the pins; they must be usable (see hw_pin_usable) and are marked "in use"
// (hw_pin_note says by what) until the bus is closed. Not available while the same peripheral is used by the SD card.
// I2C (one bus, master): internal pull-ups are switched on, but external 4.7 kohm pull-ups are recommended.
int  hw_i2c_open(int sda, int scl, int khz);      // 0 ok; -1 pin not usable, -2 bad speed, -3 already open, -4 driver error
void hw_i2c_close(void);
bool hw_i2c_is_open(void);
int  hw_i2c_scan(uint8_t *found, int max);        // 7-bit addresses 0x08..0x77 that answer; returns the count, <0 on error
int  hw_i2c_write(int addr, const uint8_t *data, int len);                       // 0 ok, <0 no answer / error
int  hw_i2c_read(int addr, uint8_t *data, int len);
int  hw_i2c_write_read(int addr, const uint8_t *w, int wlen, uint8_t *r, int rlen);

// UART 1 and 2 (UART 0 is the system console), 8 data bits, no parity, 1 stop bit. tx or rx may be -1 to leave it unused.
int  hw_uart_open(int port, int tx, int rx, int baud);   // 0 ok; -1 pin not usable, -2 bad port/baud, -3 already open, -4 driver error
void hw_uart_close(int port);
bool hw_uart_is_open(int port);
int  hw_uart_write(int port, const uint8_t *data, int len);                 // bytes written or <0
int  hw_uart_read(int port, uint8_t *data, int max, int timeout_ms);        // bytes read (0 = nothing yet) or <0

// SPI master on its own peripheral (SPI3), up to 256 bytes per transfer. cs = -1: you drive chip select yourself.
int  hw_spi_open(int sck, int mosi, int miso, int cs, int khz, int mode);   // mode 0..3; same error codes as I2C
void hw_spi_close(void);
bool hw_spi_is_open(void);
int  hw_spi_transfer(const uint8_t *tx, uint8_t *rx, int len);              // tx or rx may be NULL; 0 ok, <0 error

// ---- Pins taken by the system itself (the SPI screen, the joystick). They are marked "in use" with the given label.
int  hw_sys_claim(int pin, const char *label, int mode);   // mode = HW_* to configure it, -1 to only reserve; 0 ok, <0 not available
void hw_sys_release(int pin);
int  hw_sys_read(int pin);                                  // 0 / 1
int  hw_sys_analog(int pin);                                // 0..4095 for a pin claimed with HW_ADC
