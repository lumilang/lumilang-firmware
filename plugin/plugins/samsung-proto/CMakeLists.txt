# The half of the Samsung remote with no device in it - key names, the wire
# messages, the replies, the token lifecycle. It was inside samsung-tv until
# a second plugin needed it (samsung-tv-wasm's shim, which parses the TV's
# first message on the host side), and a plugin may not include another
# plugin's header. JSON is read with json-stream, a panel component (PLG-59).
idf_component_register(
    SRCS "samsung_proto.c" "samsung_proto_plug.c"
    INCLUDE_DIRS "include"
    REQUIRES plug json_stream)
