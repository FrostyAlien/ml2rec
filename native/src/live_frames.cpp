#include "live_frames.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "clock.h"
#include "logging.h"
#include "nv12.h"
#include "thread_guard.h"

namespace ml2rec {
namespace {

void put(const Pose& pose, float* txyz, float* qxyzw) {
  txyz[0] = pose.position.x;
  txyz[1] = pose.position.y;
  txyz[2] = pose.position.z;
  qxyzw[0] = pose.orientation.x;
  qxyzw[1] = pose.orientation.y;
  qxyzw[2] = pose.orientation.z;
  qxyzw[3] = pose.orientation.w;
}

}  // namespace

ml2rec_live_frame liveFrameMeta(const FrameMeta& meta) {
  ml2rec_live_frame f{};
  f.t_ns = meta.captureTNs;
  f.raw_capture_time_ns = meta.rawTimeNs;
  f.capture_ml_time_ns = meta.captureMlTimeNs;
  f.frame_number = meta.frameNumber;
  f.capture_time_source = static_cast<uint32_t>(meta.captureTimeSource);
  f.intrinsics_valid = meta.intrinsicsValid ? 1 : 0;
  std::memcpy(f.intrinsics, meta.intrinsics, sizeof(f.intrinsics));
  f.exposure_s = meta.exposureS;
  f.gain = meta.gain;
  f.pose_valid = meta.poseValid ? 1 : 0;
  const Pose camera = meta.poseValid ? Pose{meta.position, meta.orientation} : Pose::unknown();
  put(camera, f.t_mlworld_camera_txyz_m, f.t_mlworld_camera_qxyzw);
  put(meta.headInWorld, f.t_world_head_txyz_m, f.t_world_head_qxyzw);
  put(meta.headInMlworld, f.t_mlworld_head_txyz_m, f.t_mlworld_head_qxyzw);
  // NaN in any of them makes it NaN.
  put(compose(compose(meta.headInWorld, inverse(meta.headInMlworld)), camera),
      f.t_world_camera_txyz_m, f.t_world_camera_qxyzw);
  return f;
}

LiveFrameRing::LiveFrameRing(uint32_t width, uint32_t height, uint32_t intervalFrames)
    : width_(width), height_(height), intervalFrames_(intervalFrames) {
  for (Slot& s : slots_) {
    s.pixels.resize(static_cast<size_t>(width) * height * 3 / 2);
  }
}

int LiveFrameRing::pickSlot() {
  for (Slot& s : slots_) {
    if (s.state == State::kWriting && s.abandoned.load(std::memory_order_acquire)) {
      s.abandoned.store(false, std::memory_order_relaxed);
      s.state = State::kFree;
    }
  }
  int free = -1, awaiting = -1;
  for (size_t i = 0; i < slots_.size(); ++i) {
    const Slot& s = slots_[i];
    if (s.holds > 0 || static_cast<int>(i) == latest_) {
      continue;
    }
    if (s.state == State::kFree || s.state == State::kReady) {
      if (free < 0 || s.sequence < slots_[free].sequence) free = static_cast<int>(i);
    } else if (s.state == State::kAwaiting) {
      if (awaiting < 0 || s.frame.raw_capture_time_ns < slots_[awaiting].frame.raw_capture_time_ns) {
        awaiting = static_cast<int>(i);
      }
    }
  }
  if (free < 0 && awaiting >= 0) {
    ++stats_.frames_unmatched;  // its result is late or lost: the newer frame has it
    return awaiting;
  }
  return free;
}

void LiveFrameRing::noteInvalidImage(const ml2rec_image_frame& image) {
  uint64_t invalid = 0;
  {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (lock.owns_lock()) {
      ++stats_.frames_in;
      invalid = ++stats_.frames_invalid;
    } else {
      untrackedFramesIn_.fetch_add(1, std::memory_order_relaxed);
      invalid = untrackedInvalid_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
  }
  if (invalid == 1 || (invalid & (invalid - 1)) == 0) {
    LOGW("live frames: rejected invalid image #%llu (%ux%u, fmt=%u)",
         static_cast<unsigned long long>(invalid), image.width, image.height, image.pixel_format);
  }
}

bool LiveFrameRing::completeSlotLocked(int slot, int64_t rawNs, int64_t arrivalTNs) {
  Slot& s = slots_[slot];
  s.frame = {};
  s.frame.raw_capture_time_ns = rawNs;
  s.frame.arrival_t_ns = arrivalTNs;
  while (!results_.empty() && results_.front().raw_capture_time_ns < rawNs) {
    results_.pop();  // frames that were not copied
  }
  if (rawNs <= latestRawNs_) {
    s.state = State::kFree;  // a newer frame is out already
    ++stats_.frames_unmatched;
  } else if (!results_.empty() && results_.front().raw_capture_time_ns == rawNs) {
    const ml2rec_live_frame meta = results_.front();
    results_.pop();
    publish(static_cast<size_t>(slot), meta);
    return true;
  } else {
    s.state = State::kAwaiting;
  }
  return false;
}

LiveFrameRing::FanoutReservation LiveFrameRing::copyToSlotNonBlocking(
    const ml2rec_image_frame& image) {
  if (image.width != width_ || image.height != height_ || !validNv12Input(image)) {
    noteInvalidImage(image);
    return {};
  }
  const bool wanted = (offered_ % intervalFrames_) == 0;
  int slot = -1;
  {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
      untrackedFramesIn_.fetch_add(1, std::memory_order_relaxed);
      if (wanted) {
        // Leave offered_ on the wanted phase so the next uncontended frame retries immediately.
        contentionSkips_.fetch_add(1, std::memory_order_relaxed);
      } else {
        ++offered_;
      }
      return {};
    }
    ++offered_;
    ++stats_.frames_in;
    if (!wanted) {
      return {};
    }
    slot = pickSlot();
    if (slot < 0) {
      ++stats_.frames_skipped;
      return {};
    }
    slots_[slot].abandoned.store(false, std::memory_order_relaxed);
    slots_[slot].state = State::kWriting;
  }
  copyToNv12(image, slots_[slot].pixels.data(), width_, height_);
  return {slot, slots_[slot].pixels.data()};
}

bool LiveFrameRing::offerImage(const ml2rec_image_frame& image, int64_t arrivalTNs) {
  return finishSlot(copyToSlotNonBlocking(image), image.raw_capture_time_ns, arrivalTNs);
}

bool LiveFrameRing::finishSlot(FanoutReservation res, int64_t rawCaptureTimeNs,
                               int64_t arrivalTNs) {
  if (!res) {
    return false;
  }
  std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    slots_[res.slot].abandoned.store(true, std::memory_order_release);
    contentionSkips_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  return completeSlotLocked(res.slot, rawCaptureTimeNs, arrivalTNs);
}

void LiveFrameRing::addResult(const ml2rec_live_frame& meta) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (meta.raw_capture_time_ns <= latestRawNs_) {
    return;
  }
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (slots_[i].state == State::kAwaiting &&
        slots_[i].frame.raw_capture_time_ns == meta.raw_capture_time_ns) {
      publish(i, meta);
      return;
    }
  }
  results_.push(meta);  // drops the oldest
}

