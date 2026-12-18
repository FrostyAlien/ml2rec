#include "live_frames.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <new>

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
    : LiveFrameRing(width, height, width, height, intervalFrames) {}

LiveFrameRing::LiveFrameRing(uint32_t srcWidth, uint32_t srcHeight, uint32_t liveWidth,
                             uint32_t liveHeight, uint32_t intervalFrames)
    : srcWidth_(srcWidth),
      srcHeight_(srcHeight),
      width_(liveWidth),
      height_(liveHeight),
      intervalFrames_(intervalFrames) {
  if (width_ < srcWidth_ || height_ < srcHeight_) {
    resampler_.emplace(srcWidth_, srcHeight_, width_, height_);
    if (!resampler_->valid()) throw std::bad_alloc();
  }
  for (Slot& s : slots_) {
    s.pixels.resize(static_cast<size_t>(width_) * height_ * 3 / 2);
  }
  recycle();
}

void LiveFrameRing::recycle() {
  for (size_t i = 0; i < slots_.size(); ++i) {
    Slot& s = slots_[i];
    if (s.state == State::kFree ||
        (s.state == State::kReady && s.holds == 0 && static_cast<int>(i) != latest_)) {
      s.state = State::kWriting;
      available_.push(static_cast<int>(i));  // one entry at most per slot
    }
  }
}

void LiveFrameRing::collectCopies() {
  Completion c;
  while (completed_.pop(&c)) {
    completeSlotLocked(c.slot, c.rawNs, c.arrivalTNs);
  }
  recycle();
}

int LiveFrameRing::reuseAwaiting() {
  int awaiting = -1;
  for (size_t i = 0; i < slots_.size(); ++i) {
    const Slot& s = slots_[i];
    if (s.state == State::kAwaiting &&
        (awaiting < 0 || s.frame.raw_capture_time_ns < slots_[awaiting].frame.raw_capture_time_ns)) {
      awaiting = static_cast<int>(i);
    }
  }
  if (awaiting >= 0) {
    ++stats_.frames_unmatched;
    slots_[awaiting].state = State::kWriting;
  }
  return awaiting;
}

