cmake_minimum_required(VERSION 3.16)
project(M-Interp LANGUAGES CXX)

# Renders material images from a BTF data set that is mapped with mmap.
find_package(OpenMP REQUIRED)
find_package(ZLIB REQUIRED)

add_executable(graphics-workload applications/graphics-workload.cpp)
target_link_libraries(graphics-workload OpenMP::OpenMP_CXX ZLIB::ZLIB)
target_compile_definitions(graphics-workload PRIVATE TINYEXR_USE_MINIZ=0)
target_include_directories(graphics-workload PRIVATE applications)
target_compile_features(graphics-workload PRIVATE cxx_std_17)

# The batch of page-fault-prone loads. BATCH_LOAD_OBJECT replaces the source
# with an object that was compiled elsewhere, for example by another compiler.
set(BATCH_LOAD_OBJECT "" CACHE FILEPATH "Object file to link instead of batch_load.cpp")
if(BATCH_LOAD_OBJECT)
  target_sources(graphics-workload PRIVATE ${BATCH_LOAD_OBJECT})
  set_source_files_properties(${BATCH_LOAD_OBJECT} PROPERTIES EXTERNAL_OBJECT TRUE)
else()
  target_sources(graphics-workload PRIVATE applications/batch_load.cpp)
endif()