void LiveFrameRing::publish(size_t slot, const ml2rec_live_frame& meta) {
  Slot& s = slots_[slot];
  const int64_t arrivalTNs = s.frame.arrival_t_ns;
  s.frame = meta;
  s.frame.arrival_t_ns = arrivalTNs;
  s.frame.data = s.pixels.data();
  s.frame.width = width_;
  s.frame.height = height_;
  s.sequence = ++sequence_;
  s.frame.lease = s.sequence * kSlots + slot;
  s.state = State::kReady;
  latest_ = static_cast<int>(slot);
  latestRawNs_ = meta.raw_capture_time_ns;
  ++stats_.frames_published;
  for (Slot& other : slots_) {
    if (other.state == State::kAwaiting && other.frame.raw_capture_time_ns < latestRawNs_) {
      other.state = State::kFree;  // its result was lost: it can never be the newest
      ++stats_.frames_unmatched;
    }
  }
  while (!results_.empty() && results_.front().raw_capture_time_ns <= latestRawNs_) {
    results_.pop();
  }
}

int LiveFrameRing::acquire(ml2rec_live_frame* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (latest_ < 0) {
    return ML2REC_ERR_STATE;
  }
  Slot& s = slots_[latest_];
  if (s.holds == kLeasesPerSlot) {
    return ML2REC_ERR_STATE;
  }
  // Each its own, so that releasing one twice cannot release another holder's.
  const uint64_t lease = nextLease_++ * kSlots + static_cast<uint64_t>(latest_);
  s.leases[s.holds++] = lease;
  *out = s.frame;
  out->lease = lease;
  return ML2REC_OK;
}

