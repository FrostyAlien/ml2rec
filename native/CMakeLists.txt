cmake_minimum_required(VERSION 3.22)
project(ml2rec VERSION 0.2.0 LANGUAGES C CXX)

# Two targets: Android x86-64 (the product) and the host, for quick tests only.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(ANDROID AND NOT CMAKE_AR MATCHES "llvm-ar")
  # CMake's Android support can pick the host's ar, which writes empty archives from ELF objects.
  get_filename_component(ML2REC_NDK_BIN "${CMAKE_RANLIB}" DIRECTORY)
  set(CMAKE_AR "${ML2REC_NDK_BIN}/llvm-ar" CACHE FILEPATH "Archiver" FORCE)
  set(CMAKE_AR "${ML2REC_NDK_BIN}/llvm-ar")
endif()

option(ML2REC_BUILD_TESTS "Build host tests" ON)
option(ML2REC_HOST_AVX2 "Build host tests with AVX2 to exercise x86-64 SIMD kernels" OFF)
if(ANDROID)
  set(ML2REC_BUILD_TESTS OFF)
elseif(ML2REC_BUILD_TESTS)
  add_compile_definitions(
    $<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG>)
endif()
if(ML2REC_HOST_AVX2 AND NOT ANDROID)
  add_compile_options(-mavx2 -ffp-contract=off)
  add_compile_definitions(ML2REC_EXPECT_AVX2=1)
endif()

