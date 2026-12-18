// Hardware access: GPIO (digital, PWM, analog) and an SD card on SPI.
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_common.h"
#include "driver/sdspi_host.h"
#include "sdmmc_cmd.h"
#include "esp_vfs_fat.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "hw.h"

static const char *TAG = "hw";

// Free pins of an ESP32-S3 N16R8 board that the OS itself does not use.
// Not listed: 0, 3, 45, 46 (boot straps), 4-7 15-18 (VGA), 19-20 (USB), 26-32 (flash), 33-37 (octal PSRAM), 43-44 (console), 45-46 (boot straps).
static const int8_t s_pins[] = {1, 2, 8, 9, 10, 11, 12, 13, 14, 21, 38, 39, 40, 41, 42, 47, 48};
#define NPINS ((int)(sizeof(s_pins) / sizeof(s_pins[0])))

static int8_t s_mode[49];           // -1 = never configured
static int8_t s_pwm_ch[49];         // LEDC channel + 1, 0 = none
static int s_pwm_freq[49], s_pwm_duty[49];
static bool s_inited;
static bool s_sd_up;
static sdmmc_card_t *s_card;
static bool s_spi_bus;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static adc_oneshot_unit_handle_t s_adc;
static const char *s_owner[49];       // set while a bus owns the pin ("I2C SDA"...)

static void init_once(void)
{
    portENTER_CRITICAL(&s_mux);
    if (!s_inited) {
        for (int i = 0; i < 49; i++) s_mode[i] = -1;
        s_lock = xSemaphoreCreateMutex();
        s_inited = true;
    }
    portEXIT_CRITICAL(&s_mux);
}

#define LOCK()   do { init_once(); xSemaphoreTake(s_lock, portMAX_DELAY); } while (0)
#define UNLOCK() xSemaphoreGive(s_lock)

static bool in_table(int pin)
{
    for (int i = 0; i < NPINS; i++) if (s_pins[i] == pin) return true;
    return false;
}

static bool sd_pin(int pin) { return pin == HW_SD_MOSI || pin == HW_SD_MISO || pin == HW_SD_SCK || pin == HW_SD_CS; }

int hw_pin_count(void) { return NPINS; }
int hw_pin_at(int index) { return index >= 0 && index < NPINS ? s_pins[index] : -1; }

bool hw_pin_usable(int pin)
{
    if (!in_table(pin)) return false;
    if (s_sd_up && sd_pin(pin)) return false;
    if (s_owner[pin]) return false;
    return true;
}

const char *hw_pin_note(int pin)
{
    if (!in_table(pin)) return NULL;
    if (s_owner[pin]) return s_owner[pin];
    if (pin == HW_SD_MOSI) return s_sd_up ? "SD MOSI (in use)" : "SD MOSI";
    if (pin == HW_SD_MISO) return s_sd_up ? "SD MISO (in use)" : "SD MISO";
    if (pin == HW_SD_SCK) return s_sd_up ? "SD SCK (in use)" : "SD SCK";
    if (pin == HW_SD_CS) return s_sd_up ? "SD CS (in use)" : "SD CS";
    if (pin == 47 || pin == 48) return "1.8 V logic";
    if (pin >= 39 && pin <= 42) return "JTAG pin";
    return NULL;
}

// ADC1 channel of a pin, -1 if none (GPIO1..10 = channels 0..9)
static int adc_channel(int pin) { return (pin >= 1 && pin <= 10) ? pin - 1 : -1; }
bool hw_pin_adc(int pin) { return in_table(pin) && adc_channel(pin) >= 0; }

int hw_pin_mode(int pin) { init_once(); return in_table(pin) ? s_mode[pin] : -1; }

static void pwm_stop(int pin)
{
    if (s_pwm_ch[pin]) {
        ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)(s_pwm_ch[pin] - 1), 0);
        s_pwm_ch[pin] = 0;
        s_pwm_freq[pin] = s_pwm_duty[pin] = 0;
    }
}

