# The contract file itself lives in plugin/host/contract/ and is compiled from
# there rather than copied here. That is the whole point of this plugin: the
# cases the host harness runs against its doubles and the cases the device runs
# against the real capabilities have to be the same bytes, or the comparison
# proves nothing. CAP_CONTRACT_HOST is deliberately not defined, which leaves
# out the cases that need a world only the host can arrange.
#
# REALPATH because plugc composes a set by symlinking each component into the
# set directory, so a path relative to this file would be resolved against the
# symlink and land outside the tree. Resolving it first is the difference
# between reusing the harness's file and quietly not building.
get_filename_component(CONTRACT_DIR "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(CONTRACT_DIR "${CONTRACT_DIR}/../../host/contract")

idf_component_register(
    SRCS "cap_contract_plugin.c" "${CONTRACT_DIR}/cap_contract.c"
    INCLUDE_DIRS "${CONTRACT_DIR}"
    REQUIRES plug cap_control cap_https cap_ssdp cap_store cap_tcp cap_time cap_tls cap_wasm
)
