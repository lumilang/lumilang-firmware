# @req AUD-1. Optional: no panel or probe image adds this directory to EXTRA_COMPONENT_DIRS; bench/ is the one image that does.
idf_component_register(
    SRCS "board_audio_config.c" "board_audio_samples.c" "board_audio_privacy.c" "board_audio.c" "board_audio_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES board_io esp_codec_dev esp_driver_i2s esp_driver_gpio esp_driver_dac
    PRIV_REQUIRES log)