// Puts a pin in a mode (no permission check: callers check). 0 ok, <0 error.
static int configure(int pin, int mode)
{
    LOCK();
    pwm_stop(pin);
    gpio_reset_pin(pin);
    int r = 0;
    switch (mode) {
    case HW_IN: gpio_set_direction(pin, GPIO_MODE_INPUT); gpio_set_pull_mode(pin, GPIO_FLOATING); break;
    case HW_IN_PULLUP: gpio_set_direction(pin, GPIO_MODE_INPUT); gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY); break;
    case HW_IN_PULLDOWN: gpio_set_direction(pin, GPIO_MODE_INPUT); gpio_set_pull_mode(pin, GPIO_PULLDOWN_ONLY); break;
    case HW_OUT: gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT); gpio_set_level(pin, 0); break;
    case HW_PWM: gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT); gpio_set_level(pin, 0); break;   // configured by hw_gpio_pwm
    case HW_ADC:
        if (!s_adc) {
            adc_oneshot_unit_init_cfg_t uc = {.unit_id = ADC_UNIT_1};
            if (adc_oneshot_new_unit(&uc, &s_adc) != ESP_OK) { s_adc = NULL; r = -4; break; }
        }
        adc_oneshot_chan_cfg_t cc = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
        if (adc_oneshot_config_channel(s_adc, (adc_channel_t)adc_channel(pin), &cc) != ESP_OK) r = -4;
        break;
    }
    if (r == 0) s_mode[pin] = mode;
    UNLOCK();
    return r;
}

int hw_gpio_mode(int pin, int mode)
{
    if (!hw_pin_usable(pin)) return -1;
    if (mode < 0 || mode >= HW_MODE_COUNT) return -2;
    if (mode == HW_ADC && !hw_pin_adc(pin)) return -3;
    return configure(pin, mode);
}

// ---- pins taken by the system itself (screen, joystick): reserved, so apps and the Pins program leave them alone
int hw_sys_claim(int pin, const char *label, int mode)
{
    if (!in_table(pin)) return -1;
    if (mode == HW_ADC && !hw_pin_adc(pin)) return -3;
    LOCK();
    if (s_owner[pin] || (s_sd_up && sd_pin(pin))) { UNLOCK(); return -2; }
    pwm_stop(pin);
    s_mode[pin] = -1;
    gpio_reset_pin(pin);
    s_owner[pin] = label;
    UNLOCK();
    if (mode >= 0) {
        int r = configure(pin, mode);
        if (r) { hw_sys_release(pin); return r; }
    }
    return 0;
}

void hw_sys_release(int pin)
{
    if (!in_table(pin)) return;
    LOCK();
    s_owner[pin] = NULL;
    s_mode[pin] = -1;
    gpio_reset_pin(pin);
    UNLOCK();
}

int hw_sys_read(int pin) { return in_table(pin) ? gpio_get_level(pin) : -1; }

int hw_sys_analog(int pin)
{
    if (!in_table(pin) || s_mode[pin] != HW_ADC || !s_adc) return -1;
    int v = 0;
    LOCK();
    esp_err_t e = adc_oneshot_read(s_adc, (adc_channel_t)adc_channel(pin), &v);
    UNLOCK();
    return e == ESP_OK ? v : -3;
}

int hw_gpio_write(int pin, int level)
{
    if (!hw_pin_usable(pin)) return -1;
    LOCK();
    int r = -2;
    if (s_mode[pin] == HW_OUT) { gpio_set_level(pin, level ? 1 : 0); r = 0; }
    UNLOCK();
    return r;
}

int hw_gpio_read(int pin)
{
    if (!hw_pin_usable(pin)) return -1;
    init_once();
    if (s_mode[pin] < 0 || s_mode[pin] == HW_ADC) return -2;
    return gpio_get_level(pin);
}

int hw_gpio_pwm(int pin, int freq_hz, int duty_permille)
{
    if (!hw_pin_usable(pin)) return -1;
    if (freq_hz < 1 || freq_hz > 40000 || duty_permille < 0 || duty_permille > 1000) return -2;
    LOCK();
    int r = 0;
    if (s_mode[pin] != HW_PWM) { UNLOCK(); r = hw_gpio_mode(pin, HW_PWM); if (r) return r; LOCK(); }
    // 8 channels, 4 timers: channels 2k and 2k+1 share timer k (so they share the frequency)
    int ch = s_pwm_ch[pin] ? s_pwm_ch[pin] - 1 : -1;
    if (ch < 0) {
        bool used[8] = {0};
        for (int i = 0; i < 49; i++) if (s_pwm_ch[i]) used[s_pwm_ch[i] - 1] = true;
        for (int c = 0; c < 8; c++) if (!used[c]) { ch = c; break; }
    }
    if (ch < 0) { UNLOCK(); return -3; }
    ledc_timer_config_t tc = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                              .timer_num = (ledc_timer_t)(ch / 2), .freq_hz = (uint32_t)freq_hz, .clk_cfg = LEDC_AUTO_CLK};
    if (ledc_timer_config(&tc) != ESP_OK) { UNLOCK(); return -4; }
    ledc_channel_config_t cc = {.gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = (ledc_channel_t)ch,
                                .timer_sel = (ledc_timer_t)(ch / 2), .duty = (uint32_t)(duty_permille * 1023 / 1000), .hpoint = 0};
    if (ledc_channel_config(&cc) != ESP_OK) { UNLOCK(); return -4; }
    for (int i = 0; i < 49; i++) if (s_pwm_ch[i] && (s_pwm_ch[i] - 1) / 2 == ch / 2 && i != pin) s_pwm_freq[i] = freq_hz;
    s_pwm_ch[pin] = ch + 1;
    s_pwm_freq[pin] = freq_hz;
    s_pwm_duty[pin] = duty_permille;
    UNLOCK();
    return 0;
}

