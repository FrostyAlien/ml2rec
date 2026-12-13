// The C# mirrors (unity/.../NativeTypes.cs, RecorderTypes.cs) are checked against
// ml2rec_struct_size() at start-up. These tests pin every struct size, field offset,
// trivial copyability and explicit padding so an accidental ABI drift fails here first.
#include <gtest/gtest.h>

#include <cstddef>
#include <type_traits>

#include "ml2rec/ml2rec.h"

namespace {

static_assert(std::is_trivially_copyable_v<ml2rec_xr_handles>);
static_assert(std::is_trivially_copyable_v<ml2rec_frame_input>);
static_assert(std::is_trivially_copyable_v<ml2rec_image_frame>);
static_assert(std::is_trivially_copyable_v<ml2rec_encoded_frame>);
static_assert(std::is_trivially_copyable_v<ml2rec_stream_stats>);
static_assert(std::is_trivially_copyable_v<ml2rec_health>);
static_assert(std::is_trivially_copyable_v<ml2rec_device_status>);
static_assert(std::is_trivially_copyable_v<ml2rec_gaze_sample>);
static_assert(std::is_trivially_copyable_v<ml2rec_live_frame>);
static_assert(std::is_trivially_copyable_v<ml2rec_live_frame_stats>);

static_assert(sizeof(ml2rec_xr_handles) ==
              sizeof(ml2rec_xr_handles::instance) + sizeof(ml2rec_xr_handles::session) +
                  sizeof(ml2rec_xr_handles::app_space) + sizeof(ml2rec_xr_handles::reserved));
static_assert(sizeof(ml2rec_frame_input) ==
              sizeof(ml2rec_frame_input::unity_frame_count) +
                  sizeof(ml2rec_frame_input::unity_realtime_s) +
                  sizeof(ml2rec_frame_input::unity_delta_time_s) +
                  sizeof(ml2rec_frame_input::cpu_main_thread_ms) +
                  sizeof(ml2rec_frame_input::cpu_render_thread_ms) +
                  sizeof(ml2rec_frame_input::gpu_frame_ms) +
                  sizeof(ml2rec_frame_input::main_thread_capture_ms) +
                  sizeof(ml2rec_frame_input::reserved0) +
                  sizeof(ml2rec_frame_input::gc_allocated_bytes));
static_assert(sizeof(ml2rec_image_frame) ==
              sizeof(ml2rec_image_frame::raw_capture_time_ns) +
                  sizeof(ml2rec_image_frame::frame_number) +
                  sizeof(ml2rec_image_frame::exposure_s) + sizeof(ml2rec_image_frame::gain) +
                  sizeof(ml2rec_image_frame::plane_data) +
                  sizeof(ml2rec_image_frame::plane_row_stride) +
                  sizeof(ml2rec_image_frame::plane_pixel_stride) +
                  sizeof(ml2rec_image_frame::plane_data_length) +
                  sizeof(ml2rec_image_frame::width) + sizeof(ml2rec_image_frame::height) +
                  sizeof(ml2rec_image_frame::pixel_format) +
                  sizeof(ml2rec_image_frame::time_source) +
                  sizeof(ml2rec_image_frame::intrinsics_valid) +
                  sizeof(ml2rec_image_frame::intrinsics));
static_assert(sizeof(ml2rec_encoded_frame) ==
              sizeof(ml2rec_encoded_frame::capture_t_ns) +
                  sizeof(ml2rec_encoded_frame::raw_capture_time_ns) +
                  sizeof(ml2rec_encoded_frame::frame_number) +
                  sizeof(ml2rec_encoded_frame::data) + sizeof(ml2rec_encoded_frame::size) +
                  sizeof(ml2rec_encoded_frame::is_keyframe));
static_assert(sizeof(ml2rec_stream_stats) ==
              sizeof(ml2rec_stream_stats::frames_in) +
                  sizeof(ml2rec_stream_stats::frames_written) +
                  sizeof(ml2rec_stream_stats::frames_dropped) +
                  sizeof(ml2rec_stream_stats::bytes_written) +
                  sizeof(ml2rec_stream_stats::last_t_ns) + sizeof(ml2rec_stream_stats::gaps) +
                  sizeof(ml2rec_stream_stats::rate_hz) + sizeof(ml2rec_stream_stats::state) +
                  sizeof(ml2rec_stream_stats::frames_without_poses) +
                  sizeof(ml2rec_stream_stats::frames_input_busy) +
                  sizeof(ml2rec_stream_stats::reason) + sizeof(ml2rec_stream_stats::reserved0));
static_assert(sizeof(ml2rec_health) ==
              sizeof(ml2rec_health::writer_backlog_bytes) +
                  sizeof(ml2rec_health::writer_limit_bytes) +
                  sizeof(ml2rec_health::file_failed) + sizeof(ml2rec_health::sync_failed) +
                  sizeof(ml2rec_health::storage_low) + sizeof(ml2rec_health::reserved));
static_assert(sizeof(ml2rec_device_status) ==
              sizeof(ml2rec_device_status::t_ns) +
                  sizeof(ml2rec_device_status::free_storage_bytes) +
                  sizeof(ml2rec_device_status::battery_percent) +
                  sizeof(ml2rec_device_status::battery_temperature_deg_c) +
                  sizeof(ml2rec_device_status::plugged) +
                  sizeof(ml2rec_device_status::thermal_status));
static_assert(sizeof(ml2rec_gaze_sample) ==
              sizeof(ml2rec_gaze_sample::t_ns) + sizeof(ml2rec_gaze_sample::origin_in_head_m) +
                  sizeof(ml2rec_gaze_sample::direction_in_head) +
                  sizeof(ml2rec_gaze_sample::origin_in_world_m) +
                  sizeof(ml2rec_gaze_sample::direction_in_world) +
                  sizeof(ml2rec_gaze_sample::openness) +
                  sizeof(ml2rec_gaze_sample::pupil_diameter) + sizeof(ml2rec_gaze_sample::flags) +
                  sizeof(ml2rec_gaze_sample::confidence));
static_assert(sizeof(ml2rec_live_frame) ==
              sizeof(ml2rec_live_frame::t_ns) + sizeof(ml2rec_live_frame::raw_capture_time_ns) +
                  sizeof(ml2rec_live_frame::capture_ml_time_ns) +
                  sizeof(ml2rec_live_frame::arrival_t_ns) +
                  sizeof(ml2rec_live_frame::frame_number) + sizeof(ml2rec_live_frame::lease) +
                  sizeof(ml2rec_live_frame::data) + sizeof(ml2rec_live_frame::width) +
                  sizeof(ml2rec_live_frame::height) +
                  sizeof(ml2rec_live_frame::capture_time_source) +
                  sizeof(ml2rec_live_frame::intrinsics_valid) +
                  sizeof(ml2rec_live_frame::intrinsics) + sizeof(ml2rec_live_frame::exposure_s) +
                  sizeof(ml2rec_live_frame::gain) + sizeof(ml2rec_live_frame::pose_valid) +
                  sizeof(ml2rec_live_frame::reserved0) +
                  sizeof(ml2rec_live_frame::t_mlworld_camera_txyz_m) +
                  sizeof(ml2rec_live_frame::t_mlworld_camera_qxyzw) +
                  sizeof(ml2rec_live_frame::t_world_head_txyz_m) +
                  sizeof(ml2rec_live_frame::t_world_head_qxyzw) +
                  sizeof(ml2rec_live_frame::t_mlworld_head_txyz_m) +
                  sizeof(ml2rec_live_frame::t_mlworld_head_qxyzw) +
                  sizeof(ml2rec_live_frame::t_world_camera_txyz_m) +
                  sizeof(ml2rec_live_frame::t_world_camera_qxyzw));
static_assert(sizeof(ml2rec_live_frame_stats) ==
              sizeof(ml2rec_live_frame_stats::frames_in) +
                  sizeof(ml2rec_live_frame_stats::frames_published) +
                  sizeof(ml2rec_live_frame_stats::frames_skipped) +
                  sizeof(ml2rec_live_frame_stats::frames_unmatched) +
                  sizeof(ml2rec_live_frame_stats::frames_invalid) +
                  sizeof(ml2rec_live_frame_stats::reader_failed) +
                  sizeof(ml2rec_live_frame_stats::reserved));

}  // namespace

