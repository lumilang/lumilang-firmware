# @req HW-64. Display and touch bring-up for panel/ and probe/ alike: each adds this directory to
# EXTRA_COMPONENT_DIRS and links the rows of board_io_panel.c's driver table its Kconfig leaves on (HW-97).
# board_io_line.c is host-only for now; an image takes it by adding its field table (setupfields.py line-fields) to tools/firmware_headers.py.
idf_component_register(
    SRCS "board_io_select.c" "board_io_st7701.c" "board_io_i2c.c" "board_io_revision_i2c.c" "board_io_bus.c" "board_io_panel.c"
         "board_io_rgb.c" "board_io_dsi.c" "board_io_frame_gate.c" "board_io_ppa_recovery.c" "board_io_touch.c" "board_io_chsc6x.c"
         "board_io_expander.c" "board_io_expander_map.c" "board_io_expander_lines.c" "board_io_init.c" "board_io_orient.c" "board_io_power.c" "board_io_out.c" "board_io_part.c" "board_io_backlight.c" "board_io_backlight_ledc.c" "board_io_wake.c" "board_io_revision.c" "epd_panel.c"
         "board_io_screen.c" "board_io_flush_cost.c" "board_io_verdict.c" "board_io_caps.c" "dcs_panel.c" "board_io_sequences.c" "board_io_letter.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_lcd esp_driver_i2c espressif__esp_lcd_touch
    PRIV_REQUIRES pthread esp_driver_gpio esp_driver_ledc esp_driver_ppa esp_driver_spi esp_hw_support esp_mm esp_timer log nvs_flash)

# @req HW-93. WORKAROUND(esp-idf#19096): this configure-time patch of IDF's ppa_srm.c and its tripwire -- remove when ESP-IDF >= v6.1.1; tracking: display-fleet#2662
# IDF v6.1's workaround for the ESP32-P4 2D-DMA losing the end event of a small last block (DIG-734) reads the
# unturned block sizes, so a quarter-turn job can lose its end (esp-idf#19096); 469aa16c3 fixes it upstream, past v6.1.
# Applied to the IDF tree at configure time, idempotently as cap_wasm does: a context that matches neither the old nor the new
# source fails the configure, as a silent no-op would build an image without the fix. A tree that cannot be written warns:
# board_io_ppa_may_lose_end() still keeps the jobs the fix is for off the PPA.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND IDF_TARGET STREQUAL "esp32p4")
    # ppa_reset() in board_io_dsi.c ends a hung job in the driver's own structures, which only its private header declares.
    target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/esp_driver_ppa/src")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_driver_dma idf::esp_hal_dma idf::esp_hal_ppa)
    set(patch_file "${CMAKE_CURRENT_LIST_DIR}/patches/0001-esp-idf-ppa-srm-quarter-turn-fifo-workaround.patch")
    execute_process(COMMAND git apply --check -p1 "${patch_file}" WORKING_DIRECTORY "$ENV{IDF_PATH}"
                    RESULT_VARIABLE needs_apply OUTPUT_QUIET ERROR_QUIET)
    if(needs_apply EQUAL 0)
        execute_process(COMMAND git apply -p1 "${patch_file}" WORKING_DIRECTORY "$ENV{IDF_PATH}" RESULT_VARIABLE apply_rc)
        if(apply_rc EQUAL 0)
            file(WRITE "$ENV{IDF_PATH}/components/esp_driver_ppa/src/.display-fleet-patched" "display-fleet#2662\n")
            message(STATUS "board_io: applied the PPA quarter-turn workaround to IDF's ppa_srm.c")
        else()
            message(WARNING "board_io: IDF's ppa_srm.c cannot be patched here; only the PPA job guard protects quarter turns")
        endif()
    else()
        execute_process(COMMAND git apply --check -R -p1 "${patch_file}" WORKING_DIRECTORY "$ENV{IDF_PATH}"
                        RESULT_VARIABLE already_applied OUTPUT_QUIET ERROR_QUIET)
        if(already_applied EQUAL 0 AND EXISTS "$ENV{IDF_PATH}/components/esp_driver_ppa/src/.display-fleet-patched")
            message(STATUS "board_io: the PPA quarter-turn workaround was applied to IDF's ppa_srm.c by an earlier build here")
        elseif(already_applied EQUAL 0)
            message(WARNING "esp-idf already contains 469aa16c3: remove the PPA workaround (display-fleet#2662): git grep 'WORKAROUND(esp-idf#19096)'")
        else()
            message(FATAL_ERROR "board_io: ${patch_file} matches neither the old nor the patched ppa_srm.c of $ENV{IDF_PATH}: "
                                "IDF moved under it; drop the patch if 469aa16c3 is in, else re-derive it")
        endif()
    endif()
endif()
