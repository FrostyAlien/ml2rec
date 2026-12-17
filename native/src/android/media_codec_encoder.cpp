// An AMD hardware H.265 encoder (AMediaCodec), fed by raw frames (one copy) or by its input surface.
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <string>

#include "logging.h"
#include "nv12.h"
#include "video_platform.h"

namespace ml2rec {
namespace {

class MediaCodecEncoder : public Encoder {
 public:
  ~MediaCodecEncoder() override;

  int start(const VideoConfig& config, bool surfaceInput) override;
  std::string name() const override { return name_; }
  void* inputSurface() const override { return inputSurface_; }
  void requestSync() override;
  ptrdiff_t fillInput(const ml2rec_image_frame& frame) override;
  ptrdiff_t fillInputWithResize(const ml2rec_image_frame& frame, Nv12Resampler& resampler,
                                uint8_t* downscaleDst) override;
  int queueInput(ptrdiff_t buffer, int64_t ptsUs) override;
  void endInput() override;
  EncoderOutput dequeue(int64_t timeoutUs) override;
  void release(const EncoderOutput& output) override;

 private:
  ptrdiff_t dequeueInput(const ml2rec_image_frame& frame, uint8_t*& buf);
  size_t inputSize() const { return static_cast<size_t>(inputStride_) * inputSliceHeight_ * 3 / 2; }

  std::string name_;
  AMediaCodec* codec_ = nullptr;
  ANativeWindow* inputSurface_ = nullptr;
  bool started_ = false;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  int32_t inputStride_ = 0;
  int32_t inputSliceHeight_ = 0;
};

constexpr int32_t kColorFormatYuv420SemiPlanar = 21;  // NV12
constexpr int32_t kColorFormatSurface = 0x7F000789;
constexpr uint32_t kBufferFlagKeyFrame = 1;
constexpr int32_t kBitrateModeVbr = 1;

}  // namespace

void holdSurface(void* surface) { ANativeWindow_acquire(static_cast<ANativeWindow*>(surface)); }
void releaseSurface(void* surface) { ANativeWindow_release(static_cast<ANativeWindow*>(surface)); }

std::unique_ptr<Encoder> createEncoder() { return std::make_unique<MediaCodecEncoder>(); }

MediaCodecEncoder::~MediaCodecEncoder() {
  if (codec_ != nullptr) {
    if (started_) {
      AMediaCodec_stop(codec_);
    }
    AMediaCodec_delete(codec_);
  }
  if (inputSurface_ != nullptr) {
    ANativeWindow_release(inputSurface_);
  }
}

int MediaCodecEncoder::start(const VideoConfig& config, bool surfaceInput) {
  const char* mime = "video/hevc";
  codec_ = AMediaCodec_createEncoderByType(mime);
  if (codec_ == nullptr) {
    LOGW("no encoder for %s", mime);
    return ML2REC_ERR_DEVICE;
  }
  char* name = nullptr;
  if (AMediaCodec_getName(codec_, &name) == AMEDIA_OK && name != nullptr) {
    name_ = name;
    AMediaCodec_releaseName(codec_, name);
  }
  // Confirm hardware codec before configuring or starting (native/AGENTS.md).
  if (!isHardwareCodecName(name_)) {
    LOGW("refusing unconfirmed or software encoder: %s",
         name_.empty() ? "(unnamed)" : name_.c_str());
    return ML2REC_ERR_UNSUPPORTED;
  }
  AMediaFormat* format = AMediaFormat_new();
  AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, static_cast<int32_t>(config.width));
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, static_cast<int32_t>(config.height));
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT,
                        surfaceInput ? kColorFormatSurface : kColorFormatYuv420SemiPlanar);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_BIT_RATE, static_cast<int32_t>(config.bitrateBps));
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_BITRATE_MODE, kBitrateModeVbr);
  AMediaFormat_setFloat(format, AMEDIAFORMAT_KEY_FRAME_RATE, config.fps);
  const float keyIntervalS =
      config.keyframeIntervalFrames > 0 ? config.keyframeIntervalFrames / config.fps : 1.0f;
  AMediaFormat_setFloat(format, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, keyIntervalS);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_PRIORITY, 0);  // real time
  // B-frames would make output order differ from capture order.
  AMediaFormat_setInt32(format, "max-bframes", 0);
  // So every keyframe decodes on its own; the stream prepends them itself if this is ignored.
  AMediaFormat_setInt32(format, "prepend-sps-pps-to-idr-frames", 1);
  media_status_t st =
      AMediaCodec_configure(codec_, format, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
  AMediaFormat_delete(format);
  if (st != AMEDIA_OK) {
    LOGW("encoder configure failed: %d", st);
    return ML2REC_ERR_DEVICE;
  }
  if (surfaceInput && AMediaCodec_createInputSurface(codec_, &inputSurface_) != AMEDIA_OK) {
    LOGW("encoder input surface failed");
    return ML2REC_ERR_DEVICE;
  }
  if (AMediaCodec_start(codec_) != AMEDIA_OK) {
    LOGW("encoder start failed");
    return ML2REC_ERR_DEVICE;
  }
  started_ = true;
  width_ = config.width;
  height_ = config.height;
  if (!surfaceInput) {
    AMediaFormat* in = AMediaCodec_getInputFormat(codec_);
    if (in != nullptr) {
      AMediaFormat_getInt32(in, AMEDIAFORMAT_KEY_STRIDE, &inputStride_);
      AMediaFormat_getInt32(in, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &inputSliceHeight_);
      AMediaFormat_delete(in);
    }
    if (inputStride_ < static_cast<int32_t>(config.width)) inputStride_ = config.width;
    if (inputSliceHeight_ < static_cast<int32_t>(config.height)) inputSliceHeight_ = config.height;
  }
  return ML2REC_OK;
}

