idf_component_register(
    SRCS "clock_faces.c"
    REQUIRES plug cap_time
    # One per face. Adding a fifth is a line here and a row in the table at
    # the top of clock_faces.c, and nothing else.
    EMBED_TXTFILES "halo.lumi.json" "orbit.lumi.json" "neonsweep.lumi.json"
                   "recede.lumi.json" "classical.lumi.json"
)
