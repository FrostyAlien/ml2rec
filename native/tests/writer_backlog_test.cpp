#include "writer_backlog.h"

#include <gtest/gtest.h>

#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <vrs/DataLayout.h>
#include <vrs/RecordFileReader.h>
#include <vrs/RecordFormatStreamPlayer.h>

#include "clock.h"
#include "fake_file.h"
#include "fake_openxr.h"
#include "fake_video.h"
#include "manual_clock.h"
#include "session.h"
#include "test_config.h"

namespace ml2rec {
namespace {

constexpr int64_t kS = 1000000000LL;

class Backlog : public ::testing::Test {
 protected:
  ManualClock clock_;
  uint64_t queue_ = 0;
  WriterBacklog backlog_{BacklogLimits{1000, 2000}, 2 * kS, [this] { return queue_; }};
};

TEST_F(Backlog, DoesNotCountWhatIsHeldOnPurpose) {
  backlog_.added(5000);
  for (int i = 0; i < 19; ++i) {
    backlog_.update();
    EXPECT_EQ(backlog_.bytes(), 0u);
    clock_.advanceMs(100);
  }
  EXPECT_TRUE(backlog_.videoMayWrite());
}

TEST_F(Backlog, CountsWhatIsDueAndNotCollected) {
  backlog_.added(1500);
  backlog_.update();
  clock_.advanceMs(2100);
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 1500u);
  EXPECT_FALSE(backlog_.videoMayWrite());
  EXPECT_TRUE(backlog_.smallMayWrite());
  // First writer collect puts the batch in flight: even if VRS's queue drops to 0 while the last
  // record blocks in write(), bytes remain accounted until the next writer collect proves finish.
  backlog_.collectFromWriter();
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 1500u);
  // While VRS still holds the collected payload in its queue, backlog does not double-count it.
  queue_ = 1500;
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 1500u);
  backlog_.collectFromWriter();
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 1500u);
  queue_ = 0;
  backlog_.collectFromWriter();
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 0u);
}

TEST_F(Backlog, CountsWhatIsCollectedAndNotWritten) {
  queue_ = 2500;
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 2500u);
  EXPECT_FALSE(backlog_.smallMayWrite());
}

TEST_F(Backlog, LosesNoBytesInALongStall) {
  uint64_t total = 0;
  for (int i = 0; i < 6000; ++i) {  // longer than the ring
    backlog_.added(10);
    total += 10;
    backlog_.update();
    clock_.advanceMs(33);
  }
  clock_.advanceMs(2100);
  backlog_.update();
  EXPECT_NEAR(static_cast<double>(backlog_.bytes()), static_cast<double>(total), 20);
  clock_.advanceMs(100);
  backlog_.collectFromWriter();
  backlog_.collectFromWriter();
  backlog_.update();
  EXPECT_EQ(backlog_.bytes(), 0u);
}

// Without video only the housekeeping thread updates it, once a second.
TEST_F(Backlog, FollowsUpdatesOnceASecond) {
  for (int i = 0; i < 10; ++i) {
    backlog_.added(100);
    clock_.advanceMs(1000);
    backlog_.update();
  }
  EXPECT_GE(backlog_.bytes(), 700u);
  EXPECT_LE(backlog_.bytes(), 900u);
}

TEST_F(Backlog, GivesEventsABudgetOfTheirOwn) {
  WriterBacklog backlog{BacklogLimits{1000, 2000, 300}, 2 * kS, [] { return uint64_t{0}; }};
  ASSERT_TRUE(backlog.takeEventBytes(200, true));
  backlog.added(200);
  EXPECT_FALSE(backlog.takeEventBytes(200, true));  // held on purpose, they take memory all the same
  ASSERT_TRUE(backlog.takeEventBytes(100, true));
  backlog.added(100);
  backlog.update();
  clock_.advanceMs(2100);
  backlog.update();
  EXPECT_FALSE(backlog.takeEventBytes(1, true));  // due, and the writer has not collected them
  EXPECT_TRUE(backlog.smallMayWrite());
  // At 2100 ms, a +1 s future-timestamped event could still sit uncollected in RecordManager.
  backlog.collectFromWriter();
  backlog.collectFromWriter();
  EXPECT_FALSE(backlog.takeEventBytes(1, true));
  // Past hold (2 s) + max future offset (1 s): first writer collect queues it, second retires it.
  clock_.advanceMs(1000);
  backlog.collectFromWriter();
  EXPECT_FALSE(backlog.takeEventBytes(1, true));  // still in flight
  backlog.collectFromWriter();
  EXPECT_TRUE(backlog.takeEventBytes(300, true));
}

