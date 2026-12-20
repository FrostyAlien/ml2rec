#include "camera_hub.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "camera_rig.h"
#include "clock.h"
#include "fake_openxr.h"
#include "fake_video.h"
#include "manual_clock.h"
#include "no_alloc.h"
#include "stop_event.h"
#include "thread_name.h"

namespace ml2rec {
namespace {

using State = CameraHub::State;

VideoConfig config() {
  VideoConfig cfg;
  cfg.width = 64;
  cfg.height = 32;
  cfg.fps = 30;
  cfg.liveFrameIntervalFrames = 1;
  return cfg;
}

template <typename F>
bool eventually(F ready) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!ready()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

int events(const char* name) {
  const auto all = fake_video::events();
  return static_cast<int>(std::count(all.begin(), all.end(), name));
}

struct Sink : HubSink {
  bool onHubImage(const ml2rec_image_frame& image, const ml2rec_image_frame& encodeSrc,
                  Nv12Resampler* resize, uint8_t* pixels, bool* queued) override {
    if (pixels && !resize && pixels != encodeSrc.plane_data[0]) ++badCopies;
    if (resize) ++resizes;
    const int64_t pts = image.raw_capture_time_ns / 1000;
    if (!images) firstImage = pts;
    lastImage = pts;
    *queued = queueImages;
    ++images;
    return false;
  }
  void onHubInvalidImage() override { ++invalidImages; }
  void onHubCaptureResult(int64_t pts, const FrameMeta& meta) override {
    if (meta.posesRequested && !meta.posesMissing) ++requested;
    if (!results) firstCapture = meta.captureTNs;
    lastResult = pts;
    ++results;
  }
  void onHubCaptureLost() override { ++lostCaptures; }
  void onHubPoses(int64_t pts, const FramePoses&) override {
    lastPose = pts;
    ++poses;
  }
  void onHubCameraOpened() override { ++opened; }
  void onHubStopped() override {
    ++stopped;
    while (holdStop) std::this_thread::yield();
  }
  void onHubCameraLost(CameraFailureReason reason) override {
    if (reason == CameraFailureReason::kDisconnected) ++evicted;
    ++lost;
  }
  void onHubCameraReopened() override { ++reopened; }
  void onHubPoseFailed() override { ++poseFailed; }

  std::atomic<int> images{0}, results{0}, poses{0}, requested{0}, lostCaptures{0};
  std::atomic<int> opened{0}, stopped{0}, lost{0}, evicted{0}, reopened{0}, poseFailed{0};
  std::atomic<int> badCopies{0}, resizes{0}, invalidImages{0};
  std::atomic<int64_t> firstImage{0}, lastImage{0}, firstCapture{0}, lastResult{0}, lastPose{0};
  std::atomic<bool> holdStop{false}, queueImages{true};
};

TEST(CameraHub, ValidatesBeforeAllocatingAndNormalizesFanout) {
  auto cfg = config();
  cfg.liveFrameIntervalFrames = 0;
  EXPECT_THROW((void)std::make_shared<CameraHub>(cfg), std::invalid_argument);
  cfg.liveFrameIntervalFrames = 61;
  EXPECT_THROW((void)std::make_shared<CameraHub>(cfg), std::invalid_argument);
  cfg.liveFrameIntervalFrames = 1;
  cfg.liveWidth = 30;
  EXPECT_THROW((void)std::make_shared<CameraHub>(cfg), std::invalid_argument);
  cfg.liveWidth = 32;
  const auto hub = std::make_shared<CameraHub>(cfg);
  EXPECT_EQ(hub->config().source, VideoSource::kCamera2Fanout);
  EXPECT_EQ(hub->config().liveHeight, 16u);
  EXPECT_EQ(hub->state(), State::kIdle);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(hub->state(), State::kStopped);
  EXPECT_EQ(hub->start(), ML2REC_ERR_STATE);
}

TEST(CameraHub, RespectsRecordingOwnerAndRoundedMrRate) {
  fake_video::Install fakes;
  const auto hub = std::make_shared<CameraHub>(config());
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    gCvOwner = CvOwner::kSession;
  }
  EXPECT_THROW(hub->start(), InvalidStateError);
  EXPECT_EQ(hub->state(), State::kIdle);
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    EXPECT_EQ(gCvOwner, CvOwner::kSession);
    gCvOwner = CvOwner::kNone;
    gActiveMrFps = 60;
  }
  EXPECT_THROW(hub->start(), std::invalid_argument);
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    EXPECT_EQ(gCvOwner, CvOwner::kNone);
    gActiveMrFps = 29.97f;
  }
  EXPECT_EQ(hub->start(), ML2REC_OK);
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    EXPECT_EQ(gActiveMrFps, 29.97f);
    gActiveMrFps = 0;
  }
  EXPECT_EQ(hub->stop(), ML2REC_OK);
}

