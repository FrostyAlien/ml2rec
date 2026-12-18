// A video frame's poses are looked up on the pose thread, never on the camera's callback thread.
#include <gtest/gtest.h>

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <vrs/DataLayout.h>
#include <vrs/RecordFileReader.h>
#include <vrs/RecordFormatStreamPlayer.h>

#include "clock.h"
#include "fake_openxr.h"
#include "fake_sensors.h"
#include "fake_video.h"
#include "manual_clock.h"
#include "ml2rec/ml2rec.h"
#include "pose_buffer.h"
#include "pose_thread.h"
#include "test_config.h"
#include "thread_name.h"
#include "video_platform.h"
#include "video_stream.h"
#include "writer_backlog.h"
#include "xr_reader.h"

namespace {

using namespace std::chrono_literals;

// What a frame recorded about where it was taken.
struct RecordedPoses : vrs::RecordFormatStreamPlayer {
  struct Frame {
    int64_t tNs = 0, mlTimeNs = 0;
    // vrs::PointND is packed(1) yet x()/y()/z()/w() return const float&; keep them 4-byte aligned.
    alignas(float) vrs::Point3Df camera, world, mlworld;
    alignas(float) vrs::Point4Df cameraQ, worldQ, mlworldQ;
    bool cameraValid = false;
  };
  std::vector<Frame> frames;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType != vrs::Record::Type::DATA) return true;
    Frame f;
    f.tNs = dl.findDataPieceValue<int64_t>("capture_timestamp_ns")->get();
    f.mlTimeNs = dl.findDataPieceValue<int64_t>("capture_mltime_ns")->get();
    f.cameraValid = dl.findDataPieceValue<vrs::Bool>("pose_valid")->get();
    f.camera = dl.findDataPieceValue<vrs::Point3Df>("T_mlworld_camera_txyz_m")->get();
    f.cameraQ = dl.findDataPieceValue<vrs::Point4Df>("T_mlworld_camera_qxyzw")->get();
    f.world = dl.findDataPieceValue<vrs::Point3Df>("T_world_head_txyz_m")->get();
    f.worldQ = dl.findDataPieceValue<vrs::Point4Df>("T_world_head_qxyzw")->get();
    f.mlworld = dl.findDataPieceValue<vrs::Point3Df>("T_mlworld_head_txyz_m")->get();
    f.mlworldQ = dl.findDataPieceValue<vrs::Point4Df>("T_mlworld_head_qxyzw")->get();
    frames.push_back(f);
    return true;
  }
};

void expectEqual(const vrs::Point3Df& recorded, const ml2rec::Vec3f& v, const char* what,
                 size_t i) {
  EXPECT_EQ(recorded.x(), v.x) << what << " " << i;
  EXPECT_EQ(recorded.y(), v.y) << what << " " << i;
  EXPECT_EQ(recorded.z(), v.z) << what << " " << i;
}
void expectEqual(const vrs::Point4Df& recorded, const ml2rec::Quatf& q, const char* what,
                 size_t i) {
  EXPECT_EQ(recorded.x(), q.x) << what << " " << i;
  EXPECT_EQ(recorded.y(), q.y) << what << " " << i;
  EXPECT_EQ(recorded.z(), q.z) << what << " " << i;
  EXPECT_EQ(recorded.w(), q.w) << what << " " << i;
}

