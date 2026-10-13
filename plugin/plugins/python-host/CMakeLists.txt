# The Python app host (PLG-103): one source, no embedded app; the app arrives as stored bytes.
idf_component_register(SRCS "python_host.c"
                       REQUIRES plug cap_python heap log)