TEST_F(Backlog, NonWriterCutoffDoesNotAdvanceWatermarks) {
  WriterBacklog backlog{BacklogLimits{1000, 2000, 300}, 2 * kS, [] { return uint64_t{0}; }};
  ASSERT_TRUE(backlog.takeEventBytes(300, true));
  backlog.added(1500);
  backlog.update();
  clock_.advanceMs(3100);
  backlog.update();
  EXPECT_EQ(backlog.bytes(), 1500u);
  // Startup sync collection and watchdog kicks only query cutoffNs() and never retire bytes.
  EXPECT_GT(backlog.cutoffNs(), 0);
  backlog.update();
  EXPECT_EQ(backlog.bytes(), 1500u);
  EXPECT_FALSE(backlog.takeEventBytes(1, true));
}

TEST_F(Backlog, VideoAndSmallFullStillAllowEventsWithinOwnBudget) {
  WriterBacklog backlog{BacklogLimits{1000, 2000, 500}, 2 * kS, [] { return uint64_t{0}; }};
  backlog.added(2500);
  backlog.update();
  clock_.advanceMs(2100);
  backlog.update();
  EXPECT_FALSE(backlog.videoMayWrite());
  EXPECT_FALSE(backlog.smallMayWrite());
  EXPECT_TRUE(backlog.takeEventBytes(250, true));
  EXPECT_TRUE(backlog.takeEventBytes(250, true));
  EXPECT_FALSE(backlog.takeEventBytes(1, true));
}

TEST_F(Backlog, KeepsAReserveOfTheEventsBudgetForTheRecorder) {
  WriterBacklog backlog{BacklogLimits{1000, 2000, 6400}, 2 * kS, [] { return uint64_t{0}; }};
  ASSERT_TRUE(backlog.takeEventBytes(6300));
  EXPECT_FALSE(backlog.takeEventBytes(1));       // the app's: the last 100 bytes are the recorder's
  EXPECT_TRUE(backlog.takeEventBytes(100, true));
  EXPECT_FALSE(backlog.takeEventBytes(1, true));
}

TEST_F(Backlog, ConcurrentAddUpdateAndCollectAreRaceFree) {
  std::atomic<uint64_t> queue{0};
  std::atomic<bool> stop{false};
  WriterBacklog backlog{BacklogLimits{1 << 20, 2 << 20, 512 << 10}, 2 * kS,
                        [&] { return queue.load(std::memory_order_relaxed); }};
  std::thread producer([&] {
    for (int i = 0; i < 2000; ++i) {
      backlog.added(WriterBacklog::heldRecordBytes(128));
      if ((i & 7) == 0 && backlog.takeEventBytes(WriterBacklog::heldRecordBytes(64))) {
        backlog.added(WriterBacklog::heldRecordBytes(64));
      }
      (void)backlog.videoMayWrite();
      (void)backlog.smallMayWrite();
      (void)backlog.bytes();
    }
    stop.store(true, std::memory_order_release);
  });
  std::thread updater([&] {
    while (!stop.load(std::memory_order_acquire)) {
      backlog.update();
      (void)backlog.cutoffNs();
    }
  });
  std::thread writer([&] {
    while (!stop.load(std::memory_order_acquire)) {
      queue.store(1024, std::memory_order_relaxed);
      (void)backlog.collectFromWriter();
      queue.store(0, std::memory_order_relaxed);
      (void)backlog.collectFromWriter();
    }
  });
  producer.join();
  updater.join();
  writer.join();
}

