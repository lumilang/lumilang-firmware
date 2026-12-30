idf_component_register(SRCS "cap_secret.c" INCLUDE_DIRS "include" PRIV_REQUIRES cap_keep)
# A read a request at most: -Os in every image, as json_stream.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