void LiveFrameRing::noteInvalidImage(const ml2rec_image_frame& image) {
  framesIn_.fetch_add(1, std::memory_order_relaxed);
  const uint64_t invalid = invalid_.fetch_add(1, std::memory_order_relaxed) + 1;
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

// The image thread exclusively owns a reserved slot's pixels until it posts completion.
uint8_t* LiveFrameRing::reservedPixels(int slot) NO_THREAD_SAFETY_ANALYSIS {
  return slots_[slot].pixels.data();
}

LiveFrameRing::FanoutReservation LiveFrameRing::reserveSlotNonBlocking(
    const ml2rec_image_frame& image) {
  const bool liveSize = image.width == width_ && image.height == height_;
  const bool sourceSize = image.width == srcWidth_ && image.height == srcHeight_;
  if ((!liveSize && !sourceSize) || !validNv12Input(image)) {
    noteInvalidImage(image);
    return {};
  }
  framesIn_.fetch_add(1, std::memory_order_relaxed);
  if (offered_ % intervalFrames_ != 0) {
    ++offered_;
    return {};
  }
  int slot = -1;
  if (!available_.pop(&slot)) {
    if (mutex_.try_lock()) {
      std::lock_guard<std::mutex> lock(mutex_, std::adopt_lock);
      collectCopies();
      if (!available_.pop(&slot)) slot = reuseAwaiting();
      if (slot < 0) {
        ++offered_;
        ++stats_.frames_skipped;
        return {};
      }
    } else {
      contentionSkips_.fetch_add(1, std::memory_order_relaxed);
      return {};  // Retry on the very next image.
    }
  }
  ++offered_;
  return {slot, reservedPixels(slot)};
}

LiveFrameRing::FanoutReservation LiveFrameRing::copyToSlotNonBlocking(
    const ml2rec_image_frame& image) {
  const auto res = reserveSlotNonBlocking(image);
  if (res) {
    if (image.width == width_ && image.height == height_) {
      copyToNv12(image, res.pixels, width_, height_);
    } else {
      resampler().resizeToNv12(image, res.pixels);
    }
  }
  return res;
}

bool LiveFrameRing::offerImage(const ml2rec_image_frame& image, int64_t arrivalTNs) {
  return finishSlot(copyToSlotNonBlocking(image), image.raw_capture_time_ns, arrivalTNs);
}

bool LiveFrameRing::finishSlot(FanoutReservation res, int64_t rawCaptureTimeNs,
                               int64_t arrivalTNs) {
  if (!res) {
    return false;
  }
  if (mutex_.try_lock()) {
    std::lock_guard<std::mutex> lock(mutex_, std::adopt_lock);
    collectCopies();
    const bool published = completeSlotLocked(res.slot, rawCaptureTimeNs, arrivalTNs);
    recycle();
    return published;
  }
  completed_.push({res.slot, rawCaptureTimeNs, arrivalTNs});  // one completion per slot
  return false;
}

void LiveFrameRing::addResult(const ml2rec_live_frame& meta) {
  std::lock_guard<std::mutex> lock(mutex_);
  collectCopies();
  if (meta.raw_capture_time_ns <= latestRawNs_) {
    return;
  }
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (slots_[i].state == State::kAwaiting &&
        slots_[i].frame.raw_capture_time_ns == meta.raw_capture_time_ns) {
      publish(i, meta);
      recycle();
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
  if (downscales() && s.frame.intrinsics_valid) {
    float* k = s.frame.intrinsics;
    if (!matchesCaptureDimension(k[0], srcWidth_) || !matchesCaptureDimension(k[1], srcHeight_) ||
        !std::all_of(k + 2, k + 6, [](float v) { return std::isfinite(v); })) {
      s.frame.intrinsics_valid = 0;
    } else {
      // CV calibration uses pixel centers even when Main supplies ISP-sized pixels.
      const double scale = static_cast<double>(width_) / srcWidth_;
      k[0] = static_cast<float>(width_);
      k[1] = static_cast<float>(height_);
      k[2] = static_cast<float>(k[2] * scale);
      k[3] = static_cast<float>(k[3] * scale);
      k[4] = static_cast<float>((k[4] + 0.5) * scale - 0.5);
      k[5] = static_cast<float>((k[5] + 0.5) * scale - 0.5);
    }
  }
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
  collectCopies();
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
  collectCopies();
  const uint64_t slot = lease % kSlots;
  Slot& s = slots_[slot];
  const auto end = s.leases.begin() + s.holds;
  const auto held = std::find(s.leases.begin(), end, lease);
  if (held == end || s.state != State::kReady) {
    return ML2REC_ERR_INVALID_ARG;
  }
  *held = *(end - 1);
  --s.holds;
  recycle();
  return ML2REC_OK;
}

ml2rec_live_frame_stats LiveFrameRing::stats() {
  std::lock_guard<std::mutex> lock(mutex_);
  collectCopies();
  ml2rec_live_frame_stats out = stats_;
  out.frames_in = framesIn_.load(std::memory_order_relaxed);
  out.frames_skipped += contentionSkips_.load(std::memory_order_relaxed);
  out.frames_invalid = invalid_.load(std::memory_order_relaxed);
  return out;
}

LiveFrames::LiveFrames(const VideoConfig& config)
    : ring_(config.width, config.height, config.liveWidth, config.liveHeight,
            config.liveFrameIntervalFrames) {}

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

void LiveFrames::onFanoutFrameArrived(const std::atomic<bool>& cameraLost) {
  // Recheck after clearing so a trailing frame cannot hide a concurrent onCameraFailed().
  if (readerFailed() && !cameraLost.load(std::memory_order_seq_cst)) {
    readerFailed_.store(false, std::memory_order_seq_cst);
    if (cameraLost.load(std::memory_order_seq_cst)) {
      readerFailed_.store(true, std::memory_order_release);
    }
  }
}

void LiveFrames::onReaderFailed() {
  if (!readerFailed_.exchange(true)) LOGW("live frames: the frame reader failed");
}

FanoutFrame::FanoutFrame(const ml2rec_image_frame& image, const VideoConfig& cfg, LiveFrames* live,
                         const std::atomic<bool>& cameraLost) {
  // Reject malformed images up front so they count once and never dequeue an encoder input buffer.
  if (image.width != cfg.width || image.height != cfg.height || !validNv12Input(image)) {
    if (live) live->ring().noteInvalidImage(image);
    return;
  }
  encodeSrc_ = &image;
  if (!live) return;

  arrivalTNs_ = monotonicNs();
  live->onFanoutFrameArrived(cameraLost);
  ring_ = &live->ring();
  if (ring_->downscales()) {
    slot_ = ring_->reserveSlotNonBlocking(image);
    if (slot_) resize_ = &ring_->resampler();
    return;
  }
  slot_ = ring_->copyToSlotNonBlocking(image);
  if (!slot_) return;

  // Only a full-size slot can feed the encoder from cache. Smaller slots share its gralloc read.
  const uint32_t w = cfg.width;
  const uint32_t h = cfg.height;
  cached_ = {};
  cached_.raw_capture_time_ns = image.raw_capture_time_ns;
  cached_.width = w;
  cached_.height = h;
  cached_.pixel_format = ML2REC_PIXEL_NV12;
  cached_.plane_data[0] = slot_.pixels;
  cached_.plane_data[1] = slot_.pixels + static_cast<size_t>(w) * h;
  cached_.plane_row_stride[0] = w;
  cached_.plane_row_stride[1] = w;
  cached_.plane_pixel_stride[0] = 1;
  cached_.plane_pixel_stride[1] = 2;
  cached_.plane_data_length[0] = w * h;
  cached_.plane_data_length[1] = w * h / 2;
  encodeSrc_ = &cached_;
}

FanoutFrame::~FanoutFrame() {
  if (slot_) ring_->finishSlot(slot_, encodeSrc_->raw_capture_time_ns, arrivalTNs_);
}

}  // namespace ml2rec
