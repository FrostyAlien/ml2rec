# Third-party code is fetched at pinned versions and checked against SHA-256 hashes.
# Archives are cached in ML2REC_DEPS_CACHE, so the host and Android builds download once.
include(FetchContent)
set(ML2REC_DEPS_CACHE "${CMAKE_CURRENT_LIST_DIR}/../.deps-cache" CACHE PATH "Download cache")

function(ml2rec_fetch name url sha256)
  FetchContent_Declare(${name}
    URL ${url}
    URL_HASH SHA256=${sha256}
    DOWNLOAD_DIR ${ML2REC_DEPS_CACHE}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endfunction()

# VRS at a main-branch commit: the v1.4.0 release still includes <aio.h>, which the NDK lacks.
ml2rec_fetch(vrs
  https://github.com/facebookresearch/vrs/archive/b2ecc2cc90b4ae73f931abfdffea9cea0223cc68.tar.gz
  272f2ce349f5d709a24ecb4e9a66873add499984cec951c341fba25f237f60c6)
ml2rec_fetch(fmt
  https://github.com/fmtlib/fmt/releases/download/11.0.2/fmt-11.0.2.zip
  40fc58bebcf38c759e11a7bd8fdc163507d2423ef5058bba7f26280c5b9c5465)
ml2rec_fetch(lz4
  https://github.com/lz4/lz4/releases/download/v1.10.0/lz4-1.10.0.tar.gz
  537512904744b35e232912055ccf8ec66d768639ff3abe5788d90d792ec5f48b)
ml2rec_fetch(zstd
  https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz
  8c29e06cf42aacc1eafc4077ae2ec6c6fcb96a626157e0593d5e82a34fd403c1)
ml2rec_fetch(xxhash
  https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.2.tar.gz
  baee0c6afd4f03165de7a4e67988d16f0f2b257b51d0e3cb91909302a26a79c4)
ml2rec_fetch(rapidjson
  https://github.com/Tencent/rapidjson/archive/297637bc0a0f00dc504dbc1a47ebdaa577f8ae19.tar.gz
  104f57d1512da80740a3eca7d7b2acee7f749d79dbf15328ad1869c5c962011b)
ml2rec_fetch(boost
  https://github.com/boostorg/boost/releases/download/boost-1.86.0/boost-1.86.0-cmake.tar.xz
  2c5ec5edcdff47ff55e27ed9560b0a0b94b07bd07ed9928b476150e16b0efc57)

ml2rec_fetch(openxr
  https://github.com/KhronosGroup/OpenXR-SDK/archive/refs/tags/release-1.1.65.tar.gz
  27aa797baf680c5f836b6138e78e59e2f72d6becfef6d4587ed9a57756d6d3b3)
FetchContent_GetProperties(openxr)
if(NOT openxr_POPULATED)
  FetchContent_Populate(openxr)
endif()
add_library(ml2rec_openxr_headers INTERFACE)
target_include_directories(ml2rec_openxr_headers INTERFACE ${openxr_SOURCE_DIR}/include)
# XR_ML_eye_tracker is not in the Khronos headers yet; prefer a local Magic Leap C SDK if present,
# otherwise use the Khronos Apache-2.0/MIT header vendored under native/third_party/openxr.
set(ML2REC_MLSDK_DIR "$ENV{HOME}/MagicLeap/mlsdk/v1.12.0" CACHE PATH "Magic Leap C SDK")
set(ML2REC_ML_XR_HEADERS "${ML2REC_MLSDK_DIR}/samples/openxr_samples/addon_headers")
if(NOT EXISTS "${ML2REC_ML_XR_HEADERS}/XR_ML_eye_tracker.h")
  set(ML2REC_ML_XR_HEADERS "${CMAKE_CURRENT_LIST_DIR}/../third_party/openxr")
endif()
if(NOT EXISTS "${ML2REC_ML_XR_HEADERS}/XR_ML_eye_tracker.h")
  message(FATAL_ERROR "XR_ML_eye_tracker.h not found under ${ML2REC_ML_XR_HEADERS}; set ML2REC_MLSDK_DIR")
endif()
target_include_directories(ml2rec_openxr_headers INTERFACE ${ML2REC_ML_XR_HEADERS})

# fmt: static, no install rules.
set(FMT_INSTALL OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(fmt)

# Boost: only the header-only uuid library, which VRS uses for session ids.
set(BOOST_INCLUDE_LIBRARIES uuid CACHE INTERNAL "")
set(BOOST_ENABLE_CMAKE ON CACHE INTERNAL "")
set(BUILD_TESTING OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(boost)

# lz4, zstd and xxHash are small C libraries; compile their sources directly.
FetchContent_GetProperties(lz4)
if(NOT lz4_POPULATED)
  FetchContent_Populate(lz4)
endif()
add_library(ml2rec_lz4 STATIC
  ${lz4_SOURCE_DIR}/lib/lz4.c ${lz4_SOURCE_DIR}/lib/lz4hc.c ${lz4_SOURCE_DIR}/lib/lz4frame.c
  ${lz4_SOURCE_DIR}/lib/xxhash.c)
target_include_directories(ml2rec_lz4 PUBLIC ${lz4_SOURCE_DIR}/lib)
target_compile_definitions(ml2rec_lz4 PRIVATE XXH_NAMESPACE=ML2REC_LZ4_)

FetchContent_GetProperties(zstd)
if(NOT zstd_POPULATED)
  FetchContent_Populate(zstd)
endif()
file(GLOB ML2REC_ZSTD_SOURCES
  ${zstd_SOURCE_DIR}/lib/common/*.c
  ${zstd_SOURCE_DIR}/lib/compress/*.c
  ${zstd_SOURCE_DIR}/lib/decompress/*.c)
add_library(ml2rec_zstd STATIC ${ML2REC_ZSTD_SOURCES})
target_include_directories(ml2rec_zstd PUBLIC ${zstd_SOURCE_DIR}/lib)
target_compile_definitions(ml2rec_zstd PRIVATE ZSTD_DISABLE_ASM)

FetchContent_GetProperties(xxhash)
if(NOT xxhash_POPULATED)
  FetchContent_Populate(xxhash)
endif()
add_library(ml2rec_xxhash STATIC ${xxhash_SOURCE_DIR}/xxhash.c)
target_include_directories(ml2rec_xxhash PUBLIC ${xxhash_SOURCE_DIR})

FetchContent_GetProperties(rapidjson)
if(NOT rapidjson_POPULATED)
  FetchContent_Populate(rapidjson)
endif()
add_library(ml2rec_rapidjson INTERFACE)
target_include_directories(ml2rec_rapidjson INTERFACE ${rapidjson_SOURCE_DIR}/include)

FetchContent_GetProperties(vrs)
if(NOT vrs_POPULATED)
  FetchContent_Populate(vrs)
endif()

if(ML2REC_BUILD_TESTS AND NOT ANDROID)
  ml2rec_fetch(googletest
    https://github.com/google/googletest/releases/download/v1.15.2/googletest-1.15.2.tar.gz
    7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926)
  set(INSTALL_GTEST OFF CACHE INTERNAL "")
  FetchContent_MakeAvailable(googletest)
endif()
