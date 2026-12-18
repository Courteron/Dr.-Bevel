// USB flash drives. The ESP-IDF mass-storage class driver (usb_host_msc) presents the drive as a FAT volume; this file
// mounts it under /usb when it is plugged in and unmounts it when it is unplugged or ejected.
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "usb/usb_host.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "usb_storage.h"
#include "os.h"

static const char *TAG = "usbmsc";

typedef struct { int kind; uint8_t addr; msc_host_device_handle_t dev; } msc_ev_t;
static QueueHandle_t s_q;
static msc_host_device_handle_t s_dev;
static msc_host_vfs_handle_t s_vfs;
static volatile bool s_mounted;
static volatile int s_present;
static char s_name[48];

static void msc_cb(const msc_host_event_t *ev, void *arg)
{
    msc_ev_t e = {.kind = ev->event};
    if (ev->event == MSC_DEVICE_CONNECTED) e.addr = ev->device.address;
    else e.dev = ev->device.handle;
    xQueueSend(s_q, &e, 0);
}

static void unmount_now(void)
{
    if (s_vfs) { msc_host_vfs_unregister(s_vfs); s_vfs = NULL; }
    if (s_dev) { msc_host_uninstall_device(s_dev); s_dev = NULL; }
    s_mounted = false;
    s_name[0] = 0;
}

static void msc_task(void *arg)
{
    msc_ev_t e;
    for (;;) {
        if (xQueueReceive(s_q, &e, portMAX_DELAY) != pdTRUE) continue;
        if (e.kind == MSC_DEVICE_CONNECTED) {
            s_present = 1;
            if (s_dev) { ESP_LOGW(TAG, "a drive is already mounted: the second one is ignored"); continue; }
            vTaskDelay(pdMS_TO_TICKS(300));                       // let the drive spin up
            msc_host_device_handle_t dev;
            if (msc_host_install_device(e.addr, &dev) != ESP_OK) { ESP_LOGW(TAG, "could not open the drive"); continue; }
            esp_vfs_fat_mount_config_t mc = {.format_if_mount_failed = false, .max_files = 6, .allocation_unit_size = 16 * 1024};
            esp_err_t err = msc_host_vfs_register(dev, USB_ROOT, &mc, &s_vfs);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "mount failed: %s (not FAT?)", esp_err_to_name(err));
                msc_host_uninstall_device(dev);
                continue;
            }
            s_dev = dev;
            s_mounted = true;
            msc_host_device_info_t info;
            s_name[0] = 0;
            if (msc_host_get_device_info(dev, &info) == ESP_OK) {
                int n = 0;
                for (int i = 0; i < 40 && info.iProduct[i] && n < (int)sizeof(s_name) - 1; i++) s_name[n++] = info.iProduct[i] < 128 ? (char)info.iProduct[i] : '?';
                s_name[n] = 0;
            }
            ESP_LOGI(TAG, "USB drive mounted at %s", USB_ROOT);
        } else if (e.kind == MSC_DEVICE_DISCONNECTED) {
            s_present = 0;
            if (s_dev == e.dev) { ESP_LOGI(TAG, "USB drive removed"); unmount_now(); }
        }
    }
}

void usb_storage_start(void)
{
    s_q = xQueueCreate(6, sizeof(msc_ev_t));
    msc_host_driver_config_t cfg = {.create_backround_task = true, .task_priority = 5, .stack_size = 4096, .core_id = SYS_CORE,
                                    .callback = msc_cb};
    if (msc_host_install(&cfg) != ESP_OK) { ESP_LOGE(TAG, "mass-storage driver did not start"); return; }
    xTaskCreatePinnedToCore(msc_task, "usb_msc", 4096, NULL, 4, NULL, SYS_CORE);
}

bool usb_storage_mounted(void) { return s_mounted; }
int usb_storage_present(void) { return s_present; }
const char *usb_storage_name(void) { return s_name; }

bool usb_storage_eject(void)
{
    if (!s_mounted) return false;
    unmount_now();
    s_present = 0;
    return true;
}
