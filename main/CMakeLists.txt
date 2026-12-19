set(ASSET_DIR "assets")
idf_component_register(SRCS "main.c" "vga.c" "pie.S" "gfx.c" "comp.c" "input.c" "serial.c" "perf.c"
                            "wm.c" "ui.c" "menu.c" "shell.c" "dlg.c" "apps.c" "apps_basic.c"
                            "storage.c" "app_loader.c" "app_files.c" "app_editor.c" "app_misc.c" "app_sheet.c" "app_write.c" "net.c" "app_net.c" "app_browser.c" "bevelcss.c" "app_pins.c" "app_hwsettings.c" "joystick.c" "display.c" "lcd.c" "usb_storage.c" "app_pins_bus.c" "png.c" "jpeg.c" "layout_gen.c" "clock.c" "ftpd.c" "app_ftp.c" "img_preview.c" "hw.c" "bvv.c" "video.c"
                            "diag.c" "usb_input.c" "${ASSET_DIR}/assets_gen.c"
                       INCLUDE_DIRS "." "${ASSET_DIR}"
                       REQUIRES esp_lcd esp_driver_pcnt esp_driver_gpio esp_driver_uart esp_psram spi_flash
                                esp_timer esp_hw_support fatfs wear_levelling vfs xtensa mbedtls esp_app_format usb esp_wifi esp_netif esp_event nvs_flash esp_http_client esp-tls esp_driver_ledc esp_driver_spi esp_driver_sdspi sdmmc esp_adc esp_rom esp_driver_i2c esp_driver_uart esp_lcd
                       EMBED_FILES "../disk/Documents/Welcome.txt" "../disk/Pictures/Bevel.bmp"
                                   "../disk/Apps/Snake.elf" "../disk/Apps/Hello.elf" "../disk/Apps/CrashTest.elf" "../disk/Apps/Doom.elf"
                                   "../disk/Apps/GpioDemo.elf" "../disk/Apps/NetDemo.elf" "../disk/Apps/SdDemo.elf" "../disk/Apps/I2cDemo.elf")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)