int hw_pwm_info(int pin, int *freq_hz, int *duty_permille)
{
    if (!in_table(pin) || !s_pwm_ch[pin]) return 0;
    if (freq_hz) *freq_hz = s_pwm_freq[pin];
    if (duty_permille) *duty_permille = s_pwm_duty[pin];
    return 1;
}

int hw_gpio_analog(int pin)
{
    if (!hw_pin_usable(pin) || !hw_pin_adc(pin)) return -1;
    init_once();
    if (s_mode[pin] != HW_ADC) return -2;
    int v = 0;
    LOCK();
    esp_err_t e = s_adc ? adc_oneshot_read(s_adc, (adc_channel_t)adc_channel(pin), &v) : ESP_FAIL;
    UNLOCK();
    return e == ESP_OK ? v : -3;
}

// ---------------------------------------------------------------- SD card (SPI)

int hw_sd_mount(void)
{
    LOCK();
    if (s_sd_up) { UNLOCK(); return 0; }
    // the SD pins go back to a clean state first
    int pins[4] = {HW_SD_MOSI, HW_SD_MISO, HW_SD_SCK, HW_SD_CS};
    for (int i = 0; i < 4; i++) { pwm_stop(pins[i]); s_mode[pins[i]] = -1; gpio_reset_pin(pins[i]); }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 10000;          // 10 MHz: forgiving with jumper wires
    spi_bus_config_t bus = {.mosi_io_num = HW_SD_MOSI, .miso_io_num = HW_SD_MISO, .sclk_io_num = HW_SD_SCK,
                            .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 4096};
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) { UNLOCK(); ESP_LOGE(TAG, "spi bus: %s", esp_err_to_name(err)); return -2; }
    s_spi_bus = true;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = HW_SD_CS;
    slot.host_id = SPI2_HOST;
    esp_vfs_fat_mount_config_t mc = {.format_if_mount_failed = false, .max_files = 6, .allocation_unit_size = 16 * 1024};
    err = esp_vfs_fat_sdspi_mount(SD_ROOT, &host, &slot, &mc, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sd mount: %s", esp_err_to_name(err));
        spi_bus_free(SPI2_HOST);
        s_spi_bus = false;
        s_card = NULL;
        UNLOCK();
        return err == ESP_ERR_NOT_FOUND || err == ESP_ERR_TIMEOUT ? -3 : -4;    // -3: no card, -4: not FAT / other
    }
    s_sd_up = true;
    UNLOCK();
    return 0;
}

void hw_sd_unmount(void)
{
    LOCK();
    if (s_sd_up) {
        esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card);
        s_card = NULL;
        s_sd_up = false;
        if (s_spi_bus) { spi_bus_free(SPI2_HOST); s_spi_bus = false; }
    }
    UNLOCK();
}

bool hw_sd_mounted(void) { return s_sd_up; }

int hw_sd_info(int *total_mb, int *free_mb)
{
    if (total_mb) *total_mb = 0;
    if (free_mb) *free_mb = 0;
    if (!s_sd_up) return 0;
    uint64_t t = 0, f = 0;
    if (esp_vfs_fat_info(SD_ROOT, &t, &f) == ESP_OK) {
        if (total_mb) *total_mb = (int)(t >> 20);
        if (free_mb) *free_mb = (int)(f >> 20);
    }
    return 1;
}


// ---------------------------------------------------------------- buses on free pins

// Claims a list of pins for a bus (all must be usable and distinct). -1 if one is not available.
static int claim(const int *pins, const char *const *labels, int n)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0) continue;
        if (!hw_pin_usable(pins[i])) return -1;
        for (int j = 0; j < i; j++) if (pins[j] == pins[i]) return -1;
    }
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0) continue;
        pwm_stop(pins[i]);
        s_mode[pins[i]] = -1;
        gpio_reset_pin(pins[i]);
        s_owner[pins[i]] = labels[i];
    }
    return 0;
}

