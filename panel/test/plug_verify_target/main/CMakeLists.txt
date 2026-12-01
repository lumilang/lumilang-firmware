idf_component_register(SRCS "../../test_plug_verify.c" "../../../main/plug_verify.c" "../../../components/hex_text/hex_text.c"
                       INCLUDE_DIRS "${FIXTURE_DIR}" "../../../main" "../../../components/hex_text/include"
                       PRIV_REQUIRES mbedtls)
