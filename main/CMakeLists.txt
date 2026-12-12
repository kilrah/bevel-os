set(ASSET_DIR "assets")

# The two boards differ in what is wired to them, so each brings its own display driver and its own
# peripherals. Everything else - window manager, compositor, apps, drive, network - is common code
# that asks board.h what the board has.
if(IDF_TARGET STREQUAL "esp32s3")
    # ESP32-S3 VGA devkit: the LCD-peripheral scan-out, the PIE kernels that fill it, and the
    # self-test that measures the sync signals on the pins
    set(BOARD_SRCS "display_vga.c" "vga.c" "pie.S" "diag.c")
    set(BOARD_REQUIRES esp_driver_uart esp_driver_pcnt esp_driver_ledc esp_driver_rmt xtensa)
else()
    # Guition JC1060P470-V2: MIPI-DSI panel, capacitive touch, camera connector, wired Ethernet,
    # microSD on the second SDMMC slot
    set(BOARD_SRCS "display_dsi.c" "touch.c" "app_camera.c")
    set(BOARD_REQUIRES esp_driver_ledc esp_driver_rmt esp_driver_sdmmc sdmmc esp_mm esp_eth riscv espressif__esp_video)
endif()

# Audio (I2S mixer) and the RTC on I2C are compiled for both boards: on the S3 they are asked for and
# answer "no such hardware" (board.h: BOARD_HAS_AUDIO, BOARD_HAS_RTC), which keeps the program API,
# the Settings sliders and the taskbar clock the same shape on both.
idf_component_register(SRCS "main.c" "boot.c" "board.c" "audio.c" "clock.c" ${BOARD_SRCS}
                            "gfx.c" "comp.c" "input.c" "layout_gen.c" "serial.c" "perf.c"
                            "wm.c" "ui.c" "menu.c" "shell.c" "dlg.c" "apps.c" "apps_basic.c"
                            "storage.c" "usb_storage.c" "usb_media.c" "app_loader.c" "app_files.c" "app_editor.c" "app_misc.c" "net.c" "remote.c" "remote_files.c" "app_net.c" "app_calc.c" "app_periph.c" "app_http.c"
                            "usb_input.c" "sysstats.c" "${ASSET_DIR}/assets_gen.c"
                       INCLUDE_DIRS "." "${ASSET_DIR}"
                       REQUIRES esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_usb_serial_jtag
                                esp_psram spi_flash
                                esp_timer esp_hw_support fatfs wear_levelling vfs mbedtls esp_app_format
                                esp_wifi esp_netif esp_event nvs_flash esp_http_client esp_http_server esp-tls
                                ${BOARD_REQUIRES})
# The drive is not in the firmware: disk/ is written to the storage partition as its own image, with
#   idf.py -p PORT storage-flash        (tools/flash.ps1 -Disk)
# which replaces everything on the drive. disk/Apps/<target> holds the programs built for this CPU
# (tools/build_apps.sh, tools/build_doom.sh): tools/stage_disk.py puts them in /Apps and leaves the
# other CPU's out, and tools/mkdiskimg.py makes the wear-levelled FAT image the firmware mounts. The image is made only for that command, not by a normal build.
idf_build_get_property(python PYTHON)
idf_build_get_property(idf_path IDF_PATH)
partition_table_get_partition_info(storage_size "--partition-name storage" "size")
set(staged "${CMAKE_BINARY_DIR}/disk")
set(storage_image "${CMAKE_BINARY_DIR}/storage.bin")
add_custom_target(disk_image
    COMMAND "${python}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/stage_disk.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/../disk" "${IDF_TARGET}" "${staged}"
    COMMAND ${CMAKE_COMMAND} -E env "IDF_PATH=${idf_path}"
            "${python}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/mkdiskimg.py" "${staged}" "${storage_image}"
            --partition_size ${storage_size} --sector_size ${CONFIG_WL_SECTOR_SIZE}
    COMMENT "Drive image from disk/ for ${IDF_TARGET}"
    VERBATIM)
esp_partition_register_target(storage "${storage_image}" DEPENDS disk_image)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
if(NOT IDF_TARGET STREQUAL "esp32s3")
    # The drawing loops run from cached memory, and where they fall across cache lines changed text and
    # fill speed by 20% from one build to the next, with no change to the code that was measured.
    set_source_files_properties(gfx.c comp.c display_dsi.c PROPERTIES
                                COMPILE_OPTIONS "-falign-functions=32;-falign-loops=32")
    # A fault in a loaded app's own code is caught and turned into an error dialog: every CPU exception
    # passes through app_loader.c before ESP-IDF's panic handler sees it. On the S3 the exception
    # handlers are installed per core instead (app_loader.c).
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=xt_unhandled_exception")
endif()
if(IDF_TARGET STREQUAL "esp32p4")
    # The SD card and the ESP32-C6's SDIO link share one SDMMC controller: storage.c puts a lock around
    # every command of both, held past a multi-block transfer's stop command.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=sdmmc_host_do_transaction")
endif()