static void release(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0) continue;
        s_owner[pins[i]] = NULL;
        gpio_reset_pin(pins[i]);
    }
}

// ---- I2C
static i2c_master_bus_handle_t s_i2c;
static int s_i2c_pins[2] = {-1, -1}, s_i2c_khz;

int hw_i2c_open(int sda, int scl, int khz)
{
    LOCK();
    int r = 0;
    if (s_i2c) r = -3;
    else if (khz < 10 || khz > 1000) r = -2;
    else {
        static const char *const lab[2] = {"I2C SDA", "I2C SCL"};
        int pins[2] = {sda, scl};
        if (sda < 0 || scl < 0 || claim(pins, lab, 2) < 0) r = -1;
        else {
            i2c_master_bus_config_t bc = {.i2c_port = -1, .sda_io_num = sda, .scl_io_num = scl,
                                          .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7};
            bc.flags.enable_internal_pullup = true;
            if (i2c_new_master_bus(&bc, &s_i2c) != ESP_OK) { s_i2c = NULL; release(pins, 2); r = -4; }
            else { s_i2c_pins[0] = sda; s_i2c_pins[1] = scl; s_i2c_khz = khz; }
        }
    }
    UNLOCK();
    return r;
}

void hw_i2c_close(void)
{
    LOCK();
    if (s_i2c) { i2c_del_master_bus(s_i2c); s_i2c = NULL; release(s_i2c_pins, 2); s_i2c_pins[0] = s_i2c_pins[1] = -1; }
    UNLOCK();
}

bool hw_i2c_is_open(void) { return s_i2c != NULL; }

int hw_i2c_scan(uint8_t *found, int max)
{
    if (!s_i2c) return -1;
    LOCK();
    int n = 0;
    for (int a = 0x08; a <= 0x77; a++) {
        if (i2c_master_probe(s_i2c, a, 30) == ESP_OK) { if (found && n < max) found[n] = a; n++; }
    }
    UNLOCK();
    return found && n > max ? max : n;
}

// One transaction with a temporary device handle, so any address can be used.
static int i2c_xfer(int addr, const uint8_t *w, int wlen, uint8_t *r, int rlen)
{
    if (!s_i2c) return -1;
    if (addr < 0 || addr > 0x7F || wlen < 0 || rlen < 0 || (wlen == 0 && rlen == 0)) return -2;
    LOCK();
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = (uint16_t)addr,
                              .scl_speed_hz = (uint32_t)s_i2c_khz * 1000};
    i2c_master_dev_handle_t dev;
    int res = -3;
    if (i2c_master_bus_add_device(s_i2c, &dc, &dev) == ESP_OK) {
        esp_err_t e;
        if (wlen && rlen) e = i2c_master_transmit_receive(dev, w, wlen, r, rlen, 200);
        else if (wlen) e = i2c_master_transmit(dev, w, wlen, 200);
        else e = i2c_master_receive(dev, r, rlen, 200);
        res = e == ESP_OK ? 0 : -4;         // -4: no acknowledge or bus error
        i2c_master_bus_rm_device(dev);
    }
    UNLOCK();
    return res;
}

int hw_i2c_write(int addr, const uint8_t *data, int len) { return i2c_xfer(addr, data, len, NULL, 0); }
int hw_i2c_read(int addr, uint8_t *data, int len) { return i2c_xfer(addr, NULL, 0, data, len); }
int hw_i2c_write_read(int addr, const uint8_t *w, int wlen, uint8_t *r, int rlen) { return i2c_xfer(addr, w, wlen, r, rlen); }

// ---- UART 1 and 2
static bool s_uart_up[3];
static int s_uart_pins[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};

