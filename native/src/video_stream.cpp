#include "video_stream.h"

#include <cstring>
#include <utility>

#include <vrs/Compressor.h>

#include "clock.h"
#include "live_frames.h"
#include "video_pipeline.h"

namespace ml2rec {

using vrs::Record;

namespace {

constexpr int kVps = 32;  // a video parameter set: the first of the parameter sets

// H.265 type of the first NAL unit after an Annex-B start code, or -1.
int firstNalType(const uint8_t* d, size_t n) {
  for (size_t i = 0; i + 3 < n; ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && (d[i + 2] == 1 || (d[i + 2] == 0 && d[i + 3] == 1))) {
      const size_t h = d[i + 2] == 1 ? i + 3 : i + 4;
      if (h >= n) {
        return -1;
      }
      return (d[h] >> 1) & 0x3f;
    }
  }
  return -1;
}

const char* sourceName(VideoSource source) {
  switch (source) {
    case VideoSource::kBuffer:
      return "frames_from_caller";
    case VideoSource::kCamera2:
      return "camera2_surface";
    case VideoSource::kCamera2Fanout:
      return "camera2_fanout";
    case VideoSource::kCamera2Hub:
      return "camera2_hub";
    default:
      return "encoded_by_caller";
  }
}

}  // namespace

VideoStream::VideoStream(const VideoConfig& config)
    : StreamBase(vrs::RecordableTypeId::RgbCameraRecordableClass,
                 config.kind == VideoKind::kRgbMr ? "magicleap2/rgb_mr" : "magicleap2/rgb_cv",
                 config.kind == VideoKind::kRgbMr ? "rgb_mr" : "rgb_cv",
                 isCamera2Source(config.source) ? "MLTIME" : "CALLER"),
      cfg_(config) {
  setPeriodNs(static_cast<int64_t>(1e9 / cfg_.fps));
  setCompression(vrs::CompressionPreset::None);  // already compressed
  setTag("capture_source", sourceName(cfg_.source));
  setTag("timestamp_meaning", "CLOCK_MONOTONIC; capture_time_source says what moment");
  // ML2 reports the timestamp source UNKNOWN: Camera2 promises no comparable clock.
  setTag("raw_time_clock", isCamera2Source(cfg_.source)
                               ? "Camera2 SENSOR_TIMESTAMP, source UNKNOWN"
                               : "given by the caller");
  setTag("pose_frame",
         "T_mlworld_camera from MLCVCameraGetFramePose (ML perception world); "
         "T_world_head in world (see world_space), T_mlworld_head from MLSnapshotGetTransform");
  setTag("intrinsics_order", "ML2 order: width, height, fx, fy, cx, cy, fov_deg, k1, k2, p1, p2, k3");
  addLayout(Record::Type::CONFIGURATION, config_);
  addLayout(Record::Type::DATA, data_, vrs::ContentBlock(vrs::ImageFormat::VIDEO));
}

VideoStream::~VideoStream() = default;

void VideoStream::join(StreamHost& host) { onRecorderEvent_ = host.onRecorderEvent; }

void VideoStream::noteCameraEvent(const char* name) {
  if (onRecorderEvent_) {
    onRecorderEvent_(name, "{\"stream\": \"" + label() + "\"}");
  }
}

const Record* VideoStream::createConfigurationRecord() {
  config_.deviceType.stage("MagicLeap2");
  config_.camera2Id.set(camera2Id(cfg_.kind));
  config_.nominalRateHz.set(cfg_.fps);
  config_.imageWidth.set(cfg_.width);
  config_.imageHeight.set(cfg_.height);
  // The format a decoder produces for this stream.
  config_.pixelFormat.set(static_cast<uint32_t>(vrs::PixelFormat::RGB8));
  config_.videoCodecName.stage("H.265");
  config_.encoderName.stage(encoderName_);
  config_.captureSource.stage(sourceName(cfg_.source));
  config_.bitrateBps.set(cfg_.bitrateBps);
  config_.description.stage(cfg_.kind == VideoKind::kRgbMr ? "mixed reality composite"
                                                             : "RGB camera, CV stream");
  return writeConfiguration(configTimeS_, config_);
}

int VideoStream::start() {
  StreamBase::start();
  if (hub_) {
    cfg_.source = VideoSource::kCamera2Hub;
    setTag("capture_source", sourceName(cfg_.source));
  }
  if (cfg_.liveFrameIntervalFrames > 0) {
    live_ = std::make_unique<LiveFrames>(cfg_);
  }
  if (cfg_.source == VideoSource::kBuffer || isCamera2Source(cfg_.source)) {
    pipeline_ = std::make_unique<VideoPipeline>(*this, std::move(hub_));
    const int status = pipeline_->start();
    if (status != ML2REC_OK) {
      fail();
      pipeline_.reset();
      return status;
    }
  }
  return ML2REC_OK;
}

void VideoStream::stopSource() {
  if (pipeline_) {
    pipeline_->stopInput();
  }
}

bool VideoStream::awaitSource(int64_t deadlineNs) {
  return pipeline_ ? pipeline_->endInput(deadlineNs) : true;
}

