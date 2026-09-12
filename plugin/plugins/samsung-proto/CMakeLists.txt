# The half of the Samsung remote with no device in it - key names, the wire
# messages, the replies, the token lifecycle. It was inside samsung-tv until
# a second plugin needed it (samsung-tv-wasm's shim, which parses the TV's
# first message on the host side because a module has no libc for cJSON to
# be built against), and a plugin may not include another plugin's header.
#
# json is an IDF component rather than a capability because everything the TV
# says is JSON and a parser is neither a network nor a hardware surface. It is
# declared in plugin.json under `uses` all the same (PLG-25).
idf_component_register(
    SRCS "samsung_proto.c" "samsung_proto_plug.c"
    INCLUDE_DIRS "include"
    REQUIRES plug)