TEST(CheckedDiskFileTest, StallingFileReportsBusyWhileBlockedInWrite) {
  auto file = fake_file::create();
  auto* checked = dynamic_cast<CheckedDiskFile*>(file.get());
  ASSERT_NE(checked, nullptr);
  const std::string path =
      ::testing::TempDir() + "ml2rec_stalling_busy" + std::to_string(getpid()) + ".bin";
  ASSERT_EQ(checked->create(path), 0);
  EXPECT_FALSE(checked->isBusy());
  fake_file::stall();
  const char payload[16] = {};
  int writeErr = -1;
  std::thread writer([&] { writeErr = checked->write(payload, sizeof(payload)); });
  fake_file::waitUntilStalled();
  EXPECT_TRUE(checked->isBusy());
  fake_file::resume();
  writer.join();
  EXPECT_EQ(writeErr, 0);
  EXPECT_FALSE(checked->isBusy());
  EXPECT_EQ(checked->close(), 0);
  std::remove(path.c_str());
}

// What a recording holds, by stream label.
struct Recorded : vrs::RecordFormatStreamPlayer {
  std::map<std::string, std::vector<double>> times;
  std::vector<uint32_t> keyIndex;
  bool onDataLayoutRead(const vrs::CurrentRecord& r, size_t, vrs::DataLayout& dl) override {
    if (r.recordType == vrs::Record::Type::DATA) {
      times[r.fileReader->getTag(r.streamId, "label")].push_back(r.timestamp);
      auto* index = dl.findDataPieceValue<uint32_t>("image_key_frame_index");
      if (index != nullptr) keyIndex.push_back(index->get());
    }
    return true;
  }
};

class StalledDisk : public ::testing::Test {
 protected:
  static constexpr uint32_t kFrameBytes = 65536;

  void start(BacklogLimits limits,
             test_config::Config config =
                 test_config::Config().xr(test_config::kHeadPose).video("rgb_cv", "encoded")) {
    waitFrame_ = fake_xr::install();
    path_ = ::testing::TempDir() + "ml2rec_backlog" + std::to_string(getpid()) + ".vrs";
    session_ = std::make_unique<Session>(limits, fake_file::create());
    ASSERT_EQ(session_->configure(config.json().c_str()), ML2REC_OK);
    ASSERT_EQ(session_->start(path_), ML2REC_OK);
    clock_.waitForSleepers(2);
  }

  // 30 fps of video (2 MB/s) and head pose. Every tenth frame is a keyframe.
  void record(int frames, bool withVideo = true) {
    static const std::vector<uint8_t> payload(kFrameBytes, 0x5a);
    for (int i = 0; i < frames; ++i, ++frame_) {
      fake_xr::waitForFrame(waitFrame_, monotonicNs());
      session_->writeFrame({});
      ml2rec_encoded_frame f{};
      f.capture_t_ns = monotonicNs();
      f.data = payload.data();
      f.size = kFrameBytes;
      f.is_keyframe = frame_ % 10 == 0;
      if (withVideo) session_->writeEncoded(video_, f);
      clock_.advanceNs(33333333);
    }
  }

  // Simulated time runs ahead of the writer, which collects twice a real second.
  void stallOnceTheWriterHasCaughtUp(bool withVideo) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    fake_file::stall();
    record(30, withVideo);
    fake_file::waitUntilStalled();
  }

  ml2rec_stream_stats stats(const std::string& label) {
    for (int32_t i = 0; i < session_->streamCount(); ++i) {
      char name[64];
      session_->streamLabel(i, name, sizeof(name));
      if (label == name) {
        ml2rec_stream_stats st{};
        session_->stats(i, &st);
        return st;
      }
    }
    ADD_FAILURE() << label;
    return {};
  }

  Recorded readBack() {
    session_.reset();
    Recorded out;
    vrs::RecordFileReader reader;
    EXPECT_EQ(reader.openFile(path_), 0);
    for (auto id : reader.getStreams()) reader.setStreamPlayer(id, &out);
    reader.readAllRecords();
    return out;
  }

  void TearDown() override {
    fake_file::resume();
    session_.reset();
    std::remove(path_.c_str());
  }

  ManualClock clock_;
  PFN_xrWaitFrame waitFrame_ = nullptr;
  std::unique_ptr<Session> session_;
  std::string path_;
  const int32_t video_ = 0;
  int frame_ = 0;
};