TEST(Abi, StructSizesAreStable) {
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_IMAGE_FRAME), 160u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_ENCODED_FRAME), 40u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_FRAME_INPUT), 48u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_STREAM_STATS), 80u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_HEALTH), 32u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_GAZE_SAMPLE), 80u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_XR_HANDLES), 32u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_LIVE_FRAME), 256u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_LIVE_FRAME_STATS), 48u);
  EXPECT_EQ(ml2rec_struct_size(ML2REC_STRUCT_DEVICE_STATUS), 32u);
  EXPECT_EQ(ml2rec_struct_size(999), 0u);
}

TEST(Abi, XrHandlesOffsets) {
  EXPECT_EQ(offsetof(ml2rec_xr_handles, instance), 0u);
  EXPECT_EQ(offsetof(ml2rec_xr_handles, session), 8u);
  EXPECT_EQ(offsetof(ml2rec_xr_handles, app_space), 16u);
  EXPECT_EQ(offsetof(ml2rec_xr_handles, reserved), 24u);
}

TEST(Abi, FrameInputOffsets) {
  EXPECT_EQ(offsetof(ml2rec_frame_input, unity_frame_count), 0u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, unity_realtime_s), 8u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, unity_delta_time_s), 16u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, cpu_main_thread_ms), 20u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, cpu_render_thread_ms), 24u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, gpu_frame_ms), 28u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, main_thread_capture_ms), 32u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, reserved0), 36u);
  EXPECT_EQ(offsetof(ml2rec_frame_input, gc_allocated_bytes), 40u);
}