TEST(CameraHub, StartsBeforeRecorderAndRejectsAnotherHubUntilStopped) {
  fake_video::Install fakes;
  const auto hub = std::make_shared<CameraHub>(config());
  const auto other = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  EXPECT_EQ(fake_video::mlPerceptionPreloads(), 1);
  EXPECT_THROW(other->start(), InvalidStateError);
  EXPECT_EQ(std::make_shared<CameraHub>(config())->stop(), ML2REC_OK);
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    EXPECT_EQ(gCvOwner, CvOwner::kHub);
    EXPECT_EQ(gActiveCvHub.lock(), hub);
  }
  ml2rec_live_frame frame{};
  ASSERT_TRUE(eventually([&] { return hub->acquireFrame(&frame) == ML2REC_OK; }));
  EXPECT_EQ(fake_video::imageTimestamp(frame.data), frame.raw_capture_time_ns);
  EXPECT_EQ(hub->releaseFrame(frame.lease), ML2REC_OK);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  ASSERT_EQ(other->start(), ML2REC_OK);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    EXPECT_EQ(gActiveCvHub.lock(), other);
  }
  EXPECT_EQ(other->stop(), ML2REC_OK);
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST(CameraHub, HotReadsBypassSinkLockWhileStopKeepsOwnership) {
  fake_video::Install fakes;
  Sink sink;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(hub->attach(&sink, 0));
  ml2rec_live_frame held{};
  ASSERT_TRUE(eventually([&] { return hub->acquireFrame(&held) == ML2REC_OK; }));
  sink.holdStop = true;
  std::thread stopper([&] {
    nameThread("test-stop");
    hub->stop();
  });
  EXPECT_TRUE(eventually([&] { return sink.stopped == 1; }));
  {
    std::lock_guard<std::mutex> lock(gCvMutex);
    EXPECT_EQ(gCvOwner, CvOwner::kHub);
    EXPECT_TRUE(gActiveCvHub.expired());
  }
  std::atomic<bool> read{false};
  std::thread reader([&] {
    nameThread("test-state");
    uint32_t state = 0, attached = 0;
    ml2rec_live_frame frame{};
    ml2rec_live_frame_stats stats{};
    EXPECT_EQ(hub->getState(&state, &attached), ML2REC_OK);
    EXPECT_EQ(state, 2u);
    EXPECT_EQ(attached, 1u);
    EXPECT_EQ(hub->stats(&stats), ML2REC_OK);
    EXPECT_EQ(hub->releaseFrame(held.lease), ML2REC_OK);
    if (hub->acquireFrame(&frame) == ML2REC_OK) hub->releaseFrame(frame.lease);
    read = true;
  });
  EXPECT_TRUE(eventually([&] { return read.load(); }));
  sink.holdStop = false;
  reader.join();
  stopper.join();
  EXPECT_FALSE(hub->recordingAttached());
  EXPECT_FALSE(hub->attach(&sink, 0));
  EXPECT_EQ(hub->state(), State::kStopped);
  EXPECT_EQ(sink.stopped, 1);
  std::lock_guard<std::mutex> lock(gCvMutex);
  EXPECT_EQ(gCvOwner, CvOwner::kNone);
}

