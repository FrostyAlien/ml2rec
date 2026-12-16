# The VRS writer and reader core, compiled from VRS's sources without VRS's own CMake:
# its top-level project requires libpng, libjpeg and TurboJPEG, which only vrs_utils uses.
set(VRS_DIR ${vrs_SOURCE_DIR})
file(GLOB VRS_CORE_SOURCES
  ${VRS_DIR}/vrs/*.cpp
  ${VRS_DIR}/vrs/helpers/*.cpp
  ${VRS_DIR}/vrs/os/*.cpp
  ${VRS_DIR}/vrs/oss/logging/*.cpp
  ${VRS_DIR}/vrs/utils/xxhash/*.cpp)
# Semaphore needs boost::interprocess and nothing in the core uses it.
list(FILTER VRS_CORE_SOURCES EXCLUDE REGEX ".*_fb\\.cpp$|.*/os/Semaphore\\.cpp$")

add_library(vrs_core STATIC ${VRS_CORE_SOURCES})
target_include_directories(vrs_core PUBLIC ${VRS_DIR} ${VRS_DIR}/vrs/oss)
target_compile_definitions(vrs_core PUBLIC OSS_BUILD_MODE)
# VRS's vrs/utils/xxhash/xxhash.h uses uint64_t without including <cstdint>; GCC 13+ libstdc++
# no longer pulls it in transitively.
target_compile_options(vrs_core PRIVATE -w -include stdint.h)
find_package(Threads REQUIRED)
target_link_libraries(vrs_core
  PUBLIC fmt::fmt ml2rec_rapidjson Threads::Threads
  PRIVATE ml2rec_lz4 ml2rec_zstd ml2rec_xxhash Boost::uuid)
if(ANDROID)
  target_link_libraries(vrs_core PUBLIC log)
endif()