TEST_F(StalledDisk, VideoIsDroppedFirstUpToItsNextKeyframe) {
  start({4 << 20, 64 << 20});
  record(90);
  EXPECT_EQ(stats("rgb_cv").frames_dropped, 0u);
  stallOnceTheWriterHasCaughtUp(true);
  record(300);  // 4 MiB is 64 of the 330 frames offered since the stall
  const ml2rec_stream_stats video = stats("rgb_cv");
  EXPECT_NEAR(static_cast<double>(video.frames_dropped), 330 - 64, 25);
  EXPECT_EQ(video.frames_in, video.frames_written + video.frames_dropped);
  EXPECT_EQ(stats("head_pose").frames_dropped, 0u);
  EXPECT_NEAR(static_cast<double>(stats("head_pose").frames_written), 60 * 14.0, 12);
  EXPECT_EQ(stats("unity_frame").frames_dropped, 0u);

  fake_file::resume();
  const uint64_t written = stats("rgb_cv").frames_written;
  for (int i = 0; i < 100 && stats("rgb_cv").frames_written == written; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // the writer's own pace is real time
    record(1);
  }
  record(60);
  ASSERT_EQ(session_->stop(), ML2REC_OK);
  const uint64_t writtenVideo = stats("rgb_cv").frames_written;
  const uint64_t writtenHead = stats("head_pose").frames_written;

  const Recorded r = readBack();
  EXPECT_EQ(r.times.at("rgb_cv").size(), writtenVideo);
  EXPECT_EQ(r.times.at("head_pose").size(), writtenHead);
  int gaps = 0;
  const std::vector<double>& t = r.times.at("rgb_cv");
  for (size_t i = 1; i < t.size(); ++i) {
    ASSERT_GT(t[i], t[i - 1]);
    if (t[i] - t[i - 1] > 0.05) {
      ++gaps;
      EXPECT_EQ(r.keyIndex[i], 0u) << "video resumes without a keyframe";
    }
  }
  EXPECT_GE(gaps, 1);
  for (size_t i = 1; i < r.times.at("head_pose").size(); ++i) {
    EXPECT_LT(r.times.at("head_pose")[i] - r.times.at("head_pose")[i - 1], 0.05);
  }
}

TEST_F(StalledDisk, SmallStreamsStopAtTheSecondLimit) {
  start({20000, 40000});
  record(90, false);
  stallOnceTheWriterHasCaughtUp(false);
  record(900, false);
  EXPECT_GT(stats("head_pose").frames_dropped, 100u);
  EXPECT_GT(stats("head_pose").frames_written, 200u);  // more than the 2 s hold
  EXPECT_EQ(stats("stats").frames_dropped, 0u);  // these say what was dropped
  fake_file::resume();
  ASSERT_EQ(session_->stop(), ML2REC_OK);
  const ml2rec_stream_stats head = stats("head_pose");
  EXPECT_EQ(head.frames_in, head.frames_written + head.frames_dropped);
  EXPECT_EQ(readBack().times.at("head_pose").size(), head.frames_written);
}

// The app's marks are few and small, and no later record could replace one.
TEST_F(StalledDisk, EventsAreWrittenPastTheSecondLimit) {
  const auto config = test_config::Config().xr(test_config::kHeadPose).video("rgb_cv", "encoded");
  start({20000, 40000}, test_config::Config(config).stream("events"));
  record(90, false);
  stallOnceTheWriterHasCaughtUp(false);
  const uint64_t before = stats("events").frames_written;  // the sources' states at the start
  record(900, false);
  ASSERT_GT(stats("head_pose").frames_dropped, 100u);
  EXPECT_EQ(session_->mark("a", nullptr, 0), ML2REC_OK);
  int64_t span = 0;
  EXPECT_EQ(session_->beginSpan("b", nullptr, 0, &span), ML2REC_OK);
  // And the recorder's: rgb_cv got no frame, and was late 5 s after it was ready, in the stall.
  EXPECT_EQ(stats("events").frames_written, before + 3);
  EXPECT_EQ(stats("events").frames_dropped, 0u);
  fake_file::resume();
  ASSERT_EQ(session_->stop(), ML2REC_OK);
  const uint64_t written = stats("events").frames_written;
  EXPECT_EQ(readBack().times.at("events").size(), written);
}