TEST(CameraHub, CallbackSkewUsesSignedArrivalTimesEvenBetweenLiveFrames) {
  constexpr std::array<int64_t, 5> leads = {-50000001, -50000000, -20000000, -10000000, -5000000};
  constexpr std::array<int64_t, 5> lags = {1, 5000000, 10000000, 20000000, 50000000};
  for (bool imagesFirst : {false, true}) {
    SCOPED_TRACE(imagesFirst);
    const auto& offsets = imagesFirst ? lags : leads;
    fake_video::Options options;
    options.readerImagesFirst = imagesFirst;
    options.deliverResult = [&](CameraListener& camera, int64_t pts, FrameMeta meta) {
      meta.arrivalTNs += offsets.at(meta.frameNumber);
      camera.onCaptureResult(pts, meta);
    };
    fake_video::Install fakes(options);
    ManualClock clock;
    auto cfg = config();
    cfg.liveFrameIntervalFrames = 3;
    const auto hub = std::make_shared<CameraHub>(cfg);
    ASSERT_EQ(hub->start(), ML2REC_OK);
    clock.waitForSleepers(1);
    clock.advanceMs(170);
    ASSERT_EQ(hub->stop(), ML2REC_OK);
    const auto skew = hub->callbackSkewStats();
    EXPECT_EQ(skew.count, offsets.size());
    EXPECT_EQ(skew.minNs, offsets.front());
    EXPECT_EQ(skew.maxNs, offsets.back());
    EXPECT_EQ(skew.resultBeforeImage, imagesFirst ? 0u : offsets.size());
    EXPECT_EQ(skew.resultAfterImage, imagesFirst ? offsets.size() : 0u);
    EXPECT_EQ(skew.sameTime, 0u);
    EXPECT_EQ(skew.skipped, 0u);
    EXPECT_EQ(skew.overwritten, 0u);
    for (size_t i = 0; i < skew.buckets.size(); ++i) {
      EXPECT_EQ(skew.buckets[i], (i >= 5) == imagesFirst ? 1u : 0u) << i;
    }
  }
}

TEST(CameraHub, CallbackSkewEvictsUnpairedImagesWhenResultTimesAreMissing) {
  fake_video::Options options;
  options.readerImagesFirst = true;
  options.deliverResult = [](CameraListener& camera, int64_t pts, FrameMeta meta) {
    if (meta.frameNumber < 33) meta.arrivalTNs = 0;
    camera.onCaptureResult(pts, meta);
  };
  fake_video::Install fakes(options);
  ManualClock clock;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  clock.waitForSleepers(1);
  clock.advanceMs(1140);
  ASSERT_EQ(hub->stop(), ML2REC_OK);
  const auto skew = hub->callbackSkewStats();
  EXPECT_EQ(skew.overwritten, 2u);
  EXPECT_EQ(skew.count, 1u);
  EXPECT_EQ(skew.sameTime, 1u);
  EXPECT_EQ(skew.buckets[5], 1u);
}

TEST(CameraHub, SeparateCallbacksShareOneLookupWithoutAllocating) {
  fake_xr::install();
  std::atomic<size_t> imageAllocs{0}, resultAllocs{0};
  std::thread::id imageThread, resultThread;
  fake_video::Options options;
  options.fanoutResultLagFrames = 0;
  options.deliverFanout = [&](FrameReaderListener& reader, const ml2rec_image_frame& f) {
    imageThread = std::this_thread::get_id();
    test::ScopedNoAlloc guard;
    reader.onImage(f);
    imageAllocs += guard.allocations();
  };
  options.deliverResult = [&](CameraListener& camera, int64_t pts, const FrameMeta& meta) {
    resultThread = std::this_thread::get_id();
    test::ScopedNoAlloc guard;
    camera.onCaptureResult(pts, meta);
    resultAllocs += guard.allocations();
  };
  fake_video::Install fakes(options);
  ManualClock clock;
  Sink sink;
  auto cfg = config();
  cfg.liveWidth = 32;
  const auto hub = std::make_shared<CameraHub>(cfg);
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(hub->attach(&sink, 0));
  clock.waitForSleepers(2);
  clock.advanceMs(270);
  ASSERT_TRUE(eventually([&] { return sink.poses == 8; }));
  EXPECT_EQ(fake_video::poseLookups(), 8);
  EXPECT_EQ(sink.results, 7);
  EXPECT_EQ(sink.requested, 7);
  EXPECT_GT(sink.images, 0);
  EXPECT_GT(sink.resizes, 0);
  ml2rec_live_frame frame{};
  ASSERT_TRUE(eventually([&] { return hub->acquireFrame(&frame) == ML2REC_OK; }));
  EXPECT_EQ(frame.width, 32u);
  EXPECT_TRUE(frame.pose_valid);
  EXPECT_EQ(hub->releaseFrame(frame.lease), ML2REC_OK);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_NE(imageThread, resultThread);
  EXPECT_EQ(imageAllocs, 0u);
  EXPECT_EQ(resultAllocs, 0u);
  const auto skew = hub->callbackSkewStats();
  EXPECT_LE(skew.count, 8u);
  EXPECT_GE(skew.count + skew.skipped, 8u);
  EXPECT_EQ(skew.sameTime, skew.count);
  EXPECT_EQ(skew.buckets[5], skew.count);
  EXPECT_EQ(skew.overwritten, 0u);
  EXPECT_EQ(sink.stopped, 1);
}

