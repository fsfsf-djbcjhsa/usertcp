file(GLOB LIB_SOURCES "*.cc")

add_library(usertcp_debug STATIC ${LIB_SOURCES})

add_library(usertcp_sanitized EXCLUDE_FROM_ALL STATIC ${LIB_SOURCES})
target_compile_options(usertcp_sanitized PUBLIC ${SANITIZING_FLAGS})

add_library(usertcp_optimized EXCLUDE_FROM_ALL STATIC ${LIB_SOURCES})
target_compile_options(usertcp_optimized PUBLIC -O2 -DNDEBUG)
