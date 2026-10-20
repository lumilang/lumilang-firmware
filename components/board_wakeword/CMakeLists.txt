# @req AUD-2. Optional: no panel or probe image adds this directory to EXTRA_COMPONENT_DIRS; bench/ is the one image that does.
idf_component_register(
    SRCS "board_wakeword.cc" "board_wakeword_listener.c" "board_wakeword_task.c"
    INCLUDE_DIRS "include"
    REQUIRES board_audio
    PRIV_REQUIRES esp-tflite-micro esp-micro-speech-features freertos log)
# TensorFlow Lite Micro is built without exceptions or RTTI everywhere else on the target; the wrapper must be too.
target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti -fno-exceptions>)
