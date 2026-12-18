// USB flash drives (mass storage class). One drive at a time is mounted, read/write, as /usb.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define USB_ROOT "/usb"

void usb_storage_start(void);               // after the USB host library is running
bool usb_storage_mounted(void);
int  usb_storage_present(void);             // 1 if a mass-storage device is attached (mounted or not): keeps the USB port watchdog quiet
bool usb_storage_eject(void);               // unmounts (writes everything out first); the drive can then be unplugged
const char *usb_storage_name(void);         // "Vendor Product" of the mounted drive, or ""