int LiveFrameRing::release(uint64_t lease) {
  std::lock_guard<std::mutex> lock(mutex_);
  const uint64_t slot = lease % kSlots;
  Slot& s = slots_[slot];
  const auto end = s.leases.begin() + s.holds;
  const auto held = std::find(s.leases.begin(), end, lease);
  if (held == end || s.state != State::kReady) {
    return ML2REC_ERR_INVALID_ARG;
  }
  *held = *(end - 1);
  --s.holds;
  return ML2REC_OK;
}

ml2rec_live_frame_stats LiveFrameRing::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  ml2rec_live_frame_stats out = stats_;
  out.frames_in += untrackedFramesIn_.load(std::memory_order_relaxed);
  out.frames_skipped += contentionSkips_.load(std::memory_order_relaxed);
  out.frames_invalid += untrackedInvalid_.load(std::memory_order_relaxed);
  return out;
}

LiveFrames::LiveFrames(const VideoConfig& config)
    : ring_(config.width, config.height, config.liveFrameIntervalFrames) {}

LiveFrames::~LiveFrames() { stop(); }

void LiveFrames::start() {
  Pending stale;
  while (pending_.pop(&stale)) {
  }
  active_.store(true, std::memory_order_release);
}

void LiveFrames::stop() {
  if (!active_.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  Pending stale;
  while (pending_.pop(&stale)) {
  }
  const ml2rec_live_frame_stats s = ring_.stats();
  LOGI("live frames: %llu in, %llu published, %llu skipped (held or busy), %llu without "
       "a capture result, %llu invalid (%llu results lost)",
       static_cast<unsigned long long>(s.frames_in),
       static_cast<unsigned long long>(s.frames_published),
       static_cast<unsigned long long>(s.frames_skipped),
       static_cast<unsigned long long>(s.frames_unmatched),
       static_cast<unsigned long long>(s.frames_invalid),
       static_cast<unsigned long long>(requestsLost_.load()));
}

uint64_t LiveFrames::expectPoses(const FrameMeta& meta) {
  if (!active_.load(std::memory_order_acquire)) {
    requestsLost_.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  const uint64_t id = nextId_++;
  if (!pending_.push({id, meta})) {
    requestsLost_.fetch_add(1, std::memory_order_relaxed);
    // Still return the monotonic id as a watermark so the next accepted PoseThread callback drains
    // any stranded rejected entries instead of wedging pending_ permanently.
  }
  return id;
}

void LiveFrames::onPoses(uint64_t id, bool hasPoses, const FramePoses& poses) {
  Pending p;
  while (pending_.peek(&p) && p.id < id) {
    pending_.pop(&p);
    // Earlier capture whose PoseThread::request() was rejected when the pose queue was full.
    ring_.addResult(liveFrameMeta(p.meta));
  }
  if (pending_.peek(&p) && p.id == id) {
    pending_.pop(&p);
    if (hasPoses) {
      p.meta.poseValid = poses.cameraValid;
      p.meta.position = poses.cameraPosition;
      p.meta.orientation = poses.cameraOrientation;
      p.meta.headInWorld = poses.headInWorld;
      p.meta.headInMlworld = poses.headInMlworld;
    }
    ring_.addResult(liveFrameMeta(p.meta));
  }
}

void LiveFrames::onImage(const ml2rec_image_frame& image) {
  readerFailed_ = false;  // a reader reopened after a pause
  guardThread("live image", [&] { ring_.offerImage(image, monotonicNs()); }, [] {});
}

void LiveFrames::onReaderFailed() {
  if (!readerFailed_.exchange(true)) LOGW("live frames: the frame reader failed");
}

}  // namespace ml2rec