TEST(CameraHub, FilledLivePixelsSurviveFailedQueue) {
  struct SentinelSink : Sink {
    bool onHubImage(const ml2rec_image_frame&, const ml2rec_image_frame&, Nv12Resampler* resize,
                    uint8_t* pixels, bool* queued) override {
      if (!resize || !pixels) return false;
      std::fill_n(pixels, 32 * 16 * 3 / 2, 0xa5);
      *queued = false;
      return true;
    }
  } sink;
  fake_video::Install fakes;
  ManualClock clock;
  auto cfg = config();
  cfg.liveWidth = 32;
  const auto hub = std::make_shared<CameraHub>(cfg);
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(hub->attach(&sink, 0));
  clock.waitForSleepers(1);
  clock.advanceMs(70);
  ml2rec_live_frame frame{};
  ASSERT_TRUE(eventually([&] {
    if (hub->acquireFrame(&frame) != ML2REC_OK) return false;
    if (frame.frame_number == 1) return true;
    hub->releaseFrame(frame.lease);
    return false;
  }));
  EXPECT_TRUE(std::all_of(frame.data, frame.data + 32 * 16 * 3 / 2,
                          [](uint8_t value) { return value == 0xa5; }));
  EXPECT_EQ(hub->releaseFrame(frame.lease), ML2REC_OK);
}

TEST(CameraHub, CallbackExceptionsReportCameraFailure) {
  enum class Callback { kImage, kResult, kLoss };
  struct ThrowingSink : Sink {
    explicit ThrowingSink(Callback which) : callback(which) {}
    bool onHubImage(const ml2rec_image_frame&, const ml2rec_image_frame&, Nv12Resampler*,
                    uint8_t*, bool*) override {
      if (callback == Callback::kImage) throw std::runtime_error("image");
      return false;
    }
    void onHubCaptureResult(int64_t, const FrameMeta&) override {
      if (callback == Callback::kResult) throw std::runtime_error("result");
    }
    void onHubCaptureLost() override {
      if (callback == Callback::kLoss) throw std::runtime_error("loss");
    }
    const Callback callback;
  };
  for (Callback which : {Callback::kImage, Callback::kResult, Callback::kLoss}) {
    SCOPED_TRACE(static_cast<int>(which));
    fake_video::Options options;
    options.deliverResult = [](CameraListener& camera, int64_t pts, const FrameMeta& meta) {
      camera.onCaptureResult(pts, meta);
      if (meta.frameNumber == 1) camera.onCaptureLost();
    };
    fake_video::Install fakes(options);
    ManualClock clock;
    ThrowingSink sink(which);
    const auto hub = std::make_shared<CameraHub>(config());
    ASSERT_EQ(hub->start(), ML2REC_OK);
    ASSERT_TRUE(hub->attach(&sink, 0));
    clock.waitForSleepers(1);
    clock.advanceMs(70);
    ASSERT_TRUE(eventually([&] { return sink.lost == 1; }));
    EXPECT_EQ(hub->state(), State::kFailed);
    EXPECT_FALSE(hub->workerFailed());
  }
}

TEST(CameraHub, AnchorAndLastQueuedBoundBothDirectionsOfSkew) {
  for (int lag : {-2, 0, 1, 3}) {
    SCOPED_TRACE(lag);
    fake_video::Options options;
    options.fanoutResultLagFrames = lag;
    options.deliverResult = [](CameraListener& camera, int64_t pts, const FrameMeta& meta) {
      camera.onCaptureLost();
      camera.onCaptureResult(pts, meta);
    };
    fake_video::Install fakes(options);
    ManualClock clock;
    Sink sink;
    auto cfg = config();
    cfg.fps = 60;
    const auto hub = std::make_shared<CameraHub>(cfg);
    ASSERT_EQ(hub->start(), ML2REC_OK);
    clock.waitForSleepers(2);
    const int64_t start = monotonicNs();
    ASSERT_TRUE(hub->attach(&sink, start));
    constexpr int64_t period = 16666666;
    clock.advanceNs(10 * period);
    EXPECT_EQ(sink.firstCapture, start + 3 * period - 20000000);
    EXPECT_GT(sink.firstImage, (start + 2 * period) / 1000);
    EXPECT_EQ(sink.lastImage, (start + (10 + std::min(0, lag)) * period) / 1000);
    EXPECT_EQ(sink.lostCaptures.load(), sink.results.load());
    const int before = sink.lostCaptures;
    const int images = sink.images;
    const int64_t last = sink.lastImage;
    hub->detachImages(&sink);
    clock.advanceNs(4 * period);
    EXPECT_EQ(sink.images, images);
    EXPECT_EQ(sink.lostCaptures, before);
    EXPECT_EQ(sink.lastResult, lag < 0 ? (start + 10 * period) / 1000 : last);
    if (lag > 0) ASSERT_TRUE(eventually([&] { return sink.lastPose == last; }));
    hub->detachSink(&sink);
    EXPECT_FALSE(hub->recordingAttached());
    const int results = sink.results;
    clock.advanceNs(3 * period);
    EXPECT_EQ(sink.results, results);
    EXPECT_EQ(sink.badCopies, 0);
    EXPECT_EQ(hub->stop(), ML2REC_OK);
    const auto skew = hub->callbackSkewStats();
    const size_t pairs = 17 - std::abs(lag);
    EXPECT_LE(skew.count, pairs);
    EXPECT_GE(skew.count + skew.skipped, pairs);
    if (skew.count) {
      EXPECT_EQ(skew.minNs, lag * period);
      EXPECT_EQ(skew.maxNs, lag * period);
    }
    EXPECT_EQ(sink.stopped, 0);
  }
}

