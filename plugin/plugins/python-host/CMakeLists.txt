# The Python app host (PLG-103): one source, no embedded app; the app arrives as stored bytes.
idf_component_register(SRCS "python_host.c"
                       REQUIRES plug cap_python heap json_stream log lumilang)
# Runs when an app opens or a question is answered: -Os in every image, as json_stream.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