class VideoPoses : public ::testing::Test {
 protected:
  void create(const std::string& source = "camera2", uint32_t xrStreams = 0) {
    fake_xr::install();
    path_ = ::testing::TempDir() + "ml2rec_pose" + std::to_string(getpid()) + ".vrs";
    ASSERT_EQ(ml2rec_session_create(&s_), ML2REC_OK);
    const test_config::Config config =
        test_config::Config().video(test_config::kCv, source).xr(xrStreams);
    ASSERT_EQ(config.apply(s_), ML2REC_OK);
    ASSERT_EQ(ml2rec_session_start(s_, path_.c_str()), ML2REC_OK);
  }
  ml2rec_stream_stats stats(const std::string& label = test_config::kCv) {
    ml2rec_stream_stats st{};
    for (int32_t i = 0; i < ml2rec_session_stream_count(s_); ++i) {
      char name[64];
      ml2rec_session_stream_label(s_, i, name, sizeof(name));
      if (name == label) ml2rec_session_get_stats(s_, i, &st);
    }
    return st;
  }
  // Stops while time goes on, as the camera's close waits on it.
  void stop(ml2rec::ManualClock* clock = nullptr) {
    std::atomic<bool> done{false};
    std::thread stopper([&] {
      EXPECT_EQ(ml2rec_session_stop(s_), ML2REC_OK);
      done = true;
    });
    while (!done) {
      if (clock != nullptr) clock->advanceMs(1);
      std::this_thread::sleep_for(200us);
    }
    stopper.join();
  }
  void destroy() {
    ml2rec_session_destroy(s_);
    s_ = nullptr;
  }
  RecordedPoses read() {
    RecordedPoses out;
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) {
      if (reader.getTag(id, "label") == test_config::kCv) reader.setStreamPlayer(id, &out);
    }
    reader.readAllRecords();
    return out;
  }
  // Each frame's poses, as the calls give them at its times. A frame written before its poses were
  // looked up has none; with the encoder's delay that is rare.
  static void expectAsLookedUpNow(const RecordedPoses& poses) {
    ASSERT_GE(poses.frames.size(), 15u);
    size_t without = 0;
    for (size_t i = 0; i < poses.frames.size(); ++i) {
      const RecordedPoses::Frame& f = poses.frames[i];
      if (!f.cameraValid) {
        ++without;
        EXPECT_TRUE(std::isnan(f.world.x()) && std::isnan(f.mlworld.x())) << i;
        continue;
      }
      ml2rec::Vec3f position;
      ml2rec::Quatf orientation;
      ASSERT_TRUE(ml2rec::rgbCameraPose(f.mlTimeNs, &position, &orientation));
      expectEqual(f.camera, position, "camera", i);
      expectEqual(f.cameraQ, orientation, "camera", i);
      const ml2rec::Pose world = ml2rec::XrReader::get().headPoseAt(f.tNs);
      ASSERT_FALSE(std::isnan(world.position.x));
      expectEqual(f.world, world.position, "world", i);
      expectEqual(f.worldQ, world.orientation, "world", i);
      const ml2rec::Pose mlworld = ml2rec::mlHeadPose(f.mlTimeNs);
      expectEqual(f.mlworld, mlworld.position, "mlworld", i);
      expectEqual(f.mlworldQ, mlworld.orientation, "mlworld", i);
    }
    EXPECT_LE(without, poses.frames.size() / 10);
  }
  void TearDown() override {
    if (s_ != nullptr) destroy();
    std::remove(path_.c_str());
    EXPECT_EQ(fake_video::violations(), 0);
  }

  ml2rec_session* s_ = nullptr;
  std::string path_;
};

// With lookups that work, a frame records what the calls give at its exposure time, as when they
// were made on the camera's thread.
TEST_F(VideoPoses, RecordsThePosesAtTheExposureTime) {
  fake_video::Options options;
  options.encoderLatencyNs = 20000000;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create();
  clock.waitForSleepers(3);  // housekeeping, camera, encoder
  clock.advanceMs(1000);
  stop(&clock);
  destroy();
  expectAsLookedUpNow(read());
}

TEST_F(VideoPoses, TheCameraCallbackMakesNoRuntimeCall) {
  fake_video::Options options;
  options.cameraForbidsRuntimeCalls = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create();
  clock.waitForSleepers(3);
  clock.advanceMs(1000);
  stop(&clock);
  EXPECT_GE(fake_video::poseLookups(), 25);
  EXPECT_EQ(fake_xr::gForbiddenCalls, 0);
}