TEST(Abi, ImageFrameOffsets) {
  EXPECT_EQ(offsetof(ml2rec_image_frame, raw_capture_time_ns), 0u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, frame_number), 8u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, exposure_s), 16u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, gain), 24u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, plane_data), 32u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, plane_row_stride), 56u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, plane_pixel_stride), 68u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, plane_data_length), 80u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, width), 92u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, height), 96u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, pixel_format), 100u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, time_source), 104u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, intrinsics_valid), 108u);
  EXPECT_EQ(offsetof(ml2rec_image_frame, intrinsics), 112u);
}

TEST(Abi, EncodedFrameOffsets) {
  EXPECT_EQ(offsetof(ml2rec_encoded_frame, capture_t_ns), 0u);
  EXPECT_EQ(offsetof(ml2rec_encoded_frame, raw_capture_time_ns), 8u);
  EXPECT_EQ(offsetof(ml2rec_encoded_frame, frame_number), 16u);
  EXPECT_EQ(offsetof(ml2rec_encoded_frame, data), 24u);
  EXPECT_EQ(offsetof(ml2rec_encoded_frame, size), 32u);
  EXPECT_EQ(offsetof(ml2rec_encoded_frame, is_keyframe), 36u);
}

TEST(Abi, StreamStatsOffsets) {
  EXPECT_EQ(offsetof(ml2rec_stream_stats, frames_in), 0u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, frames_written), 8u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, frames_dropped), 16u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, bytes_written), 24u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, last_t_ns), 32u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, gaps), 40u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, rate_hz), 48u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, state), 52u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, frames_without_poses), 56u);
  EXPECT_EQ(offsetof(ml2rec_stream_stats, frames_input_busy), 64u);
}

TEST(Abi, HealthOffsets) {
  EXPECT_EQ(offsetof(ml2rec_health, writer_backlog_bytes), 0u);
  EXPECT_EQ(offsetof(ml2rec_health, writer_limit_bytes), 8u);
  EXPECT_EQ(offsetof(ml2rec_health, file_failed), 16u);
  EXPECT_EQ(offsetof(ml2rec_health, sync_failed), 20u);
  EXPECT_EQ(offsetof(ml2rec_health, storage_low), 24u);
  EXPECT_EQ(offsetof(ml2rec_health, reserved), 28u);
}