void MediaCodecEncoder::requestSync() {
  AMediaFormat* p = AMediaFormat_new();
  AMediaFormat_setInt32(p, "request-sync", 0);
  const media_status_t st = AMediaCodec_setParameters(codec_, p);
  if (st != AMEDIA_OK) {
    LOGW("%s request-sync failed: %d", name_.c_str(), static_cast<int>(st));
  }
  AMediaFormat_delete(p);
}

ptrdiff_t MediaCodecEncoder::fillInput(const ml2rec_image_frame& f) {
  uint8_t* buf = nullptr;
  const ptrdiff_t idx = dequeueInput(f, buf);
  if (idx >= 0) copyToNv12(f, buf, inputStride_, inputSliceHeight_);
  return idx;
}

ptrdiff_t MediaCodecEncoder::fillInputWithResize(const ml2rec_image_frame& f,
                                                 Nv12Resampler& resampler, uint8_t* downscaleDst) {
  if (!downscaleDst || !resampler.valid() || resampler.srcWidth() != width_ ||
      resampler.srcHeight() != height_)
    return ML2REC_ERR_INVALID_ARG;
  uint8_t* buf = nullptr;
  const ptrdiff_t idx = dequeueInput(f, buf);
  if (idx >= 0)
    resampler.copyToNv12AndResize(f, buf, inputStride_, inputSliceHeight_, downscaleDst);
  return idx;
}

ptrdiff_t MediaCodecEncoder::dequeueInput(const ml2rec_image_frame& f, uint8_t*& buf) {
  if (f.width != width_ || f.height != height_ || !validNv12Input(f)) {
    return ML2REC_ERR_INVALID_ARG;
  }
  const ssize_t idx = AMediaCodec_dequeueInputBuffer(codec_, 0);
  if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
    return ML2REC_ERR_STATE;
  }
  if (idx < 0) {
    LOGW("%s dequeueInputBuffer failed: %zd", name_.c_str(), idx);
    return ML2REC_ERR_DEVICE;
  }
  size_t capacity = 0;
  buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(idx), &capacity);
  if (buf == nullptr || capacity < inputSize()) {
    const media_status_t qst =
        AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(idx), 0, 0, 0, 0);
    if (qst != AMEDIA_OK) {
      LOGW("%s return empty input buffer failed: %d", name_.c_str(), static_cast<int>(qst));
    }
    return ML2REC_ERR_INTERNAL;
  }
  return idx;
}

int MediaCodecEncoder::queueInput(ptrdiff_t buffer, int64_t ptsUs) {
  const media_status_t st =
      AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(buffer), 0, inputSize(), ptsUs, 0);
  if (st != AMEDIA_OK) {
    LOGW("%s queueInputBuffer failed: %d", name_.c_str(), static_cast<int>(st));
    return ML2REC_ERR_DEVICE;
  }
  return ML2REC_OK;
}

void MediaCodecEncoder::endInput() {
  if (inputSurface_ != nullptr) {
    const media_status_t st = AMediaCodec_signalEndOfInputStream(codec_);
    if (st != AMEDIA_OK) {
      LOGW("%s signalEndOfInputStream failed: %d", name_.c_str(), static_cast<int>(st));
    }
    return;
  }
  for (int attempt = 0; attempt < 100; ++attempt) {
    const ssize_t idx = AMediaCodec_dequeueInputBuffer(codec_, 10000);
    if (idx >= 0) {
      const media_status_t st = AMediaCodec_queueInputBuffer(
          codec_, static_cast<size_t>(idx), 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
      if (st != AMEDIA_OK) {
        LOGW("%s queue EOS input buffer failed: %d", name_.c_str(), static_cast<int>(st));
      }
      return;
    }
    if (idx != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
      LOGW("%s endInput dequeueInputBuffer failed: %zd", name_.c_str(), idx);
      return;
    }
  }
  LOGW("%s endInput timed out waiting for an input buffer", name_.c_str());
}

EncoderOutput MediaCodecEncoder::dequeue(int64_t timeoutUs) {
  EncoderOutput out;
  AMediaCodecBufferInfo info{};
  const ssize_t idx = AMediaCodec_dequeueOutputBuffer(codec_, &info, timeoutUs);
  if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER || idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
    return out;
  }
  if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
    AMediaFormat* format = AMediaCodec_getOutputFormat(codec_);
    if (format != nullptr) {
      LOGI("%s output format: %s", name_.c_str(), AMediaFormat_toString(format));
      AMediaFormat_delete(format);
    }
    return out;
  }
  if (idx < 0) {
    // Errors return at once and do not go away, for example when the system took the encoder.
    LOGW("%s failed: %d", name_.c_str(), static_cast<int>(idx));
    out.kind = EncoderOutput::Kind::kFailed;
    return out;
  }
  size_t capacity = 0;
  const uint8_t* buf = AMediaCodec_getOutputBuffer(codec_, idx, &capacity);
  out.kind = info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG ? EncoderOutput::Kind::kCodecConfig
                                                               : EncoderOutput::Kind::kFrame;
  out.data = buf != nullptr ? buf + info.offset : nullptr;
  out.size = buf != nullptr && info.size > 0 ? static_cast<size_t>(info.size) : 0;
  out.ptsUs = info.presentationTimeUs;
  out.keyframe = (info.flags & kBufferFlagKeyFrame) != 0;
  out.end = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
  out.buffer = idx;
  return out;
}

void MediaCodecEncoder::release(const EncoderOutput& output) {
  AMediaCodec_releaseOutputBuffer(codec_, static_cast<size_t>(output.buffer), false);
}

}  // namespace ml2rec
