#include "wake_signal.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "thread_name.h"

namespace ml2rec {
namespace {

TEST(WakeSignal, FallbackLatchesWakesAcrossIndefiniteWaits) {
  WakeSignal wake(/*forceFallbackForTest=*/true);
  constexpr int kRounds = 10000;
  std::atomic<int> completed{0};
  std::atomic<bool> cancel{false};
  wake.signal();
  std::thread worker([&] {
    nameThread("ml2rec-waketest");
    for (int i = 1; i <= kRounds; ++i) {
      wake.waitForNs(-1, [&] { return cancel.load(); });
      if (cancel.load()) return;
      completed.store(i);
    }
  });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (int i = 1; i <= kRounds; ++i) {
    while (completed.load() < i && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    if (completed.load() != i) {
      cancel.store(true);
      wake.signal();
      break;
    }
    if (i < kRounds) wake.signal();
  }
  worker.join();
  EXPECT_EQ(completed.load(), kRounds);
}

}  // namespace
}  // namespace ml2rec