void VideoStream::drain() {
  hub_.reset();  // start may have failed before the pipeline took ownership
  if (pipeline_) {
    pipeline_->drain();  // its thread uses pipeline_
    pipeline_.reset();
  }
}

int VideoStream::submitFrame(const ml2rec_image_frame& frame) {
  if (pipeline_ && cfg_.source == VideoSource::kBuffer) {
    return pipeline_->submitFrame(frame);
  }
  return ML2REC_ERR_STATE;
}

void VideoStream::requestSync() {
  if (pipeline_) {
    pipeline_->requestSync();
  }
}

void VideoStream::restartAtKeyframe() {
  keyframeWanted_ = true;
}

bool VideoStream::reopenLostCamera() { return pipeline_ ? pipeline_->reopenLostCamera() : false; }

void VideoStream::setCodecConfig(const uint8_t* data, size_t size) {
  codecConfig_.assign(data, data + size);
}

void VideoStream::encodedFrameLost() {
  keyFrameTimeS_ = -1;
  if (syncRequested_) {
    return;  // once per loss: if that keyframe is lost too, the next regular one ends the gap
  }
  syncRequested_ = true;
  if (pipeline_) {
    pipeline_->requestSync();
  }
}

bool VideoStream::backlogHasRoom() {
  backlog_->update();
  return backlog_->videoMayWrite();
}

int VideoStream::dropEncoded(int status) {
  counters_.framesDropped++;
  encodedFrameLost();
  return status;
}

int VideoStream::writeEncoded(const uint8_t* data, size_t size, bool keyframe, int64_t ptsUs,
                              const FrameMeta& meta) {
  if (data == nullptr || size == 0 || meta.captureTNs == 0) {
    return dropEncoded(ML2REC_ERR_INVALID_ARG);
  }
  const double tS = nsToSeconds(meta.captureTNs);
  if (keyframeWanted_.load(std::memory_order_relaxed) && keyframeWanted_.exchange(false)) {
    keyFrameTimeS_ = -1;  // a resume: wait for a keyframe from here on
  }
  if (!keyframe && keyFrameTimeS_ < 0) {
    counters_.framesDropped++;
    return ML2REC_OK;
  }
  // A frame older than the last one would reorder the stream. The capture time can go back while the
  // presentation time does not, after a frame without its centre-of-exposure time.
  if (beforeStart(meta.captureTNs) || ptsUs <= lastPtsUs_ || meta.captureTNs <= lastCaptureTNs_ ||
      !backlogHasRoom()) {
    return dropEncoded(ML2REC_OK);
  }
  lastPtsUs_ = ptsUs;
  lastCaptureTNs_ = meta.captureTNs;
  if (keyframe) {
    keyFrameTimeS_ = tS;
    keyFrameIndex_ = 0;
    syncRequested_ = false;
  } else {
    ++keyFrameIndex_;
  }
  data_.captureTimestampNs.set(meta.captureTNs);
  data_.captureTimeSource.set(static_cast<uint8_t>(meta.captureTimeSource));
  data_.captureMlTimeNs.set(meta.captureMlTimeNs);
  data_.rawCaptureTimestampNs.set(meta.rawTimeNs);
  data_.arrivalTimestampNs.set(meta.arrivalTNs);
  data_.writeTimestampNs.set(monotonicNs());
  data_.frameNumber.set(meta.frameNumber);
  data_.exposureDurationS.set(meta.exposureS);
  data_.gain.set(meta.gain);
  data_.keyFrameTimestamp.set(keyFrameTimeS_);
  data_.keyFrameIndex.set(keyFrameIndex_);
  data_.encoderPtsUs.set(ptsUs);
  data_.intrinsicsValid.set(meta.intrinsicsValid);
  data_.intrinsicsImageSizePx.set(vrs::Point2Df(meta.intrinsics[0], meta.intrinsics[1]));
  data_.focalLengthPx.set(vrs::Point2Df(meta.intrinsics[2], meta.intrinsics[3]));
  data_.principalPointPx.set(vrs::Point2Df(meta.intrinsics[4], meta.intrinsics[5]));
  data_.fieldOfViewDeg.set(meta.intrinsics[6]);
  data_.distortionK1K2P1P2K3.set(&meta.intrinsics[7], 5);
  data_.poseValid.set(meta.poseValid);
  data_.tMlworldCameraTxyz.set(p3(meta.position));
  data_.tMlworldCameraQxyzw.set(q4(meta.orientation));
  data_.tWorldHeadTxyz.set(p3(meta.headInWorld.position));
  data_.tWorldHeadQxyzw.set(q4(meta.headInWorld.orientation));
  data_.tMlworldHeadTxyz.set(p3(meta.headInMlworld.position));
  data_.tMlworldHeadQxyzw.set(q4(meta.headInMlworld.orientation));
  if (meta.posesMissing) {
    ++counters_.framesWithoutPoses;
  }
  const vrs::DataSourceChunk picture(data, size);
  if (keyframe && !codecConfig_.empty() && firstNalType(data, size) != kVps) {
    writeData(meta.captureTNs, data_, vrs::DataSourceChunk(codecConfig_), picture);
  } else {
    writeData(meta.captureTNs, data_, picture);
  }
  return ML2REC_OK;
}

}  // namespace ml2rec
