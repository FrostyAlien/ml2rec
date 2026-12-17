// A fake camera and encoder for host tests, in place of Camera2 and AMediaCodec. The camera has its
// own thread and runs on the core's clock, so a test's ManualClock drives it. Breaking a rule of the
// interfaces (a frame into an encoder whose input has ended, a camera freed while it runs) is counted as a violation.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ml2rec/ml2rec.h"
#include "xr_reader.h"

namespace ml2rec {
class CameraListener;
class FrameReaderListener;
struct FrameMeta;
}

namespace fake_video {

struct Options {
  int64_t cameraOpenNs = 0;   // how long a camera takes to open
  int64_t cameraCloseNs = 0;  // and to close
  bool cameraOpenFails = false;
  int cameraOpenFailsOnAttempt = 0;  // 1-based attempt number that fails to open; 0: none
  int64_t cameraFailsAfterNs = 0;  // the camera is taken away then; 0: never
  int failingCameras = 0;          // with cameraFailsAfterNs, only the first this many; 0: all
  bool failFanoutOnly = false;  // with cameraFailsAfterNs, ignore non-fanout cameras
  bool cameraDisconnected = false;  // report onDisconnected (evicted) rather than generic error
  bool callsAfterFailing = false;  // a camera taken away goes on calling, as Camera2's may, until closed
  bool encoderThrows = false;      // making one does
  bool dequeueThrows = false;
  bool cameraThrows = false;       // opening one does
  bool encoderNeverEnds = false;   // no end-of-stream
  bool encodersEndTogether = false;  // no end-of-stream until every encoder's input has ended
  bool encoderFails = false;       // the encoder breaks on its first frame
  bool encoderFailsAtEnd = false;  // the encoder breaks once its input has ended
  int64_t resultsStopAfterNs = 0;  // frames arrive without capture results from then on; 0: never
  int64_t poseLookupNs = 0;        // each lookup of a frame's poses takes this long, in real time
  int64_t encoderLatencyNs = 0;    // each frame takes this long to encode, in real time
  bool poseLookupThrows = false;
  bool syncRequestThrows = false;  // asking for a keyframe does, once there has been output
  bool syncRequestIgnored = false;  // asking for a keyframe does nothing, as a refused request
  bool cameraForbidsRuntimeCalls = false;  // counted in fake_xr::gForbiddenCalls; one camera only
  uint32_t frameBytes = 4096;
  std::vector<uint8_t> keyframeParameterSets;  // Annex-B data put before every keyframe's picture
  bool readerOpenFails = false;  // the main camera's frame reader
  bool readerImagesFirst = false;  // the reader gets a frame before the CV camera's result of it
  int64_t readerCloseNs = 0;       // how long the frame reader takes to close
  int64_t readerReleaseNs = 0;     // how long releaseReader() takes outside the serial close lock
  int readerFailsAfter = 0;        // the frame reader breaks after this many images; 0: never
  std::string encoderName = "fake.hevc.encoder";
  // A frame into an encoder whose input has ended is dropped, as Android's surface input drops it,
  // instead of counted as a violation: for a stop that gives up waiting while the camera streams.
  bool framesAfterEndDropped = false;
  std::function<void()> onEncoderStart;  // called synchronously in FakeEncoder::start
  std::function<void()> onEncoderEnd;  // after the image gate closes, before encoder EOS
  // Fanout / buffer-input encoder injection hooks (0-based call indices; -1 = never).
  std::vector<int> busyFillOnFrames;
  int failFillOnFrame = -1;
  int failQueueOnFrame = -1;
  int silentDropOnFrame = -1;
  int invalidFanoutFrameOn = -1;
  // Inspect full-size NV12 after a successful fill, with its source timestamp and whether it fused.
  std::function<void(int64_t, const std::vector<uint8_t>&, bool)> onFill;
  // Wrap the image callback to measure only the work done on the reader thread.
  std::function<void(ml2rec::FrameReaderListener&, const ml2rec_image_frame&)> deliverFanout;
  // When set, use separate threads. Positive delays results, negative delays images.
  std::optional<int> fanoutResultLagFrames;
  std::function<void(ml2rec::CameraListener&, int64_t, const ml2rec::FrameMeta&)> deliverResult;
  std::function<void(ml2rec::CameraListener&)> onFanoutOpening;
  // Paired (result + image) frames flushed by FakeFanoutCamera while stop() tears down hardware.
  int fanoutStopFlushFrames = 0;
};

// Installs the fakes while in scope.
class Install {
 public:
  explicit Install(const Options& options = {});
  ~Install();
};

// MLTime, which the cameras give: ahead of the monotonic clock by this much.
constexpr int64_t kMlTimeOffsetNs = 37000000000LL;
// The head in Magic Leap's world: turned from its pose in OpenXR's by this much, and moved.
constexpr float kMlworldYaw = 0.7f;
constexpr float kMlworldShiftM = 2.5f;

// What the cameras and encoders were told to do, in order, such as "rgb_cv camera closed".
std::vector<std::string> events();
int violations();
// Frames dropped with Options::framesAfterEndDropped.
int framesAfterEnd();
// How often encoders were asked for output.
int dequeues();
// Outputs taken from encoders and not released.
int heldOutputs();
// How often the poses of a frame were looked up in Magic Leap's world.
int poseLookups();
// Images the frame reader gave.
int readerImages();
// Images the fanout camera gave.
int fanoutImages();
// How often encoders received requestSync().
int syncRequests();
// How often encoders received fillInput().
int fillCalls();
// How often Session preloaded MlPerception symbols.
int mlPerceptionPreloads();

// The luma of a frame reader's image starts with its sensor timestamp, little-endian, then counts up
// from its last byte.
int64_t imageTimestamp(const uint8_t* luma);

// The camera's pose in Magic Leap's world at an MLTime.
ml2rec::Pose cameraPose(int64_t mlTime);

}  // namespace fake_video