// The caller's own frames, stamped in MLTime, on a thread that makes no runtime call either.
TEST_F(VideoPoses, TheCallersFramesGetTheirPosesElsewhere) {
  fake_video::Options options;
  options.encoderLatencyNs = 20000000;
  fake_video::Install fakes(options);
  const fake_sensors::Install mlTime;  // converts MLTime
  create("buffer");
  {
    fake_xr::ForbidCalls forbid;
    std::vector<uint8_t> y(64 * 64, 0x80);
    std::vector<uint8_t> uv(64 * 32, 0x80);
    for (int i = 0; i < 20; ++i) {
      ml2rec_image_frame f{};
      f.width = f.height = 64;
      f.pixel_format = ML2REC_PIXEL_NV12;
      f.plane_data[0] = y.data();
      f.plane_data[1] = uv.data();
      f.plane_row_stride[0] = 64;
      f.plane_row_stride[1] = 64;
      f.plane_pixel_stride[0] = 1;
      f.plane_pixel_stride[1] = 2;
      f.plane_data_length[0] = static_cast<uint32_t>(y.size());
      f.plane_data_length[1] = static_cast<uint32_t>(uv.size());
      f.time_source = ML2REC_TIME_MLTIME;
      f.raw_capture_time_ns = ml2rec_clock_monotonic_ns() + fake_video::kMlTimeOffsetNs;
      EXPECT_EQ(ml2rec_video_submit_frame(s_, 0, &f), ML2REC_OK);
      std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(fake_xr::gForbiddenCalls, 0);
  }
  stop();
  EXPECT_EQ(stats().frames_dropped, 0u);
  destroy();
  expectAsLookedUpNow(read());
}

// In real time. A lookup that stalled the camera's thread delayed its capture results past the
// drain's wait, and the frames were lost.
TEST_F(VideoPoses, AStalledLookupLeavesTheFramesWithoutPoses) {
  fake_video::Options options;
  options.poseLookupNs = 400000000;
  fake_video::Install fakes(options);
  create();
  std::this_thread::sleep_for(1s);
  stop();
  const ml2rec_stream_stats st = stats();
  EXPECT_GE(st.frames_written, 20u);
  EXPECT_EQ(st.frames_dropped, 0u);
  destroy();
  const RecordedPoses poses = read();
  ASSERT_EQ(poses.frames.size(), st.frames_written);
  for (size_t i = 0; i < poses.frames.size(); ++i) {
    const RecordedPoses::Frame& f = poses.frames[i];
    EXPECT_FALSE(f.cameraValid) << i;
    EXPECT_TRUE(std::isnan(f.world.x()) && std::isnan(f.worldQ.w())) << i;
    EXPECT_TRUE(std::isnan(f.mlworld.x()) && std::isnan(f.mlworldQ.w())) << i;
  }
}

// The same, as the stream counts it.
TEST(PoseThreadStream, CountsTheFramesWrittenWithoutPoses) {
  fake_video::Options options;
  options.poseLookupNs = 400000000;
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::WriterBacklog backlog{{}, 0, [] { return uint64_t{0}; }};
  ml2rec::VideoConfig config;
  config.width = config.height = 64;
  config.fps = 30;
  ml2rec::VideoStream stream(config);
  stream.setBacklog(&backlog);
  stream.setConfigTime(ml2rec::monotonicNs());
  ASSERT_EQ(stream.start(), ML2REC_OK);
  std::this_thread::sleep_for(1s);
  stream.stopSource();
  stream.awaitSource(ml2rec::monotonicNs() + 10000000000LL);
  stream.drain();
  const ml2rec::StreamCounters& c = stream.counters();
  EXPECT_GE(c.framesWritten, 20u);
  EXPECT_EQ(c.framesDropped, 0u);
  EXPECT_EQ(stream.framesWithoutPoses(), c.framesWritten.load());
  ml2rec_stream_stats st{};
  c.fill(&st);
  EXPECT_EQ(st.frames_without_poses, c.framesWritten.load());
}

TEST(PoseBuffer, CloseWakesTheDrainBeforeTheLookupDeadline) {
  ml2rec::PoseBuffer buffer;
  std::promise<void> started;
  auto ready = started.get_future();
  bool found = false;
  std::chrono::steady_clock::duration elapsed{};
  std::thread drain([&] {
    ml2rec::nameThread("ml2rec-drain");
    ml2rec::FramePoses out;
    started.set_value();
    const auto start = std::chrono::steady_clock::now();
    found = buffer.take(42, &out);
    elapsed = std::chrono::steady_clock::now() - start;
  });
  ready.wait();
  std::this_thread::sleep_for(1ms);
  buffer.close();
  drain.join();
  EXPECT_FALSE(found);
  EXPECT_LT(elapsed, 9ms);
  EXPECT_EQ(buffer.notReady(), 1u);
}

TEST(PoseBuffer, ClosePreservesCompletedLookupsAndResetAcceptsEarlierPts) {
  ml2rec::PoseBuffer buffer;
  ml2rec::FramePoses in, out;
  in.cameraValid = true;
  buffer.put(42, in);
  buffer.close();
  buffer.close();
  buffer.put(43, in);
  ASSERT_TRUE(buffer.take(42, &out));
  EXPECT_TRUE(out.cameraValid);
  EXPECT_FALSE(buffer.take(43, &out));
  buffer.reset();
  buffer.put(1, in);
  EXPECT_TRUE(buffer.take(1, &out));
  EXPECT_EQ(buffer.notReady(), 1u);
}

TEST(PoseThread, ObserverReceivesLookupsWithoutALiveIdWithOrWithoutBuffering) {
  fake_video::Install fakes;
  fake_xr::install();
  const uint64_t epoch = ml2rec::XrReader::get().spaceEpoch();
  const int64_t t = ml2rec::monotonicNs();
  struct Delivery {
    int64_t ptsUs;
    uint64_t liveId;
    bool hasPoses;
    bool cameraValid;
  };
  for (bool buffered : {false, true}) {
    SCOPED_TRACE(buffered);
    std::vector<Delivery> deliveries;
    deliveries.reserve(4);
    std::promise<void> done;
    auto delivered = done.get_future();
    char name[64]{};
    ml2rec::PoseThread poses(
        [] { ADD_FAILURE() << "the pose thread failed"; },
        [&](int64_t ptsUs, uint64_t liveId, bool hasPoses, const ml2rec::FramePoses& p) {
          deliveries.push_back({ptsUs, liveId, hasPoses, p.cameraValid});
          if (ptsUs == 40) {
            pthread_getname_np(pthread_self(), name, sizeof(name));
            done.set_value();
          }
        },
        buffered, "ml2rec-hubpose");
    poses.start();
    ASSERT_TRUE(poses.request(10, t, 0, epoch));
    ASSERT_TRUE(poses.request(20, t, 0, epoch, 7));
    ASSERT_TRUE(poses.request(30, t, t + fake_video::kMlTimeOffsetNs, epoch));
    ASSERT_TRUE(poses.request(40, t + 1000, t + 1000 + fake_video::kMlTimeOffsetNs, epoch, 8));
    ASSERT_EQ(delivered.wait_for(2s), std::future_status::ready);
    ml2rec::FramePoses out;
    EXPECT_FALSE(poses.take(20, &out));
    EXPECT_EQ(poses.take(30, &out), buffered);
    EXPECT_EQ(poses.take(40, &out), buffered);
    poses.stop();
    EXPECT_EQ(poses.counts().notReady, buffered ? 1u : 0u);
    EXPECT_STREQ(name, "ml2rec-hubpose");
    ASSERT_EQ(deliveries.size(), 3u);
    EXPECT_EQ(deliveries[0].ptsUs, 20);
    EXPECT_EQ(deliveries[0].liveId, 7u);
    EXPECT_FALSE(deliveries[0].hasPoses);
    EXPECT_FALSE(deliveries[0].cameraValid);
    EXPECT_EQ(deliveries[1].ptsUs, 30);
    EXPECT_EQ(deliveries[1].liveId, 0u);
    EXPECT_TRUE(deliveries[1].hasPoses);
    EXPECT_TRUE(deliveries[1].cameraValid);
    EXPECT_EQ(deliveries[2].ptsUs, 40);
    EXPECT_EQ(deliveries[2].liveId, 8u);
    EXPECT_TRUE(deliveries[2].hasPoses);
    EXPECT_TRUE(deliveries[2].cameraValid);
  }
  EXPECT_EQ(fake_video::poseLookups(), 4);
}

// A frame exposed before a change of `world` and looked up after it gets no pose in `world`: the
// pose would be in the new one, while the frame's time belongs to the old.
TEST(PoseThread, GivesNoWorldPoseOnceWorldHasChanged) {
  fake_video::Options options;
  options.poseLookupNs = 200000000;  // after the lookup in `world`
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::XrReader& xr = ml2rec::XrReader::get();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  poses.start();
  const int64_t t = ml2rec::monotonicNs();
  const uint64_t epoch = xr.spaceEpoch();
  ASSERT_TRUE(poses.request(1, t, t + fake_video::kMlTimeOffsetNs, epoch));
  ASSERT_TRUE(poses.request(2, t + 1000, t + 1000 + fake_video::kMlTimeOffsetNs, epoch));
  std::this_thread::sleep_for(50ms);  // the first is in its Magic Leap lookup
  const ml2rec::Pose recentre{{0.5f, 0, 0}, {0, 0, 0, 1}};
  fake_xr::changeSpace(static_cast<XrReferenceSpaceType>(fake_xr::gWorldType.load()), recentre);
  EXPECT_NE(xr.spaceEpoch(), epoch);
  std::this_thread::sleep_for(600ms);  // both are looked up; a take is final, so it is made once
  ml2rec::FramePoses first, second;
  EXPECT_TRUE(poses.take(1, &first));
  EXPECT_TRUE(poses.take(2, &second));
  poses.stop();
  fake_xr::setAppInWorld({});
  EXPECT_FALSE(first.spaceChanged);
  EXPECT_FALSE(std::isnan(first.headInWorld.position.x));
  EXPECT_TRUE(second.spaceChanged);
  EXPECT_TRUE(std::isnan(second.headInWorld.position.x));
  EXPECT_TRUE(std::isnan(second.headInWorld.orientation.w));
  EXPECT_FALSE(std::isnan(second.headInMlworld.position.x)) << "Magic Leap's world did not change";
  const ml2rec::PoseCounts c = poses.counts();
  EXPECT_EQ(c.spaceChanged, 1u);
  EXPECT_EQ(c.worldUnknown, 0u);
}

// The app's space is not `world`: replacing it, or a change of its own, moves no pose.
TEST(PoseThread, KeepsTheWorldPoseWhenTheAppSpaceChanges) {
  fake_video::Options options;
  options.poseLookupNs = 200000000;
  fake_video::Install fakes(options);
  fake_xr::install();
  fake_xr::gUnboundedUnsupported = false;
  fake_xr::setHandles(0x2b, 0x3);  // a session whose `world` is UNBOUNDED, and the app's LOCAL
  ASSERT_EQ(fake_xr::gWorldType, XR_REFERENCE_SPACE_TYPE_UNBOUNDED_MSFT);
  ml2rec::XrReader& xr = ml2rec::XrReader::get();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  poses.start();
  const int64_t t = ml2rec::monotonicNs();
  const uint64_t epoch = xr.spaceEpoch();
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(poses.request(i, t + i * 1000, t + i * 1000 + fake_video::kMlTimeOffsetNs, epoch));
  }
  std::this_thread::sleep_for(50ms);
  fake_xr::setHandles(0x2b, 0x4);  // another app space
  fake_xr::changeSpace(XR_REFERENCE_SPACE_TYPE_LOCAL, {{0.5f, 0, 0}, {0, 0, 0, 1}}, true, 0x2b);
  EXPECT_EQ(xr.spaceEpoch(), epoch);
  std::this_thread::sleep_for(800ms);
  for (int i = 0; i < 3; ++i) {
    ml2rec::FramePoses p;
    EXPECT_TRUE(poses.take(i, &p)) << i;
    EXPECT_FALSE(p.spaceChanged) << i;
    EXPECT_FALSE(std::isnan(p.headInWorld.position.x)) << i;
  }
  poses.stop();
  fake_xr::setAppInWorld({});
  fake_xr::setHandles(fake_xr::kSession);
  EXPECT_EQ(poses.counts().spaceChanged, 0u);
}