// An app that marks without end cannot take all the memory while the storage stalls.
TEST_F(StalledDisk, EventsStopAtTheirOwnBudget) {
  const auto config = test_config::Config().xr(test_config::kHeadPose).video("rgb_cv", "encoded");
  start({20000, 40000, 4000}, test_config::Config(config).stream("events"));
  record(240, false);  // the sources' states and rgb_cv's lateness are written and collected
  stallOnceTheWriterHasCaughtUp(false);
  const uint64_t before = stats("events").frames_written;
  const std::string payload = "\"" + std::string(900, 'x') + "\"";  // 1 KB an event
  uint64_t marked = 0;
  int status = ML2REC_OK;
  while (status == ML2REC_OK && marked < 100) {
    status = session_->mark("a", payload.c_str(), 0);
    if (status == ML2REC_OK) ++marked;
  }
  EXPECT_EQ(status, ML2REC_ERR_FULL);
  // 1 KB each in 4 KB, less the recorder's reserve and what it may still hold of its own.
  EXPECT_GE(marked, 2u);
  EXPECT_LE(marked, 4u);
  int64_t span = 0;
  EXPECT_EQ(session_->beginSpan("b", nullptr, 0, &span), ML2REC_OK);  // a small one still fits
  EXPECT_EQ(session_->beginSpan("b", payload.c_str(), 0, &span), ML2REC_ERR_FULL);
  ml2rec_stream_stats events = stats("events");
  EXPECT_EQ(events.frames_written, before + marked + 1);
  EXPECT_EQ(events.frames_dropped, 2u);
  EXPECT_EQ(events.frames_in, events.frames_written + events.frames_dropped);
  const uint64_t statsWritten = stats("stats").frames_written;
  record(60, false);
  EXPECT_GE(stats("stats").frames_written, statsWritten + 2);  // they say what was dropped

  fake_file::resume();
  status = ML2REC_ERR_FULL;
  for (int i = 0; i < 150 && status == ML2REC_ERR_FULL; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));  // the writer's own pace is real time
    record(1, false);
    status = session_->mark("a", payload.c_str(), 0);
  }
  EXPECT_EQ(status, ML2REC_OK);
  ASSERT_EQ(session_->stop(), ML2REC_OK);
  events = stats("events");
  EXPECT_EQ(events.frames_in, events.frames_written + events.frames_dropped);
  EXPECT_EQ(readBack().times.at("events").size(), events.frames_written);
}

TEST_F(StalledDisk, AFullDiskFailsEveryStreamAndKeepsWhatCameBefore) {
  start({64 << 20, 256 << 20});
  record(90);
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));  // the writer catches up
  const double fullAtS = static_cast<double>(monotonicNs()) * 1e-9;
  fake_file::fail();
  const auto full = std::chrono::steady_clock::now();
  int status = ML2REC_OK;
  while (status == ML2REC_OK && std::chrono::steady_clock::now() - full < std::chrono::seconds(5)) {
    record(3);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    fake_xr::waitForFrame(waitFrame_, monotonicNs());
    status = session_->writeFrame({});
  }
  // The writer tries twice a second and the session looks once a second: on the headset, about 1.5 s.
  EXPECT_EQ(status, ML2REC_ERR_IO);
  EXPECT_LT(std::chrono::steady_clock::now() - full, std::chrono::seconds(2));
  ml2rec_health health{};
  ASSERT_EQ(session_->health(&health), ML2REC_OK);
  EXPECT_EQ(health.file_failed, 1u);
  for (int32_t i = 0; i < session_->streamCount(); ++i) {
    char label[64];
    session_->streamLabel(i, label, sizeof(label));
    ml2rec_stream_stats st{};
    session_->stats(i, &st);
    EXPECT_EQ(st.state, ML2REC_STREAM_FAILED) << label;
  }

  const auto stopping = std::chrono::steady_clock::now();
  EXPECT_EQ(session_->stop(), ML2REC_ERR_IO);
  EXPECT_LT(std::chrono::steady_clock::now() - stopping, std::chrono::seconds(1));
  const Recorded r = readBack();  // the file opens without its index
  ASSERT_GT(r.times.count("head_pose"), 0u);
  ASSERT_FALSE(r.times.at("head_pose").empty());
  for (double t : r.times.at("head_pose")) ASSERT_LT(t, fullAtS);
}

