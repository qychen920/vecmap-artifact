cmake_minimum_required(VERSION 3.16)
project(vmap_user LANGUAGES CXX)

# libvmap_user.a: vmap_vpf together with the vmap-ul runtime below it.
set(VMAP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/vmap-ul" CACHE PATH "vmap-ul runtime")
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
find_package(Threads REQUIRED)

add_library(vmap_user STATIC src/vmap.cpp ${VMAP_DIR}/vmap.cpp)
target_compile_features(vmap_user PUBLIC cxx_std_17)
target_compile_definitions(vmap_user PRIVATE VMAP_LOG_LEVEL=0)
target_include_directories(vmap_user PUBLIC include PRIVATE ${VMAP_DIR})
target_link_libraries(vmap_user PUBLIC Threads::Threads)
set_target_properties(vmap_user PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The test replaces ioctl, so it needs neither the kernel nor the module.
enable_testing()
add_executable(test_vmap tests/test_vmap.cpp)
target_include_directories(test_vmap PRIVATE ${VMAP_DIR})
target_link_libraries(test_vmap PRIVATE vmap_user)
add_test(NAME test_vmap COMMAND test_vmap)
add_test(NAME test_vmap_always COMMAND ${CMAKE_COMMAND} -E env VMAP_POLICY=always $<TARGET_FILE:test_vmap>)