// A result that comes after its frame was written is not taken by a later frame.
TEST(PoseThread, TakesOnlyTheFramesOwnResult) {
  fake_video::Options options;
  options.poseLookupNs = 50000000;
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  poses.start();
  const int64_t t = ml2rec::monotonicNs();
  const uint64_t epoch = ml2rec::XrReader::get().spaceEpoch();
  ASSERT_TRUE(poses.request(1, t, t + fake_video::kMlTimeOffsetNs, epoch));
  ASSERT_TRUE(poses.request(2, t + 1000, t + 1000 + fake_video::kMlTimeOffsetNs, epoch));
  ml2rec::FramePoses p;
  EXPECT_FALSE(poses.take(1, &p));  // not looked up yet: written without
  std::this_thread::sleep_for(300ms);  // both are looked up now, the first too late
  EXPECT_FALSE(poses.take(1, &p));
  EXPECT_TRUE(poses.take(2, &p));
  poses.stop();
  EXPECT_EQ(poses.counts().notReady, 2u);
  EXPECT_EQ(p.headInMlworld.orientation.y,
            ml2rec::mlHeadPose(t + 1000 + fake_video::kMlTimeOffsetNs).orientation.y);
}

// In real time. A frame whose lookup is under way when it is written waits for it.
TEST(PoseThread, WaitsBrieflyForALookupUnderWay) {
  fake_video::Options options;
  options.poseLookupNs = 3000000;
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  poses.start();
  const uint64_t epoch = ml2rec::XrReader::get().spaceEpoch();
  ml2rec::FramePoses p;
  for (int64_t pts = 1; pts <= 20; ++pts) {
    const int64_t t = ml2rec::monotonicNs();
    ASSERT_TRUE(poses.request(pts, t, t + fake_video::kMlTimeOffsetNs, epoch));
    EXPECT_TRUE(poses.take(pts, &p)) << pts;
  }
  poses.stop();
  EXPECT_EQ(poses.counts().notReady, 0u);
}