TEST(CameraHub, NoQueuedImageClosesResultWindowEvenWithLateResults) {
  fake_video::Options options;
  options.fanoutResultLagFrames = 2;
  fake_video::Install fakes(options);
  ManualClock clock;
  Sink sink;
  sink.queueImages = false;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  clock.waitForSleepers(2);
  for (int ms : {0, 200}) {
    ASSERT_TRUE(hub->attach(&sink, 0));
    clock.advanceMs(ms);
    hub->detachImages(&sink);
    const int results = sink.results;
    clock.advanceMs(100);
    EXPECT_EQ(sink.results, results);
    hub->detachSink(&sink);
  }
  EXPECT_GT(sink.images, 0);
}

TEST(CameraHub, ResumeRejectsIdleAndStoppedEvenAfterPause) {
  fake_video::Install fakes;
  for (bool pause : {false, true}) {
    const auto hub = std::make_shared<CameraHub>(config());
    int64_t asleep = -1;
    EXPECT_EQ(hub->resume(&asleep), ML2REC_ERR_STATE);
    EXPECT_EQ(asleep, 0);
    ASSERT_EQ(hub->start(), ML2REC_OK);
    if (pause) ASSERT_EQ(hub->pause(), ML2REC_OK);
    ASSERT_EQ(hub->stop(), ML2REC_OK);
    for (int attempt = 0; attempt < 2; ++attempt) {
      asleep = -1;
      EXPECT_EQ(hub->resume(&asleep), ML2REC_ERR_STATE);
      EXPECT_EQ(asleep, 0);
    }
  }
}

TEST(CameraHub, StandbyPausesAndOnlyPairedResumeReopens) {
  fake_video::Install fakes;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(eventually([&] { return hub->state() == State::kRunning; }));
  ASSERT_EQ(hub->pause(), ML2REC_OK);
  EXPECT_EQ(hub->pause(), ML2REC_OK);
  ASSERT_TRUE(eventually([&] { return events("rgb_cv fanout released") == 1; }));
  EXPECT_EQ(hub->state(), State::kPaused);
  ml2rec_live_frame frame{};
  EXPECT_EQ(hub->acquireFrame(&frame), ML2REC_ERR_STATE);
  int64_t asleep = -1;
  ASSERT_EQ(hub->resume(&asleep), ML2REC_OK);
  EXPECT_EQ(asleep, 0);
  ASSERT_TRUE(eventually([&] { return hub->state() == State::kRunning; }));
  asleep = -1;
  EXPECT_EQ(hub->resume(&asleep), ML2REC_OK);
  EXPECT_EQ(asleep, 0);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(events("rgb_cv fanout opened"), 2);
}