TEST_F(StalledDisk, PermanentWriteFailureStopsCamerasAndProducersPromptly) {
  fake_video::Install fakes;
  start({64 << 20, 256 << 20},
        test_config::Config().xr(test_config::kHeadPose).video("rgb_cv", "camera2"));
  clock_.waitForSleepers(4);  // housekeeping, sampler, camera, encoder
  clock_.advanceMs(1000);
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));  // let writer flush once
  fake_file::fail();
  const auto failedAt = std::chrono::steady_clock::now();
  bool cameraClosed = false;
  while (std::chrono::steady_clock::now() - failedAt < std::chrono::seconds(5)) {
    clock_.advanceMs(50);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const std::vector<std::string> ev = fake_video::events();
    if (std::find(ev.begin(), ev.end(), "rgb_cv camera closed") != ev.end()) {
      cameraClosed = true;
      break;
    }
  }
  EXPECT_TRUE(cameraClosed) << "camera was not closed promptly on write failure";
  ml2rec_health health{};
  ASSERT_EQ(session_->health(&health), ML2REC_OK);
  EXPECT_EQ(health.file_failed, 1u);
  EXPECT_EQ(session_->writeFrame({}), ML2REC_ERR_IO);
  const uint64_t headBefore = stats("head_pose").frames_in;
  clock_.advanceMs(500);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(stats("head_pose").frames_in, headBefore);
  EXPECT_EQ(session_->stop(), ML2REC_ERR_IO);
  EXPECT_EQ(fake_video::violations(), 0);
}

TEST_F(StalledDisk, StopBoundsSlowDiskWaitAndWaitClosedGivesTheRealEnd) {
  waitFrame_ = fake_xr::install();
  path_ = ::testing::TempDir() + "ml2rec_bounded_stop" + std::to_string(getpid()) + ".vrs";
  const auto config = test_config::Config().xr(test_config::kHeadPose).video("rgb_cv", "encoded");
  session_ = std::make_unique<Session>(BacklogLimits{64 << 20, 256 << 20}, fake_file::create(),
                                       Session::kMaxPartMb, DiskSyncThread::kDefaultIntervalNs, 0.5,
                                       /*fileCloseBoundNs=*/200000000LL);
  ASSERT_EQ(session_->configure(config.json().c_str()), ML2REC_OK);
  EXPECT_EQ(session_->waitClosed(), ML2REC_ERR_STATE);  // no stop yet
  ASSERT_EQ(session_->start(path_), ML2REC_OK);
  clock_.waitForSleepers(2);
  record(90);
  stallOnceTheWriterHasCaughtUp(true);
  record(30);

  // Stop says the file is still closing after the 200 ms bound rather than hanging on kernel I/O,
  // and rather than calling the recording failed.
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_EQ(session_->stop(), ML2REC_ERR_CLOSING);
  const auto waited = std::chrono::steady_clock::now() - t0;
  EXPECT_GE(waited, std::chrono::milliseconds(180));
  EXPECT_LT(waited, std::chrono::milliseconds(1500));

  // While closeThread_ still owns the file I/O, another session cannot start yet.
  const std::string secondPath = path_ + ".second";
  Session second;
  ASSERT_EQ(second.configure(test_config::Config().json().c_str()), ML2REC_OK);
  EXPECT_THROW(second.start(secondPath), AlreadyRecording);

  // waitClosed waits for the in-flight I/O once the disk unblocks, and gives the close's own result:
  // the file is whole, and the slot is free.
  std::thread unblocker([] {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    fake_file::resume();
  });
  EXPECT_EQ(session_->waitClosed(), ML2REC_OK);
  unblocker.join();
  EXPECT_EQ(session_->waitClosed(), ML2REC_OK);  // again, at once
  session_.reset();
  const Recorded r = readBack();
  EXPECT_FALSE(r.times.at("head_pose").empty());
  ASSERT_EQ(second.start(secondPath), ML2REC_OK);
  EXPECT_EQ(second.stop(), ML2REC_OK);
  EXPECT_EQ(second.waitClosed(), ML2REC_OK);  // a stop that closed the file in time says the same
  std::remove(secondPath.c_str());
}

}  // namespace
}  // namespace ml2rec