int hw_uart_open(int port, int tx, int rx, int baud)
{
    if (port < 1 || port > 2 || baud < 300 || baud > 2000000 || (tx < 0 && rx < 0)) return -2;
    LOCK();
    int r = 0;
    if (s_uart_up[port]) r = -3;
    else {
        static const char *const lab[3][2] = {{"", ""}, {"UART1 TX", "UART1 RX"}, {"UART2 TX", "UART2 RX"}};
        int pins[2] = {tx, rx};
        if (claim(pins, lab[port], 2) < 0) r = -1;
        else {
            uart_config_t uc = {.baud_rate = baud, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                                .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
            if (uart_driver_install((uart_port_t)port, 2048, 0, 0, NULL, 0) != ESP_OK) { release(pins, 2); r = -4; }
            else if (uart_param_config((uart_port_t)port, &uc) != ESP_OK ||
                     uart_set_pin((uart_port_t)port, tx < 0 ? UART_PIN_NO_CHANGE : tx, rx < 0 ? UART_PIN_NO_CHANGE : rx,
                                  UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
                uart_driver_delete((uart_port_t)port); release(pins, 2); r = -4;
            } else { s_uart_up[port] = true; s_uart_pins[port][0] = tx; s_uart_pins[port][1] = rx; }
        }
    }
    UNLOCK();
    return r;
}

void hw_uart_close(int port)
{
    if (port < 1 || port > 2) return;
    LOCK();
    if (s_uart_up[port]) {
        uart_driver_delete((uart_port_t)port);
        s_uart_up[port] = false;
        release(s_uart_pins[port], 2);
        s_uart_pins[port][0] = s_uart_pins[port][1] = -1;
    }
    UNLOCK();
}

bool hw_uart_is_open(int port) { return port >= 1 && port <= 2 && s_uart_up[port]; }

int hw_uart_write(int port, const uint8_t *data, int len)
{
    if (!hw_uart_is_open(port) || len < 0) return -1;
    return uart_write_bytes((uart_port_t)port, data, len);
}

int hw_uart_read(int port, uint8_t *data, int max, int timeout_ms)
{
    if (!hw_uart_is_open(port) || max < 0) return -1;
    if (timeout_ms < 0) timeout_ms = 0;
    if (timeout_ms > 10000) timeout_ms = 10000;
    return uart_read_bytes((uart_port_t)port, data, max, pdMS_TO_TICKS(timeout_ms));
}

// ---- SPI master on SPI3
static bool s_spi_up;
static spi_device_handle_t s_spi_dev;
static int s_spi_pins[4] = {-1, -1, -1, -1};

int hw_spi_open(int sck, int mosi, int miso, int cs, int khz, int mode)
{
    LOCK();
    int r = 0;
    if (s_spi_up) r = -3;
    else if (khz < 1 || khz > 40000 || mode < 0 || mode > 3) r = -2;
    else {
        static const char *const lab[4] = {"SPI SCK", "SPI MOSI", "SPI MISO", "SPI CS"};
        int pins[4] = {sck, mosi, miso, cs};
        if (sck < 0 || (mosi < 0 && miso < 0) || claim(pins, lab, 4) < 0) r = -1;
        else {
            spi_bus_config_t bc = {.mosi_io_num = mosi, .miso_io_num = miso, .sclk_io_num = sck, .quadwp_io_num = -1,
                                   .quadhd_io_num = -1, .max_transfer_sz = 256};
            spi_device_interface_config_t dc = {.clock_speed_hz = khz * 1000, .mode = mode, .spics_io_num = cs, .queue_size = 1};
            if (spi_bus_initialize(SPI3_HOST, &bc, SPI_DMA_CH_AUTO) != ESP_OK) { release(pins, 4); r = -4; }
            else if (spi_bus_add_device(SPI3_HOST, &dc, &s_spi_dev) != ESP_OK) { spi_bus_free(SPI3_HOST); release(pins, 4); r = -4; }
            else {
                s_spi_up = true;
                memcpy(s_spi_pins, pins, sizeof(pins));
                if (cs < 0) { /* the caller drives chip select */ }
            }
        }
    }
    UNLOCK();
    return r;
}

void hw_spi_close(void)
{
    LOCK();
    if (s_spi_up) {
        spi_bus_remove_device(s_spi_dev);
        spi_bus_free(SPI3_HOST);
        s_spi_up = false;
        release(s_spi_pins, 4);
        for (int i = 0; i < 4; i++) s_spi_pins[i] = -1;
    }
    UNLOCK();
}

bool hw_spi_is_open(void) { return s_spi_up; }

int hw_spi_transfer(const uint8_t *tx, uint8_t *rx, int len)
{
    if (!s_spi_up) return -1;
    if (len < 1 || len > 256) return -2;
    uint8_t *t = heap_caps_malloc(len, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    uint8_t *r = heap_caps_malloc(len, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    int res = -3;
    if (t && r) {
        if (tx) memcpy(t, tx, len); else memset(t, 0xFF, len);
        spi_transaction_t tr = {.length = (size_t)len * 8, .tx_buffer = t, .rx_buffer = r};
        LOCK();
        res = spi_device_transmit(s_spi_dev, &tr) == ESP_OK ? 0 : -4;
        UNLOCK();
        if (res == 0 && rx) memcpy(rx, r, len);
    }
    free(t); free(r);
    return res;
}
