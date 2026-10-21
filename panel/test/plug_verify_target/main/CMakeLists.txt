idf_component_register(SRCS "../../test_plug_verify.c" "../../../main/plug_verify.c"
                       INCLUDE_DIRS "${FIXTURE_DIR}" "../../../main"
                       PRIV_REQUIRES mbedtls)
