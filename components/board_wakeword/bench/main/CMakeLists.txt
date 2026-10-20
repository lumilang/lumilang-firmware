# @req AUD-2. The model is fetched at its pinned commit and embedded; nothing of it is committed.
include(${CMAKE_CURRENT_LIST_DIR}/../../../../tools/fetchdep.cmake)
fetchdep(${CMAKE_CURRENT_LIST_DIR}/../../deps/wake-word-models.json)
idf_component_register(SRCS "bench_main.c" "../../../board_audio/bench/main/bench_open.c" INCLUDE_DIRS "../../../board_audio/bench/main" REQUIRES board_wakeword board_audio board_io
                       EMBED_FILES "${wake-word-models_SOURCE_DIR}/models/v2/okay_nabu.tflite")
