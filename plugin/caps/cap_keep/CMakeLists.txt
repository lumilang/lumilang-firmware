# The one component in the plugin tree that is allowed to include nvs.h.
# Everything a plugin keeps comes through cap_keep.c, which is what makes
# "a plugin cannot open the panel's namespace" a property of the build rather
# than a request in a comment.
idf_component_register(
    SRCS "cap_keep.c"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash
    PRIV_REQUIRES esp_timer
)