// In real time. Once a wait was in vain, the frames after it do not wait, until a result comes.
TEST(PoseThread, AStalledLookupMakesOneFrameWait) {
  fake_video::Options options;
  options.poseLookupNs = 300000000;
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  poses.start();
  const int64_t t = ml2rec::monotonicNs();
  const uint64_t epoch = ml2rec::XrReader::get().spaceEpoch();
  for (int64_t pts = 1; pts <= 3; ++pts) {
    ASSERT_TRUE(poses.request(pts, t + pts, t + pts + fake_video::kMlTimeOffsetNs, epoch));
  }
  ml2rec::FramePoses p;
  const auto took = [&](int64_t pts) {
    const auto start = std::chrono::steady_clock::now();
    EXPECT_FALSE(poses.take(pts, &p));
    return std::chrono::steady_clock::now() - start;
  };
  EXPECT_GE(took(1), 9ms);
  EXPECT_LT(took(2), 2ms);
  EXPECT_LT(took(3), 2ms);
  poses.stop();
  EXPECT_EQ(poses.counts().notReady, 3u);
}

// The pose thread fails its stream only.
TEST_F(VideoPoses, AFailingLookupFailsTheVideoOnly) {
  fake_video::Options options;
  options.poseLookupThrows = true;
  fake_video::Install fakes(options);
  ml2rec::ManualClock clock;
  create("camera2", test_config::kHeadPose);
  clock.waitForSleepers(4);  // housekeeping, sampler, camera, encoder
  for (int i = 0; i < 1000 && stats().state != ML2REC_STREAM_FAILED; ++i) {
    clock.advanceMs(1);
    std::this_thread::sleep_for(200us);
  }
  EXPECT_EQ(stats().state, static_cast<uint32_t>(ML2REC_STREAM_FAILED));
  clock.advanceMs(500);
  EXPECT_EQ(stats("head_pose").state, static_cast<uint32_t>(ML2REC_STREAM_RUNNING));
  stop(&clock);
}

