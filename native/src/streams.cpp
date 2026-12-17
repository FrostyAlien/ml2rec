#include "streams.h"

#include <sys/resource.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <rapidjson/allocators.h>
#include <rapidjson/memorystream.h>
#include <rapidjson/reader.h>

#include "clock.h"
#include "device_status.h"

namespace ml2rec {

using vrs::Record;
using vrs::RecordableTypeId;

namespace {

constexpr char kXrTime[] = "XR_TIME";
constexpr char kMonotonic[] = "MONOTONIC";

// The eye tracker keeps only its latest sample, and when that sample becomes available jitters by several
// milliseconds. Polling at the tracker's own 60 Hz reads some samples twice and misses the next.
constexpr int64_t kEyePollNs = 2000000;
constexpr int64_t kTrackerPeriodNs = 1000000000LL / 60;

// A head pose is asked for this long after its time, when it is no longer a prediction...
constexpr int64_t kHeadPoseDelayNs = 100000000;
// ...and this long at most: the runtime keeps 500 ms.
constexpr int64_t kHeadPoseMaxAgeNs = 450000000;
// Poses asked for in one wake, so that catching up does not keep the eye tracker waiting.
constexpr int kHeadPoseReads = 16;

struct CountingCrtAllocator : rapidjson::CrtAllocator {
  uint64_t* fallbacks = nullptr;
  explicit CountingCrtAllocator(uint64_t* outFallbacks = nullptr) : fallbacks(outFallbacks) {}
  void* Malloc(size_t size) {
    if (fallbacks != nullptr) ++(*fallbacks);
    return rapidjson::CrtAllocator::Malloc(size);
  }
  void* Realloc(void* originalPtr, size_t originalSize, size_t newSize) {
    if (fallbacks != nullptr) ++(*fallbacks);
    return rapidjson::CrtAllocator::Realloc(originalPtr, originalSize, newSize);
  }
};

std::string_view viewOrEmpty(const char* text) {
  return text != nullptr ? std::string_view(text) : std::string_view{};
}

bool validName(std::string_view name) {
  return !name.empty() && name.size() <= EventStream::kMaxName;
}

bool validPayload(std::string_view payload) {
  return payload.empty() ||
         (payload.size() <= EventStream::kMaxPayload && EventStream::validateJson(payload));
}

}  // namespace

// ---- Eye gaze ---------------------------------------------------------------------------------

EyeGazeStream::EyeGazeStream()
    : StreamBase(RecordableTypeId::GazeRecordableClass, "magicleap2/eye_gaze", "eye_gaze", kXrTime) {
  setTag("head_frame", "OpenXR VIEW space, right-handed, metres");
  setTag("world_frame",
         "world: the core's OpenXR reference space (see world_space), right-handed, metres");
  setTag("timestamp_meaning", "eye tracker sample time (gaze pose time), CLOCK_MONOTONIC");
  setTag("units_unverified", "pupil_diameter, openness, eye_in_skull_xy");
  addLayout(Record::Type::CONFIGURATION, config_);
  addLayout(Record::Type::DATA, data_);
  setPeriodNs(kTrackerPeriodNs);
  config_.eyeWidthMax.set(layout::kNaNf);
  config_.eyeHeightMax.set(layout::kNaNf);
}

int64_t EyeGazeStream::sample(const SampleTime& now) {
  XrReader& xr = XrReader::get();
  if (newer_.follow(now.generation)) sourceOpening();  // a new OpenXR session
  if (sourceState() != SourceState::kReady && xr.eyeTrackerCreated(now.generation)) sourceReady();
  const int64_t xrTime = xr.latestGazeXrTime(now.generation, now.xrTime);
  if (xrTime != 0 && newer_(xrTime)) {
    XrEyeSample sample;
    if (xr.readEye(now.generation, now.xrTime, &sample) && now.generation == xr.generation()) {
      writeStaticData(now);
      // Without a sample time there is no sample. The second call can give an older sample than the first
      // (seen on the headset): the new one then comes with the next poll.
      if (sample.gaze.tNs != 0 && newer_(sample.gaze.xrTime)) {
        newer_.last = sample.gaze.xrTime;
        if (!beforeStart(sample.gaze.tNs)) {
          write(sample, now);
        }
      }
    }
  }
  return now.tNs + kEyePollNs;
}

void EyeGazeStream::writeStaticData(const SampleTime& now) {
  float width = 0, height = 0;
  if (staticDataWritten_ || !XrReader::get().staticData(now.generation, &width, &height)) {
    return;
  }
  staticDataWritten_ = true;
  config_.eyeWidthMax.set(width);
  config_.eyeHeightMax.set(height);
  writeConfiguration(nsToSeconds(monotonicNs()), config_);
}

const Record* EyeGazeStream::createConfigurationRecord() {
  config_.source.stage("XR_ML_eye_tracker");
  config_.nominalRateHz.set(60.0);
  return writeConfiguration(configTimeS_, config_);
}

void EyeGazeStream::write(const XrEyeSample& s, const SampleTime& now) {
  const int64_t tNs = s.gaze.tNs;
  counters_.framesIn++;
  data_.trackerTimestampNs.set(tNs);
  data_.trackerXrTimeNs.set(s.gaze.xrTime);
  data_.queryTimestampNs.set(now.tNs);
  data_.queryXrTimeNs.set(now.xrTime);
  data_.writeTimestampNs.set(monotonicNs());
  data_.gazeValid.set(s.gaze.valid);
  data_.gazeConfidence.set(s.gaze.confidence);
  data_.gazeOriginInHeadM.set(p3(s.gaze.position));
  data_.gazeDirectionInHead.set(p3(forward(s.gaze.orientation)));
  data_.gazeQxyzwInHead.set(q4(s.gaze.orientation));
  const XrPoseSample* eyes[2] = {&s.left, &s.right};
  layout::EyeSide* sides[2] = {&data_.left, &data_.right};
  for (int i = 0; i < 2; ++i) {
    layout::EyeSide& e = *sides[i];
    e.poseValid.set(eyes[i]->valid);
    e.confidence.set(eyes[i]->confidence);
    e.poseTimestampNs.set(eyes[i]->tNs);
    e.originInHeadM.set(p3(eyes[i]->position));
    e.directionInHead.set(p3(forward(eyes[i]->orientation)));
    e.qxyzwInHead.set(q4(eyes[i]->orientation));
    e.geometricValid.set(s.geometricValid[i]);
    e.geometricTimestampNs.set(s.geometricTNs[i]);
    e.openness.set(s.openness[i]);
    e.eyeInSkullXy.set(vrs::Point2Df(s.eyeInSkull[i][0], s.eyeInSkull[i][1]));
    e.pupilValid.set(s.pupilValid[i]);
    e.pupilTimestampNs.set(s.pupilTNs[i]);
    e.pupilDiameter.set(s.pupilDiameter[i]);
  }
  data_.fixationValid.set(s.fixation.valid);
  data_.fixationConfidence.set(s.fixation.confidence);
  data_.fixationPointInHeadM.set(p3(s.fixation.position));
  data_.gazeInWorldValid.set(s.worldValid);
  data_.gazeOriginInWorldM.set(p3(s.worldOrigin));
  data_.gazeDirectionInWorld.set(p3(s.worldDirection));
  data_.posesXrResult.set(s.posesResult);
  data_.geometricXrResult.set(s.geometricResult);
  data_.pupilXrResult.set(s.pupilResult);
  writeData(tNs, data_);

  ml2rec_gaze_sample live{};
  live.t_ns = tNs;
  const auto copy = [](const Vec3f& v, float* out) { out[0] = v.x, out[1] = v.y, out[2] = v.z; };
  copy(s.gaze.position, live.origin_in_head_m);
  copy(forward(s.gaze.orientation), live.direction_in_head);
  // In `world`, as recorded: the app converts only what it draws.
  if (s.worldValid) {
    copy(s.worldOrigin, live.origin_in_world_m);
    copy(s.worldDirection, live.direction_in_world);
  }
  for (int i = 0; i < 2; ++i) {
    live.openness[i] = s.geometricValid[i] ? s.openness[i] : layout::kNaNf;
    live.pupil_diameter[i] = s.pupilValid[i] ? s.pupilDiameter[i] : layout::kNaNf;
  }
  live.flags =
      (s.gaze.valid ? ML2REC_GAZE_VALID : 0u) | (s.worldValid ? ML2REC_GAZE_IN_WORLD_VALID : 0u);
  live.confidence = s.gaze.confidence;
  ring_.add(live, s.spaceEpoch);
}

// ---- Gaze behaviour ---------------------------------------------------------------------------

GazeBehaviorStream::GazeBehaviorStream()
    : StreamBase(RecordableTypeId::GazeRecordableClass, "magicleap2/gaze_behavior",
                 "gaze_behavior", kXrTime) {
  setTag("units_unverified", "amplitude, direction, velocity");
  addLayout(Record::Type::DATA, data_);
  setPeriodNs(kTrackerPeriodNs);
}

int64_t GazeBehaviorStream::sample(const SampleTime& now) {
  XrReader& xr = XrReader::get();
  XrGazeBehaviorSample sample;
  if (newer_.follow(now.generation)) sourceOpening();  // a new OpenXR session
  if (xr.readGazeBehavior(now.generation, &sample, newer_.last) && now.generation == xr.generation()) {
    sourceReady();  // the tracker exists
    write(sample);
  }
  return now.tNs + kEyePollNs;
}

void GazeBehaviorStream::write(const XrGazeBehaviorSample& s) {
  // The runtime repeats the last behaviour until a new one arrives; keep one record per sample.
  if (s.tNs == 0 || !newer_(s.xrTime) || beforeStart(s.tNs)) {
    return;
  }
  newer_.last = s.xrTime;
  counters_.framesIn++;
  data_.captureTimestampNs.set(s.tNs);
  data_.xrTimeNs.set(s.xrTime);
  data_.valid.set(s.valid);
  data_.behaviorType.set(static_cast<uint8_t>(s.type));
  data_.onsetTimestampNs.set(s.onsetTNs);
  data_.durationS.set(static_cast<double>(s.durationNs) * 1e-9);
  data_.metaValid.set(s.metaValid);
  data_.amplitude.set(s.amplitude);
  data_.direction.set(s.direction);
  data_.velocity.set(s.velocity);
  data_.xrResult.set(s.result);
  writeData(s.tNs, data_);
}

// ---- Head pose --------------------------------------------------------------------------------

HeadPoseStream::HeadPoseStream(double rateHz)
    : StreamBase(RecordableTypeId::PoseRecordableClass, "magicleap2/head", "head_pose", kXrTime),
      rateHz_(rateHz) {
  setTag(
      "pose",
      "T_world_head: OpenXR VIEW space located in world (see world_space), right-handed, metres");
  setTag("timestamp_meaning", "the time the pose was located at, which had passed by then");
  setPeriodNs(static_cast<int64_t>(1e9 / rateHz_));
  addLayout(Record::Type::CONFIGURATION, config_);
  addLayout(Record::Type::DATA, data_);
}

const Record* HeadPoseStream::createConfigurationRecord() {
  config_.nominalRateHz.set(rateHz_);
  config_.queryDelayS.set(static_cast<double>(kHeadPoseDelayNs) * 1e-9);
  return writeConfiguration(configTimeS_, config_);
}

int64_t HeadPoseStream::timeOf(int64_t index) const {
  return firstTNs_ + std::llround(static_cast<double>(index) * 1e9 / rateHz_);
}

int HeadPoseStream::start() {
  startGrid({monotonicNs(), 0, XrReader::get().generation()});
  return StreamBase::start();
}

void HeadPoseStream::startGrid(const SampleTime& now) {
  generation_ = now.generation;
  firstTNs_ = now.tNs;
  next_ = 0;
}

// The sampler has ended. The last poses are asked for now, younger than the others: later, after a
// camera has closed, they would be too old.
void HeadPoseStream::stopSource() {
  const SampleTime now = SampleTime::now();
  if (now.xrTime > 0 && now.generation == generation_) {
    while (readUntil(now, now.tNs)) {
    }
  }
}

int64_t HeadPoseStream::sample(const SampleTime& now) {
  if (now.generation != generation_) {
    startGrid(now);  // the new session knows no times from before it
    sourceOpening();
  }
  return readUntil(now, now.tNs - kHeadPoseDelayNs) ? now.tNs : kWithAnyWake;
}

bool HeadPoseStream::readUntil(const SampleTime& now, int64_t lastTNs) {
  int reads = 0;
  for (; timeOf(next_) <= lastTNs; ++next_) {
    const int64_t tNs = timeOf(next_);
    const int64_t ageNs = now.tNs - tNs;
    if (ageNs > kHeadPoseMaxAgeNs) {
      counters_.framesIn++;
      counters_.framesDropped++;
      continue;
    }
    if (reads++ == kHeadPoseReads) {
      return true;
    }
    XrReader& xr = XrReader::get();
    const int64_t queryTNs = monotonicNs();
    XrHeadSample sample;
    if (!xr.readHead(now.generation, now.xrTime - ageNs, &sample) ||
        now.generation != xr.generation()) {
      startGrid(now);  // no session now
      break;
    }
    sourceReady();  // the space exists
    counters_.framesIn++;
    write(sample, tNs, queryTNs);
  }
  return false;
}

void HeadPoseStream::write(const XrHeadSample& s, int64_t tNs, int64_t queryTNs) {
  data_.captureTimestampNs.set(tNs);
  data_.xrTimeNs.set(s.xrTime);
  data_.queryTimestampNs.set(queryTNs);
  data_.locationFlags.set(s.locationFlags);
  data_.velocityFlags.set(s.velocityFlags);
  data_.tWorldHeadTxyz.set(p3(s.position));
  data_.tWorldHeadQxyzw.set(q4(s.orientation));
  data_.linearVelocityInWorld.set(p3(s.linearVelocity));
  data_.angularVelocityInWorld.set(p3(s.angularVelocity));
  data_.xrResult.set(s.result);
  writeData(tNs, data_);
}

// ---- Rendered pose ----------------------------------------------------------------------------

RenderedPoseStream::RenderedPoseStream()
    : StreamBase(RecordableTypeId::PoseRecordableClass, "magicleap2/rendered", "rendered_pose", kXrTime) {
  setTag("pose",
         "the views submitted to xrEndFrame, in world (see world_space) if in_world, right-handed, "
         "metres");
  setTag("timestamp_meaning", "the display time they were rendered for");
  addLayout(Record::Type::DATA, data_);
}

int RenderedPoseStream::start() {
  XrReader::get().captureRendered(true);
  return StreamBase::start();
}

void RenderedPoseStream::stopSource() { XrReader::get().captureRendered(false); }

int64_t RenderedPoseStream::sample(const SampleTime& now) {
  if (now.generation != generation_) {
    generation_ = now.generation;
    sourceOpening();  // a new OpenXR session
  }
  drain();
  return kWithAnyWake;
}

void RenderedPoseStream::drain() {
  XrReader& xr = XrReader::get();
  const uint64_t lost = xr.takeRenderedDrops();
  counters_.framesIn += lost;
  counters_.framesDropped += lost;
  XrRenderedSample s;
  XrAppLink link;
  bool linked = false;
  while (xr.nextRendered(&s)) {
    if (s.generation != xr.generation() || s.displayXrTime <= lastXrTime_) {
      continue;
    }
    // The last xrEndFrame can outlive the last sampler refresh of the display clock.
    const int64_t tNs = xr.xrTimeToMonotonicNs(s.displayXrTime);
    if (s.generation != xr.generation()) continue;
    if (tNs == 0) {
      ++counters_.framesIn;
      ++counters_.framesDropped;
      continue;
    }
    if (beforeStart(tNs)) continue;
    lastXrTime_ = s.displayXrTime;
    sourceReady();  // the hook is in place and a frame came
    counters_.framesIn++;
    if (s.inAppSpace && (!linked || link.version != s.appLinkVersion)) {
      linked = xr.appInWorld(&link);  // a runtime call only after a change
    }
    // Compare in native XrTime when available to avoid conversion jitter at changeXrTime.
    const bool linkValidAtDisplay =
        link.validFromXrTime > 0 ? (s.displayXrTime >= link.validFromXrTime)
                                 : (link.validFromTNs <= 0 || tNs >= link.validFromTNs);
    const bool inWorld =
        s.inAppSpace && linked && link.version == s.appLinkVersion && linkValidAtDisplay;
    for (uint32_t v = 0; inWorld && v < 2; ++v) {
      const Pose view = compose(link.worldFromApp, {s.views[v].position, s.views[v].orientation});
      s.views[v].position = view.position;
      s.views[v].orientation = view.orientation;
    }
    data_.captureTimestampNs.set(tNs);
    data_.xrTimeNs.set(s.displayXrTime);
    data_.submitTimestampNs.set(s.submitTNs);
    data_.inWorld.set(inWorld);
    data_.viewCount.set(s.viewCount);
    data_.tWorldLeftTxyz.set(p3(s.views[0].position));
    data_.tWorldLeftQxyzw.set(q4(s.views[0].orientation));
    data_.leftFovRad.set(s.views[0].fov, 4);
    data_.tWorldRightTxyz.set(p3(s.views[1].position));
    data_.tWorldRightQxyzw.set(q4(s.views[1].orientation));
    data_.rightFovRad.set(s.views[1].fov, 4);
    writeData(tNs, data_);
  }
}

// ---- World -----------------------------------------------------------------------------------

namespace {

// How soon a change of `world` is written: the change records keep their own times.
constexpr int64_t kWorldPollNs = 50000000;

const char* typeName(WorldType type) {
  switch (type) {
    case WorldType::kUnbounded:
      return "UNBOUNDED";
    case WorldType::kLocal:
      return "LOCAL";
    case WorldType::kNone:
      break;
  }
  return "";
}

}  // namespace

WorldSpaceStream::WorldSpaceStream()
    : StreamBase(RecordableTypeId::EventRecordableClass, "ml2rec/world_space", "world_space",
                 kMonotonic) {
  setTag("world_frame",
         "an OpenXR reference space of the core's own: UNBOUNDED if offered, else LOCAL");
  setTag("timestamp_meaning", "when the core saw it: a change, when the app polled it");
  addLayout(Record::Type::DATA, data_);
}

int WorldSpaceStream::start() {
  StreamBase::start();
  XrReader::get().captureWorldChanges();
  generation_ = 0;
  type_ = WorldType::kNone;
  worldTNs_ = 0;
  linkVersion_ = 0;
  linkWritten_ = false;
  update(monotonicNs());
  return ML2REC_OK;
}

int64_t WorldSpaceStream::sample(const SampleTime& now) {
  update(now.tNs);
  return now.tNs + kWorldPollNs;
}

void WorldSpaceStream::update(int64_t nowNs) {
  XrReader& xr = XrReader::get();
  const XrWorld world = xr.world();
  if (world.generation != generation_) sourceOpening();  // a new OpenXR session
  if (world.type != WorldType::kNone) sourceReady();  // the space exists
  if (world.type != WorldType::kNone && (world.generation != generation_ || world.type != type_)) {
    worldTNs_ = nowNs;
    write(layout::WorldRecordKind::kWorld, world.type, nowNs);
  }
  generation_ = world.generation;
  type_ = world.type;
  const uint64_t lost = xr.takeWorldChangeDrops();
  counters_.framesIn += lost;
  counters_.framesDropped += lost;
  XrWorldChange change;
  while (xr.nextWorldChange(&change)) {
    if (beforeStart(change.tNs)) {
      continue;
    }
    data_.changeXrTimeNs.set(change.changeXrTime);
    const int64_t changeMonoNs = xr.xrTimeToMonotonicNs(change.changeXrTime);
    data_.changeTimestampNs.set(
        changeMonoNs != 0 ? changeMonoNs : xr.cachedMonotonicNs(change.changeXrTime));
    data_.tNewOldTxyz.set(p3(change.newFromOld.position));
    data_.tNewOldQxyzw.set(q4(change.newFromOld.orientation));
    write(layout::WorldRecordKind::kChange, change.type, change.tNs);
  }
  XrAppLink link;
  if (xr.appInWorld(&link)) {
    if (link.version != linkVersion_ || !linkWritten_) {
      linkVersion_ = link.version;
      linkWritten_ = true;
      data_.tWorldAppTxyz.set(p3(link.worldFromApp.position));
      data_.tWorldAppQxyzw.set(q4(link.worldFromApp.orientation));
      // Found before the start or before `world` was recorded, it holds from then.
      write(layout::WorldRecordKind::kAppSpace, type_, std::max({link.tNs, configTNs_, worldTNs_}));
    }
  } else if (linkWritten_ && xr.appLinkVersion() != linkVersion_) {
    // The app's space changed, or `world`, and the new link is not known yet: the old one ends.
    linkVersion_ = xr.appLinkVersion();
    linkWritten_ = false;
    const Pose unknown = Pose::unknown();
    data_.tWorldAppTxyz.set(p3(unknown.position));
    data_.tWorldAppQxyzw.set(q4(unknown.orientation));
    write(layout::WorldRecordKind::kAppSpace, type_, nowNs);
  }
}

// Fills what the kind leaves out, writes, and empties the fields of the others.
void WorldSpaceStream::write(layout::WorldRecordKind kind, WorldType type, int64_t tNs) {
  const Pose unknown = Pose::unknown();
  if (kind != layout::WorldRecordKind::kChange) {
    data_.changeXrTimeNs.set(0);
    data_.changeTimestampNs.set(0);
    data_.tNewOldTxyz.set(p3(unknown.position));
    data_.tNewOldQxyzw.set(q4(unknown.orientation));
  }
  if (kind != layout::WorldRecordKind::kAppSpace) {
    data_.tWorldAppTxyz.set(p3(unknown.position));
    data_.tWorldAppQxyzw.set(q4(unknown.orientation));
  }
  counters_.framesIn++;
  data_.captureTimestampNs.set(tNs);
  data_.kind.set(static_cast<uint8_t>(kind));
  data_.worldSpaceType.stage(typeName(type));
  writeData(tNs, data_);
}

// ---- Time pairs -------------------------------------------------------------------------------

TimeSyncStream::TimeSyncStream(std::string domain)
    : StreamBase(RecordableTypeId::TimeRecordableClass, "magicleap2/time", "time_" + domain, kMonotonic),
      domain_(std::move(domain)) {
  setTag("time_domain", domain_);
  addLayout(Record::Type::CONFIGURATION, config_);
  addLayout(Record::Type::DATA, data_);
}

const Record* TimeSyncStream::createConfigurationRecord() {
  config_.domain.stage(domain_);
  config_.sampleRateHz.set(1.0);
  return writeConfiguration(configTimeS_, config_);
}

void TimeSyncStream::write(int64_t mono, int64_t domainNs) {
  // Stopping writes two sets of pairs, which can be too close for the clock to tell apart.
  if (mono <= lastMonotonicNs_) {
    return;
  }
  lastMonotonicNs_ = mono;
  counters_.framesIn++;
  data_.monotonicTimestampNs.set(mono);
  data_.domainTimestampNs.set(domainNs);
  writeData(mono, data_);
}

SystemTimeStream::SystemTimeStream(std::string domain, int64_t (*read)())
    : TimeSyncStream(std::move(domain)), read_(read) {}

void SystemTimeStream::tick(When) {
  // Bracket the other clock between two MONOTONIC reads and pair it with their midpoint.
  const int64_t a = monotonicNs();
  const int64_t other = read_();
  const int64_t b = monotonicNs();
  write(a + (b - a) / 2, other);
}

void XrTimeStream::tick(When) {
  const int64_t now = monotonicNs();
  const int64_t xrNow = XrReader::get().monotonicNsToXrTime(now);
  if (xrNow > 0) {
    write(now, xrNow);
  }
}

void UnityTimeStream::onFrame(const UnityFrame& frame) {
  if (frame.tNs >= nextNs_) {
    nextNs_ = frame.tNs + 1000000000LL;
    const TimePair pair{frame.tNs,
                        static_cast<int64_t>(std::llround(frame.input.unity_realtime_s * 1e9))};
    if (!queue_.push(pair)) {
      counters_.framesIn++;
      counters_.framesDropped++;
    }
  }
}

void UnityTimeStream::drainQueued() {
  TimePair pair;
  while (queue_.pop(&pair)) {
    if (beforeStart(pair.monoNs)) {
      continue;
    }
    write(pair.monoNs, pair.domainNs);
  }
}

// ---- Unity frames -----------------------------------------------------------------------------

UnityFrameStream::UnityFrameStream()
    : StreamBase(RecordableTypeId::EventRecordableClass, "ml2rec/unity_frame", "unity_frame", kMonotonic) {
  addLayout(Record::Type::DATA, data_);
}

void UnityFrameStream::onFrame(const UnityFrame& frame) {
  counters_.framesIn.fetch_add(1, std::memory_order_relaxed);
  const QueuedFrame queued{frame.input, frame.tNs, frame.displayXrTime, frame.displayTNs,
                           frame.lastWriteFrameMs};
  if (!queue_.push(queued)) {
    counters_.framesDropped.fetch_add(1, std::memory_order_relaxed);
  }
}

void UnityFrameStream::drainQueued() {
  QueuedFrame queued;
  while (queue_.pop(&queued)) {
    if (beforeStart(queued.tNs)) {
      counters_.framesDropped.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    const ml2rec_frame_input& in = queued.input;
    data_.captureTimestampNs.set(queued.tNs);
    data_.frameCount.set(in.unity_frame_count);
    data_.unityRealtimeS.set(in.unity_realtime_s);
    data_.deltaTimeS.set(in.unity_delta_time_s);
    data_.predictedDisplayTimestampNs.set(queued.displayTNs);
    data_.predictedDisplayXrTimeNs.set(queued.displayXrTime);
    data_.cpuMainThreadMs.set(in.cpu_main_thread_ms);
    data_.cpuRenderThreadMs.set(in.cpu_render_thread_ms);
    data_.gpuFrameMs.set(in.gpu_frame_ms);
    data_.mainThreadCaptureMs.set(in.main_thread_capture_ms);
    data_.lastWriteFrameMs.set(queued.lastWriteFrameMs);
    data_.gcAllocatedBytes.set(in.gc_allocated_bytes);
    writeData(queued.tNs, data_);
  }
}

// ---- Calibration and fit ----------------------------------------------------------------------

CalibrationStream::CalibrationStream()
    : StreamBase(RecordableTypeId::EventRecordableClass, "magicleap2/calibration", "calibration", kMonotonic) {
  setTag("timestamp_meaning", "when the app polled the change; the first record: when the recording started");
  addLayout(Record::Type::DATA, data_);
}

int CalibrationStream::start() {
  StreamBase::start();
  // Capture the initial fit at session start (before slow cameras open), and emit it on the first
  // tick after createFileAsync() so the VRS configuration record always precedes the data record.
  initial_ = XrReader::get().captureUserState();
  if (configTNs_ > 0) initial_.tNs = configTNs_;
  hasInitial_ = true;
  sourceReady();  // its first state was read
  return ML2REC_OK;
}

void CalibrationStream::tick(When) {
  if (hasInitial_) {
    hasInitial_ = false;
    write(initial_);
  }
  XrReader& xr = XrReader::get();
  const uint64_t lost = xr.takeUserStateDrops();
  counters_.framesIn += lost;
  counters_.framesDropped += lost;
  XrUserState state;
  while (xr.nextUserState(&state)) {
    write(state);
  }
}

void CalibrationStream::write(const XrUserState& state) {
  counters_.framesIn++;
  data_.captureTimestampNs.set(state.tNs);
  data_.headsetFit.set(state.headsetFit);
  data_.eyeCalibration.set(state.eyeCalibration);
  writeData(state.tNs, data_);
}

// ---- Device status ----------------------------------------------------------------------------

DeviceStatusStream::DeviceStatusStream()
    : StreamBase(RecordableTypeId::EventRecordableClass, "magicleap2/device_status", "device_status", kMonotonic) {
  addLayout(Record::Type::DATA, data_);
}

void DeviceStatusStream::join(StreamHost& host) {
  host.ticked.push_back(this);
  host.deviceStatus = this;
  path_ = host.path;
  onStatus_ = host.onDeviceStatus;
}

bool DeviceStatusStream::latest(ml2rec_device_status* out) const {
  const std::lock_guard<std::mutex> lock(latestMutex_);
  if (!read_) {
    return false;
  }
  *out = latest_;
  return true;
}

void DeviceStatusStream::tick(When when) {
  if (when == When::kEnd || ticks_++ % kInterval != 0) {
    return;
  }
  const DeviceStatus s = readDeviceStatus();
  const int64_t freeBytes = freeStorageBytes(path_.c_str());
  if (freeBytes >= 0) sourceReady();
  const int64_t tNs = monotonicNs();  // after the source turned ready: this sample counts
  counters_.framesIn++;
  data_.captureTimestampNs.set(tNs);
  data_.batteryPercent.set(s.batteryPercent);
  data_.batteryTemperatureDegC.set(s.batteryTemperatureDegC);
  data_.batteryVoltageV.set(s.batteryVoltageV);
  data_.batteryCurrentA.set(s.batteryCurrentA);
  data_.plugged.set(s.plugged);
  data_.thermalStatus.set(s.thermalStatus);
  data_.dimmerLevel.set(s.dimmerLevel);
  data_.freeStorageBytes.set(freeBytes);
  writeData(tNs, data_);
  {
    const std::lock_guard<std::mutex> lock(latestMutex_);
    latest_.t_ns = tNs;
    latest_.free_storage_bytes = freeBytes;
    latest_.battery_percent = s.batteryPercent;
    latest_.battery_temperature_deg_c = s.batteryTemperatureDegC;
    latest_.plugged = s.plugged;
    latest_.thermal_status = s.thermalStatus;
    read_ = true;
  }
  if (onStatus_) {
    onStatus_(s.thermalStatus, freeBytes);
  }
}

// ---- Events -----------------------------------------------------------------------------------

static_assert(EventStream::kMaxOffsetNs == WriterBacklog::kMaxEventOffsetNs,
              "EventStream::kMaxOffsetNs must match WriterBacklog::kMaxEventOffsetNs");

EventStream::EventStream()
    : StreamBase(RecordableTypeId::EventRecordableClass, "ml2rec/events", "events", kMonotonic) {
  setTag("timestamp_meaning", "the event's own time, as the app gave it, or when it was written");
  addLayout(Record::Type::DATA, data_);
  data_.name.stagedValue().reserve(kMaxName);
  data_.payloadJson.stagedValue().reserve(kMaxPayload);
  open_.reserve(64);
}

bool EventStream::validateJson(std::string_view text, uint64_t* outHeapFallbacks) {
  if (outHeapFallbacks != nullptr) *outHeapFallbacks = 0;
  // Stack-backed MemoryPoolAllocator avoids per-event heap allocation for typical payloads while
  // still allowing RapidJSON's iterative parser to fall back to heap for deeply nested JSON.
  alignas(8) char stackBuf[1024];
  CountingCrtAllocator base(outHeapFallbacks);
  rapidjson::MemoryPoolAllocator<CountingCrtAllocator> alloc(stackBuf, sizeof(stackBuf), 1024,
                                                             &base);
  rapidjson::GenericReader<rapidjson::UTF8<>, rapidjson::UTF8<>,
                           rapidjson::MemoryPoolAllocator<CountingCrtAllocator>>
      reader(&alloc, 512);
  rapidjson::MemoryStream stream(text.data(), text.size());
  rapidjson::BaseReaderHandler<> ignore;
  constexpr unsigned kFlags =
      rapidjson::kParseIterativeFlag | rapidjson::kParseValidateEncodingFlag;
  return !reader.Parse<kFlags>(stream, ignore).IsError() && stream.Tell() == text.size();
}

int EventStream::writeEvent(layout::EventKind kind, std::string_view name, std::string_view payload,
                            int64_t tNs) {
  if (!validName(name) || !validPayload(payload)) {
    return ML2REC_ERR_INVALID_ARG;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  return writeLocked(kind, 0, name, payload, tNs);
}

int EventStream::mark(const char* name, const char* payload, int64_t tNs) {
  return writeEvent(layout::EventKind::kMark, viewOrEmpty(name), viewOrEmpty(payload), tNs);
}

int EventStream::beginSpan(const char* name, const char* payload, int64_t tNs, int64_t* outId) {
  const std::string_view nameView = viewOrEmpty(name);
  const std::string_view payloadView = viewOrEmpty(payload);
  if (!validName(nameView) || !validPayload(payloadView)) {
    return ML2REC_ERR_INVALID_ARG;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  // Acquire or grow the span slot before writing kSpanBegin so bad_alloc cannot leave a
  // written record with an unadvanced nextId_.
  OpenSpan* slot = nullptr;
  if (openCount_ < kMaxOpenSpans) {
    if (openCount_ < open_.size()) {
      for (OpenSpan& candidate : open_) {
        if (!candidate.active) {
          slot = &candidate;
          break;
        }
      }
    }
    if (slot == nullptr) {
      open_.emplace_back();
      slot = &open_.back();
    }
  }
  const int status = writeLocked(layout::EventKind::kSpanBegin, nextId_, nameView, payloadView, tNs);
  if (status == ML2REC_OK) {
    slot->id = nextId_;
    slot->nameLen = static_cast<uint16_t>(nameView.size());
    std::memcpy(slot->name, nameView.data(), nameView.size());
    slot->active = true;
    ++openCount_;
    *outId = nextId_++;
  }
  return status;
}

int EventStream::endSpan(int64_t id, const char* payload, int64_t tNs) {
  const std::string_view payloadView = viewOrEmpty(payload);
  if (!validPayload(payloadView)) {
    return ML2REC_ERR_INVALID_ARG;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  OpenSpan* slot = nullptr;
  for (OpenSpan& candidate : open_) {
    if (candidate.active && candidate.id == id) {
      slot = &candidate;
      break;
    }
  }
  if (slot == nullptr) {
    return ML2REC_ERR_INVALID_ARG;
  }
  const std::string_view spanName(slot->name, slot->nameLen);
  const int status = writeLocked(layout::EventKind::kSpanEnd, id, spanName, payloadView, tNs);
  if (status == ML2REC_OK) {
    slot->active = false;
    --openCount_;
  }
  return status;
}

int EventStream::state(const char* name, const char* payload) {
  return writeEvent(layout::EventKind::kState, viewOrEmpty(name), viewOrEmpty(payload), 0);
}

int EventStream::recorder(std::string_view name, std::string_view payload) {
  return writeEvent(layout::EventKind::kRecorder, name, payload, 0);
}

int EventStream::writeLocked(layout::EventKind kind, int64_t spanId, std::string_view name,
                             std::string_view payload, int64_t tNs) {
  const int64_t now = monotonicNs();
  if (tNs == 0) tNs = now;
  if (tNs < now - kMaxOffsetNs || tNs > now + kMaxOffsetNs || beforeStart(tNs)) {
    return ML2REC_ERR_INVALID_ARG;
  }
  counters_.framesIn.fetch_add(1, std::memory_order_relaxed);
  data_.captureTimestampNs.set(tNs);
  data_.writeTimestampNs.set(now);
  data_.kind.set(static_cast<uint8_t>(kind));
  data_.spanId.set(spanId);
  data_.name.stagedValue().assign(name.data(), name.size());
  data_.payloadJson.stagedValue().assign(payload.data(), payload.size());
  const vrs::DataSource source(data_);
  if ((kind == layout::EventKind::kSpanBegin && openCount_ >= kMaxOpenSpans) ||
      !backlog_->takeEventBytes(WriterBacklog::heldRecordBytes(source.getDataSize()),
                                kind == layout::EventKind::kRecorder)) {
    counters_.framesDropped++;
    return ML2REC_ERR_FULL;
  }
  writeDataSource(tNs, 1, layout::Event::kVersion, source);
  return ML2REC_OK;
}

// ---- Stats ------------------------------------------------------------------------------------

StatsStream::StatsStream()
    : StreamBase(RecordableTypeId::EventRecordableClass, "ml2rec/stats", "stats", kMonotonic) {
  addLayout(Record::Type::CONFIGURATION, config_);
  addLayout(Record::Type::DATA, data_);
}

void StatsStream::join(StreamHost& host) {
  host.ticked.push_back(this);
  host.stats = this;
  streams_ = &host.streams;
  writerQueueBytes_ = host.writerQueueBytes;
  const size_t n = streams_->size();
  data_.framesIn.stagedValues().reserve(n);
  data_.framesWritten.stagedValues().reserve(n);
  data_.framesDropped.stagedValues().reserve(n);
  data_.bytesWritten.stagedValues().reserve(n);
  data_.framesWithoutPoses.stagedValues().reserve(n);
  data_.framesInputBusy.stagedValues().reserve(n);
}

const Record* StatsStream::createConfigurationRecord() {
  std::vector<std::string> labels;
  for (const auto& s : *streams_) labels.push_back(s->label());
  config_.streamLabels.stage(labels);
  return writeConfiguration(configTimeS_, config_);
}

void StatsStream::tick(When when) {
  if (when == When::kStart) {
    return;
  }
  if (when == When::kRegular) {
    if (backlog_->smallMayWrite()) {
      stallSnapshots_ = 0;
    } else if (stallSnapshots_ < kStallSnapshots) {
      ++stallSnapshots_;
    } else {
      ++counters_.framesIn;
      ++counters_.framesDropped;
      return;
    }
  }
  const int64_t tNs = monotonicNs();
  auto& in = data_.framesIn.stagedValues();
  auto& written = data_.framesWritten.stagedValues();
  auto& dropped = data_.framesDropped.stagedValues();
  auto& bytes = data_.bytesWritten.stagedValues();
  auto& withoutPoses = data_.framesWithoutPoses.stagedValues();
  auto& inputBusy = data_.framesInputBusy.stagedValues();
  in.clear();
  written.clear();
  dropped.clear();
  bytes.clear();
  withoutPoses.clear();
  inputBusy.clear();
  for (const auto& s : *streams_) {
    const StreamCounters& c = s->counters();
    in.push_back(c.framesIn.load());
    written.push_back(c.framesWritten.load());
    dropped.push_back(c.framesDropped.load());
    bytes.push_back(c.bytesWritten.load());
    withoutPoses.push_back(c.framesWithoutPoses.load());
    inputBusy.push_back(c.framesInputBusy.load());
  }
  // Count this stats record after snapshotting counters so the snapshot stays balanced
  // (in == written + dropped) and this stream's own final counters reconcile.
  ++counters_.framesIn;
  rusage usage{};
  getrusage(RUSAGE_SELF, &usage);
  data_.captureTimestampNs.set(tNs);
  data_.writerQueueBytes.set(writerQueueBytes_());
  data_.processUserCpuS.set(usage.ru_utime.tv_sec + usage.ru_utime.tv_usec * 1e-6);
  data_.processSystemCpuS.set(usage.ru_stime.tv_sec + usage.ru_stime.tv_usec * 1e-6);
  data_.processMaxRssKb.set(usage.ru_maxrss);
  data_.cleanStop.set(when == When::kEnd);
  data_.endReason.set(
      static_cast<uint8_t>(when == When::kEnd ? endReason_ : layout::EndReason::kNone));
  writeData(tNs, data_);
}

}  // namespace ml2rec
