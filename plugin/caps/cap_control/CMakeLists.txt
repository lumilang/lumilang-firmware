idf_component_register(
    SRCS "cap_control.c"
    INCLUDE_DIRS "include"
)

# The longest reply line this reassembles, from the same target property that
# decides how long a command may be. Two different numbers for the two
# directions of one protocol is how a channel ends up able to ask a question it
# cannot hear the answer to.
if(SIM_LINE_MAX)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               CAP_CONTROL_LINE_MAX=${SIM_LINE_MAX})
endif()