// Many short recordings, with the pose thread busy while the stream starts and stops.
TEST_F(VideoPoses, StartsAndStopsWhileItLooksUp) {
  fake_video::Options options;
  options.poseLookupNs = 5000000;
  fake_video::Install fakes(options);
  for (int i = 0; i < 10; ++i) {
    create();
    std::this_thread::sleep_for(std::chrono::milliseconds(100 + 7 * i));
    stop();
    const ml2rec_stream_stats st = stats();
    EXPECT_EQ(st.frames_in, st.frames_written + st.frames_dropped);
    EXPECT_NE(st.state, static_cast<uint32_t>(ML2REC_STREAM_FAILED)) << i;
    destroy();
  }
  EXPECT_GE(fake_video::poseLookups(), 10);
}

TEST(PoseThread, RestartResetsTakeStateAndDrainsStaleRequests) {
  fake_video::Options options;
  options.poseLookupNs = 30000000;  // 30 ms -> triggers stall on first take()
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  const uint64_t epoch = ml2rec::XrReader::get().spaceEpoch();

  poses.start();
  const int64_t t0 = ml2rec::monotonicNs();
  for (int64_t pts = 1000; pts < 1010; ++pts) {
    poses.request(pts, t0 + pts, t0 + pts + fake_video::kMlTimeOffsetNs, epoch);
  }
  ml2rec::FramePoses p;
  EXPECT_FALSE(poses.take(1000, &p));  // sets stalled_ = true and lastTakenPtsUs_ = 1000
  poses.stop();
  poses.stop();  // idempotent

  // Restart with a faster lookup and smaller PTS values that would be dropped if state persisted.
  fake_video::Options fast;
  fast.poseLookupNs = 2000000;
  fake_video::Install fastFakes(fast);
  poses.start();
  for (int64_t pts = 1; pts <= 10; ++pts) {
    const int64_t t = ml2rec::monotonicNs();
    ASSERT_TRUE(poses.request(pts, t, t + fake_video::kMlTimeOffsetNs, epoch));
    EXPECT_TRUE(poses.take(pts, &p)) << pts;
  }
  poses.stop();
}