TEST(Abi, DeviceStatusOffsets) {
  EXPECT_EQ(offsetof(ml2rec_device_status, t_ns), 0u);
  EXPECT_EQ(offsetof(ml2rec_device_status, free_storage_bytes), 8u);
  EXPECT_EQ(offsetof(ml2rec_device_status, battery_percent), 16u);
  EXPECT_EQ(offsetof(ml2rec_device_status, battery_temperature_deg_c), 20u);
  EXPECT_EQ(offsetof(ml2rec_device_status, plugged), 24u);
  EXPECT_EQ(offsetof(ml2rec_device_status, thermal_status), 28u);
}

TEST(Abi, GazeSampleOffsets) {
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, t_ns), 0u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, origin_in_head_m), 8u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, direction_in_head), 20u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, origin_in_world_m), 32u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, direction_in_world), 44u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, openness), 56u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, pupil_diameter), 64u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, flags), 72u);
  EXPECT_EQ(offsetof(ml2rec_gaze_sample, confidence), 76u);
}

TEST(Abi, LiveFrameOffsets) {
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_ns), 0u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, raw_capture_time_ns), 8u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, capture_ml_time_ns), 16u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, arrival_t_ns), 24u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, frame_number), 32u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, lease), 40u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, data), 48u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, width), 56u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, height), 60u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, capture_time_source), 64u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, intrinsics_valid), 68u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, intrinsics), 72u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, exposure_s), 120u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, gain), 128u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, pose_valid), 136u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, reserved0), 140u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_mlworld_camera_txyz_m), 144u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_mlworld_camera_qxyzw), 156u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_world_head_txyz_m), 172u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_world_head_qxyzw), 184u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_mlworld_head_txyz_m), 200u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_mlworld_head_qxyzw), 212u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_world_camera_txyz_m), 228u);
  EXPECT_EQ(offsetof(ml2rec_live_frame, t_world_camera_qxyzw), 240u);
}

TEST(Abi, LiveFrameStatsOffsets) {
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, frames_in), 0u);
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, frames_published), 8u);
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, frames_skipped), 16u);
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, frames_unmatched), 24u);
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, frames_invalid), 32u);
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, reader_failed), 40u);
  EXPECT_EQ(offsetof(ml2rec_live_frame_stats, reserved), 44u);
}

TEST(Abi, VersionIsCurrent) { EXPECT_EQ(ml2rec_abi_version(), 16u); }

// A mirror checks its fields against these: each struct's offsets, in the order of the header.
TEST(Abi, ExportsEachFieldsOffset) {
  EXPECT_EQ(ml2rec_struct_offset(ML2REC_STRUCT_STREAM_STATS, 0), 0u);
  EXPECT_EQ(ml2rec_struct_offset(ML2REC_STRUCT_STREAM_STATS, 10), offsetof(ml2rec_stream_stats, reason));
  EXPECT_EQ(ml2rec_struct_offset(ML2REC_STRUCT_STREAM_STATS, 11), offsetof(ml2rec_stream_stats, reserved0));
  EXPECT_EQ(ml2rec_struct_offset(ML2REC_STRUCT_STREAM_STATS, 12), UINT32_MAX);  // past the last
  EXPECT_EQ(ml2rec_struct_offset(ML2REC_STRUCT_LIVE_FRAME, 23), offsetof(ml2rec_live_frame, t_world_camera_qxyzw));
  EXPECT_EQ(ml2rec_struct_offset(ML2REC_STRUCT_DEVICE_STATUS, 5), offsetof(ml2rec_device_status, thermal_status));
  EXPECT_EQ(ml2rec_struct_offset(99, 0), UINT32_MAX);
  // Every struct with a size has offsets, the first at 0, rising, all inside it.
  for (uint32_t id = 0; id < 32; ++id) {
    const uint32_t size = ml2rec_struct_size(id);
    if (size == 0) continue;
    uint32_t last = 0, field = 0;
    for (uint32_t off; (off = ml2rec_struct_offset(id, field)) != UINT32_MAX; ++field) {
      EXPECT_TRUE(field == 0 ? off == 0 : off > last) << id << " " << field;
      EXPECT_LT(off, size);
      last = off;
    }
    EXPECT_GT(field, 1u) << id;
  }
}
