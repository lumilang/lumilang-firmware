# @req HW-64. Display and touch bring-up for panel/ and probe/ alike: each adds this directory to
# EXTRA_COMPONENT_DIRS and links the rows of board_io_panel.c's driver table its Kconfig leaves on (HW-97).
# board_io_line.c is host-only for now: its field table is generated from lumilang-tools' schema, which the firmware CI jobs do not check out (display-fleet#2640).
idf_component_register(
    SRCS "board_io_select.c" "board_io_st7701.c" "board_io_i2c.c" "board_io_revision_i2c.c" "board_io_bus.c" "board_io_panel.c"
         "board_io_rgb.c" "board_io_dsi.c" "board_io_touch.c" "board_io_chsc6x.c"
         "board_io_expander.c" "board_io_expander_map.c" "board_io_expander_lines.c" "board_io_init.c" "board_io_orient.c" "board_io_power.c" "board_io_revision.c" "epd_panel.c"
         "board_io_screen.c" "board_io_verdict.c" "board_io_caps.c" "dcs_panel.c" "board_io_sequences.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_lcd esp_driver_i2c espressif__esp_lcd_touch
    PRIV_REQUIRES pthread esp_driver_gpio esp_driver_ppa esp_driver_spi esp_hw_support esp_mm esp_timer log)
