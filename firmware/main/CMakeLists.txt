idf_component_register(
    SRCS "main.c" "board.c" "protocol.c" "ui.c" "scene.c" "sound.c"
         "fonts/muse_font_cjk_16.c"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_spi esp_driver_usb_serial_jtag
             esp_lcd esp_timer freertos log)
# The Unifont table is big generated data; its warnings aren't ours.
set_source_files_properties("fonts/muse_font_cjk_16.c" PROPERTIES COMPILE_OPTIONS "-w")