TEST(PoseThread, BurstRequestsAndRepeatedRestartsAreRaceFree) {
  fake_video::Options options;
  options.poseLookupNs = 500000;
  fake_video::Install fakes(options);
  fake_xr::install();
  ml2rec::PoseThread poses([] { ADD_FAILURE() << "the pose thread failed"; });
  const uint64_t epoch = ml2rec::XrReader::get().spaceEpoch();

  for (int cycle = 0; cycle < 4; ++cycle) {
    poses.start();
    std::atomic<bool> done{false};
    std::thread producer([&] {
      const int64_t base = ml2rec::monotonicNs();
      for (int64_t pts = 1; pts <= 40; ++pts) {
        (void)poses.request(pts, base + pts * 1000, base + pts * 1000 + fake_video::kMlTimeOffsetNs,
                            epoch);
        if ((pts % 10) == 0) std::this_thread::sleep_for(1ms);
      }
      done.store(true, std::memory_order_release);
    });
    std::thread consumer([&] {
      ml2rec::FramePoses p;
      int64_t pts = 1;
      while (!done.load(std::memory_order_acquire) || pts <= 40) {
        if (pts <= 40) {
          (void)poses.take(pts++, &p);
        }
      }
    });
    producer.join();
    consumer.join();
    poses.stop();
  }
}

}  // namespace
