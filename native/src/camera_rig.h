// Opens and closes cameras on threads of their own, so that a stop waits for a slow one only so long:
// after a sleep ML2's mixed reality camera took 7.9 s to close, and an open has no bound. A camera
// still closing is waited for before any camera opens again.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "call_gate.h"
#include "stop_event.h"
#include "thread_annotations.h"
#include "video_platform.h"

namespace ml2rec {

// Passes a camera's calls on until it is closed, after which they are dropped: a camera left to
// close on its own may call it for a while still.
class GatedCameraListener : public CameraListener {
 public:
  explicit GatedCameraListener(CameraListener& target) : target_(target) { gate_.open(); }
  // Returns once no call is under way. Any thread.
  void close() { gate_.close("camera"); }
  // Runs `f` if the gate is open, as a call of the camera's.
  template <typename F>
  void call(F&& f) {
    const CallGate::Pass pass(gate_);
    if (pass) f();
  }

  void onCaptureResult(int64_t ptsUs, const FrameMeta& meta) override {
    const CallGate::Pass pass(gate_);
    if (pass) target_.onCaptureResult(ptsUs, meta);
  }
  void onCaptureLost() override {
    const CallGate::Pass pass(gate_);
    if (pass) target_.onCaptureLost();
  }
  void onCameraFailed(CameraFailureReason reason) override {
    const CallGate::Pass pass(gate_);
    if (pass) target_.onCameraFailed(reason);
  }

 private:
  CameraListener& target_;
  CallGate gate_;
};

// The same for a frame reader.
class GatedReaderListener : public FrameReaderListener {
 public:
  explicit GatedReaderListener(FrameReaderListener& target) : target_(target) { gate_.open(); }
  void close() { gate_.close("reader"); }

  void onImage(const ml2rec_image_frame& image) override {
    const CallGate::Pass pass(gate_);
    if (pass) target_.onImage(image);
  }
  void onReaderFailed() override {
    const CallGate::Pass pass(gate_);
    if (pass) target_.onReaderFailed();
  }

 private:
  FrameReaderListener& target_;
  CallGate gate_;
};

// A camera, and the live-frame reader beside it, as one start opens them, on a thread of its own once
// no camera is closing. Each reaches what it records for only through its gate, so the rig may outlive
// it: at a stop the closer takes the rig whole, the opening included. It holds the encoder's surface
// until it is freed, as the encoder may go first.
class CameraRig : public std::enable_shared_from_this<CameraRig> {
 public:
  // `reader` is null without live frames.
  CameraRig(CameraListener& camera, FrameReaderListener* reader, const VideoConfig& config,
            void* surface);
  // Stops hardware before releasing any AImageReader if not already closed.
  ~CameraRig();
  CameraRig(const CameraRig&) = delete;
  CameraRig& operator=(const CameraRig&) = delete;

  // Starts opening. `failed` runs, through the camera's gate, if the camera does not open;
  // `opened` (optional) runs, through the same gate, once the camera has started streaming.
  void open(std::function<void()> failed, std::function<void()> opened = {});
  // Reopens only the live-frame reader on its own thread without disturbing the recording camera.
  bool reopenReader();
  // True while it opens.
  bool opening() const { return opening_; }
  // No image is heard after it returns.
  void closeReaderGate() { readerListener_ ? readerListener_->close() : void(); }
  // Nothing is heard after it returns.
  void closeGates();
  // Phase 1 of closing (serialized across cameras): stops opening and closes Camera2 hardware.
  void closeHardware();
  // Phase 2 of closing (outside the hardware close lock): deletes any AImageReader and resets handles.
  void releaseReaders();
  // Lock-free diagnostic summary of the current close phase, for timeout warnings.
  std::string closeStatus() const { return closeTrace_->format(); }
  std::shared_ptr<CameraCloseTrace> closeTrace() const { return closeTrace_; }

 private:
  void openCamera(const std::function<void()>& failed, const std::function<void()>& opened);
  void startFrameReader(const char* failLog);

  const VideoConfig cfg_;
  void* const surface_;
  std::shared_ptr<CameraCloseTrace> closeTrace_;  // outlives camera_ and reader_
  GatedCameraListener listener_;
  std::unique_ptr<GatedReaderListener> readerListener_;
  std::unique_ptr<Camera> camera_;
  std::unique_ptr<Camera> reader_;
  StopEvent cancel_;
  std::atomic<bool> cancelled_{false};  // cancel_, read without waiting
  std::atomic<bool> opening_{true};
  std::atomic<bool> readerReopening_{false};
  std::mutex readerMutex_;  // guards readerThread_ lifecycle against close()
  std::thread thread_;
  std::thread readerThread_ GUARDED_BY(readerMutex_);
};

// Default bounds on serialized close acquisition and waiting for background closes before opening.
constexpr int64_t kDefaultSerialCloseBoundNs = 10000000000LL;
constexpr int64_t kDefaultWaitClosingBoundNs = 15000000000LL;

// What is being closed on its own thread.
class ClosingCamera {
 public:
  // Starts running `closeHardware` on its own thread, then `afterUnlock` (if set) after releasing
  // the serialization lock. With `serialize`, waits up to the serial close bound for any other
  // serialized close so ML2's CV and MR cameras do not close concurrently.
  explicit ClosingCamera(std::function<void()> closeHardware, bool serialize = false,
                         std::function<void()> afterUnlock = {}, std::string label = {},
                         std::shared_ptr<CameraCloseTrace> trace = {});
  // Does not wait: what is not closed yet goes on closing.
  ~ClosingCamera();

  // Waits until it is closed or the time, on monotonicNs(), has come. True if it is closed.
  bool waitUntil(int64_t deadlineNs);

  struct State;

 private:
  std::shared_ptr<State> state_;
};

// Before a camera opens: waits for every camera still closing. `timeoutNs` defaults to the
// configured wait bound (std::nullopt); pass < 0 for no bound. False if `cancel` was set first or
// the bound elapsed.
bool waitForClosingCameras(StopEvent& cancel, std::optional<int64_t> timeoutNs = std::nullopt);

// Joins any background camera-close threads that have already finished, without waiting.
void joinClosedCameras();

// Test hook: overrides serial-close and wait-for-closing bounds (pass < 0 to restore defaults).
void setCameraCloseBoundsForTest(int64_t serialBoundNs, int64_t waitBoundNs);

}  // namespace ml2rec
