# classical.lumi.json is in no image: benchmarks/ceiling-set.json measures it, and that set is frozen by its bytes.
idf_component_register(
    SRCS "clock_faces.c"
    REQUIRES plug cap_keep cap_time
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="clock-faces")
idf_component_get_property(plug_directory plug COMPONENT_DIR)
include("${plug_directory}/plug_documents.cmake")
plug_documents("landscape.lumi.json" "drums.lumi.json")
# The whole plaza holds 63 KB of tree: a chip without PSRAM gets one of 34 KB without people and trees.
if(CONFIG_SPIRAM)
    plug_documents("plaza.lumi.json")
else()
    plug_documents("plaza_small.lumi.json")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SMALL_PLAZA)
endif()
# Every e-paper board is an S3 board.
if(CONFIG_IDF_TARGET_ESP32S3)
    plug_documents("paper.lumi.json")
else()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NO_PAPER)
endif()
