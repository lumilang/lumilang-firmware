idf_component_register(SRCS "cap_wasm.c" INCLUDE_DIRS "include"
                       REQUIRES espressif__wasm-micro-runtime pthread esp_timer)

# Make WAMR say what an allocation is for. Without this the linear memory
# bypasses the allocator handed to wasm_runtime_full_init() and goes through
# os_mmap(), which on this port is heap_caps_malloc() of the *unrounded* size
# while the interpreter bounds-checks against the size rounded up to 4 KiB;
# cap_wasm.c's header comment has the details. With it, the linear memory
# arrives through the same hook tagged Alloc_For_LinearMemory, sized as the
# runtime believes it is - which is also what lets the hook put it in PSRAM
# on a board that has some. It is a build-wide define because the component's
# own config.h reads it and a managed component is not ours to edit.
idf_build_set_property(COMPILE_DEFINITIONS "-DWASM_MEM_ALLOC_WITH_USAGE=1" APPEND)
