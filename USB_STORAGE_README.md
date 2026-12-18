# USB flash drive support (ESP32-S3 / Bevel OS)

This change adds USB Mass Storage Class (MSC) support alongside the existing HID
keyboard/mouse host driver. It uses Espressif's `espressif/usb_host_msc` component.

## How to use

1. Build and flash Bevel OS with ESP-IDF 5.5.x or a compatible newer release.
2. Connect a USB flash drive to the board's USB host connector. The board must
   provide sufficient 5 V current to the drive.
3. Use FAT16 or FAT32. NTFS and exFAT are not supported by this FatFS mount path.
4. Open **Files**. When the drive is mounted, a **USB Drive** directory appears
   at the root of `/disk`. Open it to browse the contents of the flash drive.
5. Press **F5** in Files after plugging in or removing a drive to refresh the list.
6. Use the normal file operations to read, create, copy, rename and delete files.

The USB volume is mounted at `/usb0`. The internal flash volume remains at `/disk`.
Only one USB storage device is mounted at a time. The USB drive must not be
removed while a file is being written; use the OS file operations and wait for
them to finish before unplugging it.

## Build

The Component Manager will fetch `espressif/usb_host_msc` from the manifest:

```sh
idf.py reconfigure
idf.py build
idf.py -p PORT flash monitor
```

The MSC driver registers a separate USB host client. It does not call
`usb_host_install()` again; the existing USB host library task remains the
single owner of the host controller event loop. The existing HID driver remains
responsible for keyboard and mouse input.

## Limitations

- FAT16/FAT32 only; no exFAT or NTFS.
- One flash drive at a time.
- The existing USB controller endpoint budget still applies. A hub plus several
  composite devices may exceed the ESP32-S3 USB host's endpoint capacity.
- Hot-unplug during a write can corrupt the file system, as with any FAT volume.
