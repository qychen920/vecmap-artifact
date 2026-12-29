# CMakeLists.txt for BMAP static library
# 可以作为独立项目编译，也可以作为子项目被其他 CMake 项目使用

cmake_minimum_required(VERSION 3.10)
project(vmap VERSION 1.0 LANGUAGES CXX)

# 设置 C++ 标准
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 编译选项
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -O2 -fPIC")

# 可选：设置日志级别
# 0 = 关闭日志, 1 = INFO, 2 = DEBUG
# option(BMAP_LOG_LEVEL "Set BMAP log level (0-2)" 1)
# add_compile_definitions(BMAP_LOG_LEVEL=${BMAP_LOG_LEVEL})

# 源文件
set(BMAP_SOURCES
    vmap.cpp
)

# 头文件
set(BMAP_HEADERS
    vmap.hpp
)

# 创建静态库
add_library(vmap STATIC ${BMAP_SOURCES})

# 设置头文件目录（PUBLIC 表示使用此库的项目也能访问这些头文件）
target_include_directories(vmap PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>
)

# 链接 pthread（如果需要）
find_package(Threads REQUIRED)
target_link_libraries(vmap PUBLIC Threads::Threads)

# 设置输出名称（可选）
set_target_properties(vmap PROPERTIES
    OUTPUT_NAME "vmap"
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)

# 安装规则（可选）
install(TARGETS vmap
    EXPORT vmapTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)

install(FILES ${BMAP_HEADERS}
    DESTINATION include
)

install(EXPORT vmapTargets
    FILE vmapTargets.cmake
    DESTINATION lib/cmake/vmap
)

# 生成配置文件（可选，用于 find_package）
include(CMakePackageConfigHelpers)

# 生成版本文件
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/vmapConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY AnyNewerVersion
)

# 设置安装路径变量
set(INCLUDE_INSTALL_DIR include)
set(LIB_INSTALL_DIR lib)
set(CMAKE_INSTALL_DIR lib/cmake/vmap)

# 生成配置文件
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/vmapConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/vmapConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_DIR}
    PATH_VARS INCLUDE_INSTALL_DIR LIB_INSTALL_DIR
)

# 安装配置文件
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/vmapConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/vmapConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_DIR}
)

# 打印信息
message(STATUS "BMAP library configuration:")
message(STATUS "  - C++ Standard: ${CMAKE_CXX_STANDARD}")
# message(STATUS "  - Log Level: ${BMAP_LOG_LEVEL}")
message(STATUS "  - Build Type: ${CMAKE_BUILD_TYPE}")