TEST(CameraHub, AttachRacesPauseAndLastDetachReturnsToStandby) {
  fake_video::Options options;
  options.fanoutResultLagFrames = 1;
  fake_video::Install fakes(options);
  Sink sink, other;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  for (int i = 0; i < 4; ++i) {
    const int images = sink.images;
    std::thread pause([&] {
      nameThread("test-pause");
      EXPECT_EQ(hub->pause(), ML2REC_OK);
    });
    EXPECT_TRUE(hub->attach(&sink, monotonicNs()));
    pause.join();
    EXPECT_FALSE(hub->attach(&other, 0));
    hub->detachImages(&other);
    hub->detachSink(&other);
    ASSERT_TRUE(
        eventually([&] { return sink.images > images && hub->state() == State::kRunning; }));
    hub->detachImages(&sink);
    hub->detachSink(&sink);
    ASSERT_TRUE(eventually([&] { return hub->state() == State::kPaused; }));
    int64_t asleep = -1;
    ASSERT_EQ(hub->resume(&asleep), ML2REC_OK);
    EXPECT_EQ(asleep, 0);
  }
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST(CameraHub, AttachWhilePausedReopensUntilDrainFinishes) {
  fake_video::Install fakes;
  Sink sink;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_EQ(hub->pause(), ML2REC_OK);
  ASSERT_TRUE(eventually([&] { return hub->state() == State::kPaused; }));
  ASSERT_TRUE(hub->attach(&sink, 0));
  ASSERT_TRUE(eventually([&] { return sink.images > 0 && hub->state() == State::kRunning; }));
  hub->detachImages(&sink);
  EXPECT_TRUE(hub->recordingAttached());
  EXPECT_EQ(hub->state(), State::kRunning);
  hub->detachSink(&sink);
  EXPECT_TRUE(eventually([&] { return hub->state() == State::kPaused; }));
}

TEST(CameraHub, SleepReplacesRigSilentlyInEitherResumeOrder) {
  for (bool detachFirst : {true, false}) {
    fake_video::Install fakes;
    ManualClock clock;
    Sink sink;
    const auto hub = std::make_shared<CameraHub>(config());
    ASSERT_EQ(hub->start(), ML2REC_OK);
    ASSERT_TRUE(hub->attach(&sink, 0));
    clock.waitForSleepers(1);
    clock.advanceMs(100);
    ASSERT_GT(sink.images, 0);
    ASSERT_EQ(hub->pause(), ML2REC_OK);
    clock.suspendNs(200000000);
    EXPECT_EQ(hub->pause(), ML2REC_OK);
    clock.suspendNs(100000000);
    if (detachFirst) hub->detachSink(&sink);
    int64_t asleep = 0;
    ASSERT_EQ(hub->resume(&asleep), ML2REC_OK);
    EXPECT_EQ(asleep, 300000000);
    ASSERT_TRUE(eventually([&] {
      clock.advanceMs(20);
      return events("rgb_cv fanout opened") == 2 && hub->state() == State::kRunning;
    }));
    if (!detachFirst) hub->detachSink(&sink);
    EXPECT_EQ(hub->resume(&asleep), ML2REC_OK);
    EXPECT_EQ(asleep, 0);
    EXPECT_EQ(hub->stop(), ML2REC_OK);
    EXPECT_EQ(sink.lost, 0);
    EXPECT_EQ(sink.reopened, 0);
    EXPECT_EQ(events("rgb_cv fanout released"), 2);
  }
}

TEST(CameraHub, StandbyEvictionWaitsForPairedResumeOrAttachment) {
  for (bool attach : {false, true}) {
    fake_video::Options options;
    options.cameraFailsAfterNs = 50000000;
    options.failingCameras = 1;
    options.cameraDisconnected = true;
    fake_video::Install fakes(options);
    Sink sink;
    const auto hub = std::make_shared<CameraHub>(config());
    ASSERT_EQ(hub->start(), ML2REC_OK);
    ASSERT_TRUE(eventually([&] { return hub->state() == State::kFailed; }));
    ml2rec_live_frame_stats stats{};
    EXPECT_EQ(hub->stats(&stats), ML2REC_OK);
    EXPECT_EQ(stats.reader_failed, 1u);
    int64_t asleep = -1;
    EXPECT_EQ(hub->resume(&asleep), ML2REC_OK);
    EXPECT_EQ(asleep, 0);
    EXPECT_EQ(hub->state(), State::kFailed);
    if (attach) {
      ASSERT_TRUE(hub->attach(&sink, 0));
    } else {
      ASSERT_EQ(hub->pause(), ML2REC_OK);
      ASSERT_EQ(hub->resume(&asleep), ML2REC_OK);
    }
    ASSERT_TRUE(eventually([&] { return hub->state() == State::kRunning; }));
    EXPECT_EQ(hub->stats(&stats), ML2REC_OK);
    EXPECT_EQ(stats.reader_failed, 0u);
    EXPECT_EQ(events("rgb_cv fanout opened"), 2);
  }
}

TEST(CameraHub, FailedOpenCanBeRetriedWithoutAnotherRecorder) {
  fake_video::Options options;
  options.cameraOpenFailsOnAttempt = 1;
  fake_video::Install fakes(options);
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(eventually([&] { return hub->state() == State::kFailed; }));
  hub->requestReopenIfLost();
  ASSERT_TRUE(eventually([&] { return hub->state() == State::kRunning; }));
  EXPECT_EQ(events("rgb_cv fanout opening"), 2);
  EXPECT_EQ(events("rgb_cv fanout opened"), 1);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(events("rgb_cv fanout released"), 2);
}

TEST(CameraHub, AttachedEvictionReopensOnceWithFreshKeyframeRequest) {
  fake_video::Options options;
  options.cameraFailsAfterNs = 100000000;
  options.failingCameras = 1;
  options.cameraDisconnected = true;
  options.callsAfterFailing = true;
  fake_video::Install fakes(options);
  ManualClock clock;
  Sink sink;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(hub->attach(&sink, 0));
  clock.waitForSleepers(1);
  clock.advanceMs(150);
  ASSERT_TRUE(eventually([&] { return sink.evicted == 1; }));
  const int opened = sink.opened;
  ASSERT_EQ(hub->pause(), ML2REC_OK);
  int64_t asleep = -1;
  ASSERT_EQ(hub->resume(&asleep), ML2REC_OK);
  hub->requestReopenIfLost();
  ASSERT_TRUE(eventually([&] {
    clock.advanceMs(20);
    return hub->state() == State::kRunning && sink.opened == opened + 1;
  }));
  EXPECT_EQ(sink.lost, 1);
  EXPECT_EQ(sink.reopened, 1);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(sink.stopped, 1);
  EXPECT_EQ(events("rgb_cv fanout opened"), 2);
}

TEST(CameraHub, EvictionDuringOpeningRetriesAfterOpenThreadReturns) {
  enum class Retry { kNone, kAttach, kResume, kRequest };
  for (Retry retry : {Retry::kNone, Retry::kAttach, Retry::kResume, Retry::kRequest}) {
    SCOPED_TRACE(static_cast<int>(retry));
    std::atomic<bool> first{true};
    fake_video::Options options;
    options.onFanoutOpening = [&](CameraListener& camera) {
      if (!first.exchange(false)) return;
      // Hold the first open on the manual clock on both sides of the disconnect.
      StopEvent delay;
      delay.waitForNs(100000000);
      camera.onCameraFailed(CameraFailureReason::kDisconnected);
      delay.waitForNs(100000000);
    };
    fake_video::Install fakes(options);
    ManualClock clock;
    Sink sink;
    const auto hub = std::make_shared<CameraHub>(config());
    ASSERT_EQ(hub->start(), ML2REC_OK);
    clock.waitForSleepers(1);
    if (retry != Retry::kAttach) EXPECT_TRUE(hub->attach(&sink, 0));
    if (retry == Retry::kResume) EXPECT_EQ(hub->pause(), ML2REC_OK);
    clock.advanceMs(100);
    if (retry == Retry::kAttach) EXPECT_TRUE(hub->attach(&sink, 0));
    if (retry == Retry::kResume) {
      int64_t asleep = -1;
      EXPECT_EQ(hub->resume(&asleep), ML2REC_OK);
      EXPECT_EQ(asleep, 0);
    }
    if (retry == Retry::kRequest) hub->requestReopenIfLost();
    EXPECT_EQ(hub->state(), State::kStarting);
    EXPECT_EQ(sink.lost, 0);
    clock.advanceMs(100);
    ASSERT_TRUE(eventually([&] { return sink.evicted == 1; }));
    if (retry == Retry::kNone) {
      EXPECT_EQ(hub->state(), State::kFailed);
    } else {
      ASSERT_TRUE(eventually([&] {
        clock.advanceMs(20);
        return hub->state() == State::kRunning;
      }));
    }
    EXPECT_EQ(hub->stop(), ML2REC_OK);
    EXPECT_EQ(sink.lost, 1);
    EXPECT_EQ(sink.reopened, retry == Retry::kNone ? 0 : 1);
    EXPECT_EQ(events("rgb_cv fanout released"), retry == Retry::kNone ? 1 : 2);
  }
}

TEST(CameraHub, StopBypassesOpeningRetryAndBoundsSlowClose) {
  fake_video::Options options;
  options.onFanoutOpening = [](CameraListener& camera) {
    camera.onCameraFailed(CameraFailureReason::kDisconnected);
  };
  options.cameraOpenNs = 5000000000LL;
  fake_video::Install fakes(options);
  ManualClock clock;
  auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  clock.waitForSleepers(1);
  std::atomic<bool> done{false};
  std::thread stopper([&] {
    nameThread("test-stop");
    EXPECT_EQ(hub->stop(), ML2REC_OK);
    done = true;
  });
  clock.waitForSleepers(2);
  EXPECT_EQ(hub->state(), State::kStopped);
  clock.advanceMs(1999);
  EXPECT_FALSE(done);
  clock.advanceMs(1);
  EXPECT_TRUE(eventually([&] { return done.load(); }));
  clock.advanceMs(3000);
  stopper.join();
  hub.reset();
  EXPECT_TRUE(eventually([&] { return events("rgb_cv fanout released") == 1; }));
  joinClosedCameras();
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST(CameraHub, PoseFailureClosesHardwareAndFailsAttachedSink) {
  fake_video::Options options;
  options.poseLookupThrows = true;
  fake_video::Install fakes(options);
  ManualClock clock;
  Sink sink;
  const auto hub = std::make_shared<CameraHub>(config());
  ASSERT_EQ(hub->start(), ML2REC_OK);
  ASSERT_TRUE(hub->attach(&sink, 0));
  clock.waitForSleepers(1);
  clock.advanceMs(40);
  ASSERT_TRUE(eventually([&] { return hub->state() == State::kFailed; }));
  EXPECT_EQ(sink.poseFailed, 1);
  ml2rec_live_frame_stats stats{};
  EXPECT_EQ(hub->stats(&stats), ML2REC_OK);
  EXPECT_EQ(stats.reader_failed, 1u);
  EXPECT_EQ(sink.lost, 0);
  hub->detachSink(&sink);
  EXPECT_FALSE(hub->attach(&sink, 0));
  hub->requestReopenIfLost();
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  EXPECT_EQ(events("rgb_cv fanout released"), 1);
}

TEST(CameraHub, FourLeasesSurviveRepeatedAttachmentsAndStop) {
  fake_video::Options options;
  options.fanoutResultLagFrames = -1;
  fake_video::Install fakes(options);
  ManualClock clock;
  Sink sink;
  auto cfg = config();
  cfg.liveFrameIntervalFrames = 2;
  auto hub = std::make_shared<CameraHub>(cfg);
  ASSERT_EQ(hub->start(), ML2REC_OK);
  clock.waitForSleepers(2);
  std::array<ml2rec_live_frame, 4> leases{};
  for (size_t i = 0; i < leases.size(); ++i) {
    clock.advanceNs(2 * 33333333);
    ASSERT_TRUE(eventually([&] {
      auto& f = leases[i];
      if (hub->acquireFrame(&f) != ML2REC_OK) return false;
      if (f.frame_number == i * 2) return true;
      hub->releaseFrame(f.lease);
      return false;
    }));
  }
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(hub->attach(&sink, 0));
    const int images = sink.images;
    const int poses = sink.poses;
    clock.advanceNs(6 * 33333333);
    EXPECT_EQ(sink.images, images + 4);
    ASSERT_TRUE(eventually([&] { return sink.poses >= poses + 6; }));
    hub->detachImages(&sink);
    hub->detachSink(&sink);
  }
  ml2rec_live_frame_stats stats{};
  EXPECT_EQ(hub->stats(&stats), ML2REC_OK);
  EXPECT_GT(stats.frames_skipped, 0u);
  EXPECT_EQ(stats.frames_published, 4u);
  EXPECT_EQ(hub->stop(), ML2REC_OK);
  ml2rec_live_frame latest{};
  EXPECT_EQ(hub->acquireFrame(&latest), ML2REC_ERR_STATE);
  const std::weak_ptr<CameraHub> weak = hub;
  auto leaseOwner = hub;
  hub.reset();
  for (const auto& f : leases) {
    EXPECT_EQ(fake_video::imageTimestamp(f.data), f.raw_capture_time_ns);
    EXPECT_EQ(leaseOwner->releaseFrame(f.lease), ML2REC_OK);
    EXPECT_EQ(leaseOwner->releaseFrame(f.lease), ML2REC_ERR_INVALID_ARG);
  }
  leaseOwner.reset();
  EXPECT_TRUE(weak.expired());
  EXPECT_EQ(fake_video::violations(), 0);
}

}  // namespace
}  // namespace ml2rec