set(ML2REC_SANITIZE "" CACHE STRING "Sanitizer for a host build, for example thread or address")
if(ML2REC_SANITIZE)
  # VRS too: its writer thread takes part in every race there could be.
  add_compile_options(-fsanitize=${ML2REC_SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${ML2REC_SANITIZE})
endif()

if(ANDROID)
  # The NDK toolchain's Release flags carry no -g; unity/build_native.sh archives the unstripped
  # library by build ID so simpleperf and llvm-symbolizer resolve file:line.
  add_compile_options(-g)
  # Android links with -z now, so calls through the GOT need no lazy-binding PLT stubs.
  add_compile_options(-fno-plt $<$<COMPILE_LANGUAGE:CXX>:-fvisibility-inlines-hidden>)
  # ThinLTO across ml2rec and its static dependencies (CMAKE_AR is llvm-ar, which keeps the bitcode).
  # LTO emits the emulated-TLS variables of VRS's thread_locals after lld applies ml2rec.map and
  # --exclude-libs, so only hidden visibility at compile time keeps them out of the exports.
  add_compile_options(-flto=thin -fvisibility=hidden)
endif()
if(ANDROID AND ANDROID_ABI STREQUAL "x86_64")
  # ML2 is AMD Zen 2; the NDK default targets SSE4.2 only. Its dependencies build for it too.
  # Contraction stays off so poses round as before: no FMA reassociation, never -ffast-math.
  add_compile_options(-march=znver2 -ffp-contract=off)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set(ML2REC_TSA_DEFS $<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_ENABLE_THREAD_SAFETY_ANNOTATIONS>)
  set(ML2REC_TSA_FLAGS
    $<$<COMPILE_LANGUAGE:CXX>:-Wthread-safety>
    $<$<COMPILE_LANGUAGE:CXX>:-Wthread-safety-beta>
    $<$<COMPILE_LANGUAGE:CXX>:-Werror=thread-safety>
    $<$<COMPILE_LANGUAGE:CXX>:-Werror=thread-safety-beta>)
endif()

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(Dependencies)
include(VrsCore)

# The host tests replace these.
set(ML2REC_SYSTEM_SOURCES
  src/clock.cpp
  src/stop_event.cpp
  src/disk_sync.cpp
  src/device_status.cpp
)
set(ML2REC_SOURCES
  src/capi.cpp
  src/checked_disk_file.cpp
  src/app_stream.cpp
  src/config.cpp
  src/sampler.cpp
  src/camera_rig.cpp
  src/session.cpp
  src/source_state.cpp
  src/stream_factory.cpp
  src/streams.cpp
  src/disk_sync_thread.cpp
  src/recording_parts.cpp
  src/frame_matcher.cpp
  src/pose_thread.cpp
  src/gaze_ring.cpp
  src/hevc_sps.cpp
  src/nv12.cpp
  src/imu.cpp
  src/live_frames.cpp
  src/video_config.cpp
  src/video_pipeline.cpp
  src/video_stream.cpp
  src/writer_backlog.cpp
  src/xr_reader.cpp
)
if(ANDROID)
  set(ML2REC_PLATFORM_SOURCES
    src/android/media_codec_encoder.cpp
    src/android/android_device_status.cpp
    src/android/camera2_source.cpp
    src/android/ml_perception.cpp
    src/android/sensor_queues.cpp
  )
else()
  set(ML2REC_PLATFORM_SOURCES src/no_platform.cpp)
endif()

add_library(ml2rec SHARED ${ML2REC_SOURCES} ${ML2REC_SYSTEM_SOURCES} ${ML2REC_PLATFORM_SOURCES})
target_include_directories(ml2rec
  PUBLIC include
  PRIVATE src)
target_compile_definitions(ml2rec PRIVATE ML2REC_BUILDING XR_USE_TIMESPEC
  ML2REC_VERSION="${PROJECT_VERSION}" ${ML2REC_TSA_DEFS})
target_compile_options(ml2rec PRIVATE -Wall -Wextra -Wno-unused-parameter -fvisibility=hidden
  ${ML2REC_TSA_FLAGS})
target_link_libraries(ml2rec PRIVATE vrs_core ml2rec_openxr_headers)
if(ANDROID)
  target_link_libraries(ml2rec PRIVATE mediandk camera2ndk nativewindow android log dl)
  # Export only the C ABI.
  target_link_options(ml2rec PRIVATE
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/ml2rec.map"
    -Wl,--gc-sections -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1
    # Folds identical functions whose address is never taken; a profile names one of the folded.
    -flto=thin -Wl,--icf=safe)
  set_target_properties(ml2rec PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ml2rec.map)
endif()

if(ML2REC_BUILD_TESTS)
  enable_testing()
  include(GoogleTest)
  # The core with a clock that tests can drive, and a fake camera and encoder.
  add_library(ml2rec_test_core STATIC ${ML2REC_SOURCES} tests/manual_clock.cpp
    tests/fake_device_status.cpp tests/fake_file.cpp tests/fake_video.cpp tests/fake_sensors.cpp)
  target_include_directories(ml2rec_test_core PUBLIC include src tests)
  target_compile_definitions(ml2rec_test_core
    PUBLIC ${ML2REC_TSA_DEFS}
    PRIVATE XR_USE_TIMESPEC ML2REC_VERSION="${PROJECT_VERSION}")
  target_compile_options(ml2rec_test_core
    PUBLIC ${ML2REC_TSA_FLAGS}
    PRIVATE -Wall -Wextra -Wno-unused-parameter)
  target_link_libraries(ml2rec_test_core PUBLIC vrs_core ml2rec_openxr_headers)

  add_executable(ml2rec_tests
    tests/no_alloc.cpp
    tests/no_alloc_test.cpp
    tests/frame_matcher_test.cpp
    tests/hevc_sps_test.cpp
    tests/nv12_test.cpp
    tests/live_frames_test.cpp
    tests/video_stream_test.cpp
    tests/video_pipeline_test.cpp
    tests/pose_thread_test.cpp
    tests/calibration_test.cpp
    tests/capi_test.cpp
    tests/checked_disk_file_test.cpp
    tests/config_test.cpp
    tests/writer_backlog_test.cpp
    tests/monotonic_condition_test.cpp
    tests/device_status_test.cpp
    tests/events_test.cpp
    tests/eye_sampling_test.cpp
    tests/disk_sync_thread_test.cpp
    tests/registry_test.cpp
    tests/gaze_ring_test.cpp
    tests/head_pose_test.cpp
    tests/imu_test.cpp
    tests/rendered_pose_test.cpp
    tests/sampler_test.cpp
    tests/streams_test.cpp
    tests/thread_failure_test.cpp
    tests/xr_reader_test.cpp
    tests/world_space_test.cpp
    tests/session_test.cpp
    tests/source_state_test.cpp
    tests/app_stream_test.cpp
    tests/pause_test.cpp
    tests/split_test.cpp
    tests/abi_test.cpp)
  target_link_libraries(ml2rec_tests PRIVATE ml2rec_test_core GTest::gtest_main)
  target_compile_definitions(ml2rec_tests PRIVATE
    ML2REC_REGISTRY="${CMAKE_CURRENT_SOURCE_DIR}/../registry/registry.json")
  gtest_discover_tests(ml2rec_tests DISCOVERY_TIMEOUT 30)

  # What the test core replaces.
  add_executable(ml2rec_system_tests tests/stop_event_test.cpp ${ML2REC_SYSTEM_SOURCES})
  target_include_directories(ml2rec_system_tests PRIVATE src)
  target_compile_definitions(ml2rec_system_tests PRIVATE ${ML2REC_TSA_DEFS})
  target_compile_options(ml2rec_system_tests PRIVATE ${ML2REC_TSA_FLAGS})
  target_link_libraries(ml2rec_system_tests PRIVATE vrs_core GTest::gtest_main)
  gtest_discover_tests(ml2rec_system_tests DISCOVERY_TIMEOUT 30)

  add_executable(ml2rec_write_synthetic tools/write_synthetic_main.cpp)
  target_link_libraries(ml2rec_write_synthetic PRIVATE ml2rec_test_core)
endif()
