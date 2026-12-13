#include "streams.h"

#include <gtest/gtest.h>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "imu.h"
#include "no_alloc.h"
#include "sampler.h"

namespace ml2rec {

TEST(TimeSyncStream, WritesOnlyPairsThatAreLaterThanTheLast) {
  TimeSyncStream stream("TEST");
  WriterBacklog backlog({}, 0, [] { return 0; });
  stream.setBacklog(&backlog);
  stream.start();
  const StreamCounters& c = stream.counters();
  stream.write(1000, 1);
  stream.write(1000, 2);
  stream.write(999, 3);
  EXPECT_EQ(c.framesIn.load(), 1u);
  EXPECT_EQ(c.framesWritten.load(), 1u);
  stream.write(1001, 4);
  EXPECT_EQ(c.framesWritten.load(), 2u);
}

// The health check runs at the moment of a stream's first sample, many times over.
TEST(StreamBase, ASampleDuringTheHealthCheckIsNotLost) {
  constexpr int kRounds = 10000;
  constexpr int64_t kLaterNs = 10000000000LL;
  std::atomic<StreamBase*> stream{nullptr};
  std::atomic<int> started{0}, checked{0};
  std::thread health([&] {
    for (int i = 1; i <= kRounds; ++i) {
      while (started != i) {
      }
      for (volatile int wait = 0; wait < i % 40; wait = wait + 1) {
      }
      stream.load()->updateHealth(kLaterNs);
      checked = i;
    }
  });
  int lost = 0;
  for (int i = 1; i <= kRounds; ++i) {
    TimeSyncStream sample("TEST");
    WriterBacklog backlog({}, 0, [] { return 0; });
    sample.setBacklog(&backlog);
    sample.start();
    stream = &sample;
    started = i;
    sample.write(1000, 1);
    while (checked != i) {
    }
    lost += sample.counters().state == ML2REC_STREAM_LOST;
  }
  health.join();
  EXPECT_EQ(lost, 0);
}

TEST(StreamBase, StatsAndTimePairsAreNeverLate) {
  StatsStream stats;
  XrTimeStream xrTime;
  SystemTimeStream boottime("BOOTTIME", monotonicNs);
  UnityTimeStream unityTime;
  EXPECT_EQ(stats.firstSampleTimeoutNs(), 0);
  EXPECT_EQ(xrTime.firstSampleTimeoutNs(), 0);
  EXPECT_EQ(boottime.firstSampleTimeoutNs(), 0);
  EXPECT_EQ(unityTime.firstSampleTimeoutNs(), 0);
}

TEST(StatsStream, BoundsStallDiagnosticsAndAlwaysWritesTheFinalSnapshot) {
  Sampler sampler;
  SensorThread sensors;
  std::vector<Ticked*> ticked;
  std::vector<FrameDriven*> frameDriven;
  std::vector<std::unique_ptr<StreamBase>> streams;
  streams.push_back(std::make_unique<StatsStream>());
  auto& stats = static_cast<StatsStream&>(*streams.front());
  uint64_t queued = 4096;
  StreamHost host{sampler, sensors, ticked, frameDriven, streams, [&] { return queued; }, "", {}};
  WriterBacklog backlog({1024, 2048}, WriterBacklog::kProdHoldNs, host.writerQueueBytes);
  stats.setBacklog(&backlog);
  stats.join(host);
  stats.start();
  backlog.update();
  ASSERT_FALSE(backlog.smallMayWrite());
  for (int i = 0; i < 3600; ++i) stats.tick(Ticked::When::kRegular);
  const StreamCounters& c = stats.counters();
  EXPECT_EQ(c.framesWritten.load(), 60u);
  EXPECT_EQ(c.framesDropped.load(), 3540u);

  queued = 0;
  backlog.update();
  ASSERT_TRUE(backlog.smallMayWrite());
  stats.tick(Ticked::When::kRegular);
  EXPECT_EQ(c.framesWritten.load(), 61u);
  queued = 4096;
  backlog.update();
  for (int i = 0; i < 61; ++i) stats.tick(Ticked::When::kRegular);
  EXPECT_EQ(c.framesWritten.load(), 121u);
  stats.tick(Ticked::When::kEnd);
  EXPECT_EQ(c.framesWritten.load(), 122u);
  EXPECT_EQ(c.framesIn.load(), c.framesWritten.load() + c.framesDropped.load());
}

TEST(StatsStream, CountsFramesInAndAllocatesNothingWhileStaging) {
  struct ProbeStatsStream : StatsStream {
    bool allowWrite = true;
    bool mayWrite() const override { return allowWrite; }
    const layout::Stats& stagedData() const { return data(); }
  };
  Sampler sampler;
  SensorThread sensors;
  std::vector<Ticked*> ticked;
  std::vector<FrameDriven*> frameDriven;
  std::vector<std::unique_ptr<StreamBase>> streams;
  streams.push_back(std::make_unique<ProbeStatsStream>());
  auto* stats = static_cast<ProbeStatsStream*>(streams.back().get());
  StreamHost host{sampler, sensors, ticked, frameDriven, streams, [] { return 0; }, "", {}};
  WriterBacklog backlog({}, 0, [] { return 0; });
  stats->setBacklog(&backlog);
  stats->join(host);
  stats->start();

  stats->tick(Ticked::When::kStart);
  EXPECT_EQ(stats->counters().framesIn.load(), 0u);
  EXPECT_EQ(stats->counters().framesWritten.load(), 0u);

  stats->tick(Ticked::When::kRegular);
  EXPECT_EQ(stats->counters().framesIn.load(), 1u);
  EXPECT_EQ(stats->counters().framesWritten.load(), 1u);
  EXPECT_EQ(stats->counters().framesDropped.load(), 0u);
  // Snapshot taken before incrementing this stream's framesIn must stay balanced (0 == 0 + 0).
  ASSERT_EQ(stats->stagedData().framesIn.stagedValues().size(), 1u);
  EXPECT_EQ(stats->stagedData().framesIn.stagedValues()[0], 0u);

  // Returning false from mayWrite() stops right before VRS RecordManager insertion, isolating staging.
  stats->allowWrite = false;
  {
    ml2rec::test::ScopedNoAlloc guard;
    stats->tick(Ticked::When::kRegular);
    EXPECT_EQ(guard.allocations(), 0u);
  }
  EXPECT_EQ(stats->counters().framesIn.load(), 2u);
  EXPECT_EQ(stats->counters().framesWritten.load(), 1u);
  EXPECT_EQ(stats->counters().framesDropped.load(), 1u);
  ASSERT_EQ(stats->stagedData().framesIn.stagedValues().size(), 1u);
  EXPECT_EQ(stats->stagedData().framesIn.stagedValues()[0], 1u);
}

}  // namespace ml2rec
