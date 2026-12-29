SET(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -march=native")

add_app_exec(deepwalk)

# Keep stack traces usable for perf.
target_compile_options(deepwalk PRIVATE -fno-omit-frame-pointer -fno-optimize-sibling-calls)
target_link_options(deepwalk PRIVATE -Wl,--build-id)
