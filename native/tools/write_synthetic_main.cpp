// Writes a synthetic recording on the host: gaze, gaze behaviour and head pose from a fake
// OpenXR runtime at 60 Hz, the IMU from fake sensors, plus one or two pre-encoded video streams. The video input is a
// packet file: repeated [uint32 size][uint8 keyframe][size bytes], one encoded frame each.
//
// Time is simulated, so the file does not depend on how busy the machine is.
//
// usage: ml2rec_write_synthetic out.vrs packets.bin fps [packets_mr.bin] [--after-s S]
//            [--continues FILE] [--sleep]
//   --after-s S      start S seconds later on CLOCK_MONOTONIC
//   --continues FILE tag the file as going on from FILE after a sleep
//   --sleep          end it as a sleep of the device does: a pause, 30 s asleep, the resume, the stop
//   --app FILE       declare the app streams of FILE (registry/app_stream_cases.json) and write each of
//                    its records once, early in the recording
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <sstream>
#include <vector>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include "ml2rec/ml2rec.h"
#include "../tests/fake_openxr.h"
#include "../tests/fake_sensors.h"
#include "../tests/manual_clock.h"
#include "../tests/test_config.h"

namespace {

struct Packet {
  std::vector<uint8_t> data;
  bool key;
};

std::vector<Packet> readPackets(const char* path) {
  std::vector<Packet> out;
  std::ifstream in(path, std::ios::binary);
  while (in) {
    uint32_t size = 0;
    uint8_t key = 0;
    if (!in.read(reinterpret_cast<char*>(&size), 4) || !in.read(reinterpret_cast<char*>(&key), 1)) {
      break;
    }
    Packet p{std::vector<uint8_t>(size), key != 0};
    in.read(reinterpret_cast<char*>(p.data.data()), size);
    out.push_back(std::move(p));
  }
  return out;
}

struct AppRecord {
  std::string stream;
  std::vector<uint8_t> bytes;
};

std::string text(const rapidjson::Value& v) {
  rapidjson::StringBuffer out;
  rapidjson::Writer<rapidjson::StringBuffer> w(out);
  v.Accept(w);
  return out.GetString();
}

std::vector<uint8_t> unhex(const std::string& hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  return out;
}

int check(int status, const char* what) {
  if (status != ML2REC_OK) {
    std::fprintf(stderr, "%s failed: %d %s\n", what, status, ml2rec_last_error());
    std::exit(1);
  }
  return status;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s out.vrs packets.bin fps [packets_mr.bin] [--after-s S] "
                 "[--continues FILE] [--sleep]\n", argv[0]);
    return 2;
  }
  const std::vector<Packet> cv = readPackets(argv[2]);
  std::vector<Packet> mr;
  double afterS = 0;
  std::string continues;
  bool sleep = false;
  std::string appFile;
  for (int a = 4; a < argc; ++a) {
    if (std::strcmp(argv[a], "--after-s") == 0 && a + 1 < argc) {
      afterS = std::strtod(argv[++a], nullptr);
    } else if (std::strcmp(argv[a], "--continues") == 0 && a + 1 < argc) {
      continues = argv[++a];
    } else if (std::strcmp(argv[a], "--sleep") == 0) {
      sleep = true;
    } else if (std::strcmp(argv[a], "--app") == 0 && a + 1 < argc) {
      appFile = argv[++a];
    } else {
      mr = readPackets(argv[a]);
    }
  }
  const float fps = std::strtof(argv[3], nullptr);
  ml2rec::ManualClock clock;
  clock.advanceNs(static_cast<int64_t>(afterS * 1e9));
  PFN_xrWaitFrame waitFrame = fake_xr::install();
  fake_sensors::Options sensorOptions;
  sensorOptions.clockDriftPpm = 15;
  const fake_sensors::Install sensors(sensorOptions);

  ml2rec_session* s = nullptr;
  check(ml2rec_session_create(&s), "create");
  check(ml2rec_session_set_tag(s, "app", "ml2rec_write_synthetic"), "tag");
  check(ml2rec_session_set_tag(s, "consent", "not_required"), "tag");
  check(ml2rec_session_set_tag(s, "protocol_id", "synthetic"), "tag");
  if (!continues.empty()) check(ml2rec_session_set_tag(s, "continues_file", continues.c_str()), "tag");
  test_config::Config config;
  config
      .xr(test_config::kEyeGaze | test_config::kGazeBehavior | test_config::kHeadPose |
          test_config::kTimePairs | test_config::kRenderedPose | test_config::kCalibration |
          test_config::kWorldSpace)
      .imu()
      .stream("events")
      .stream("device_status")
      .video(test_config::kCv, "encoded", 640, 480, fps);
  if (!mr.empty()) config.video(test_config::kMr, "encoded", 640, 480, fps);
  std::vector<AppRecord> appRecords;
  if (!appFile.empty()) {
    std::ifstream in(appFile);
    std::stringstream all;
    all << in.rdbuf();
    rapidjson::Document cases;
    cases.Parse(all.str().c_str());
    for (const auto& a : cases["app_streams"].GetObject()) config.app(a.name.GetString(), text(a.value));
    for (const auto& r : cases["records"].GetObject()) {
      for (const auto& one : r.value.GetArray()) appRecords.push_back({r.name.GetString(), unhex(one["bytes"].GetString())});
    }
  }
  check(config.apply(s), "configure");
  const int32_t cvStream = 0, mrStream = mr.empty() ? -1 : 1;  // the videos come first
  fake_xr::changeFit(XR_HEADSET_FIT_STATUS_GOOD_FIT_ML);
  fake_xr::changeCalibration(XR_EYE_CALIBRATION_STATUS_FINE_ML);
  check(ml2rec_session_start(s, argv[1]), "start");
  clock.waitForSleepers(3);  // the housekeeping thread, the sampler and the sensor thread

  // 60 Hz frames; video frames at fps, stamped on the same clock.
  const int64_t t0 = ml2rec_clock_monotonic_ns();
  const double frameS = 1.0 / 60.0;
  const double durationS = cv.size() / fps;
  size_t nextVideo = 0;
  int64_t trial = 0, open = 0;
  for (int64_t i = 0; i * frameS < durationS; ++i) {
    const int64_t now = t0 + static_cast<int64_t>(i * frameS * 1e9);
    clock.advanceNs(now - ml2rec_clock_monotonic_ns());
    fake_xr::waitForFrame(waitFrame, now + 30000000);  // display 30 ms ahead
    ml2rec_frame_input in{};
    in.unity_frame_count = i;
    in.unity_realtime_s = static_cast<double>(now - t0) * 1e-9;
    in.unity_delta_time_s = static_cast<float>(frameS);
    check(ml2rec_session_write_frame(s, &in), "write frame");
    fake_xr::endFrame(now + 30000000);
    if (i % 60 == 0) check(ml2rec_session_mark(s, "second", "{\"n\": 1}", now + 30000000), "mark");
    if (i == 30) check(ml2rec_session_begin_span(s, "trial", "{\"side\": \"left\"}", 0, &trial), "span");
    if (i == 90) check(ml2rec_session_end_span(s, trial, nullptr, 0), "end of span");
    if (i == 100) check(ml2rec_session_begin_span(s, "open", nullptr, 0, &open), "open span");
    // The app's records, one every 5 frames from the 10th, before the pause; every other one at a time
    // of its own.
    if (i >= 10 && i % 5 == 0 && static_cast<size_t>((i - 10) / 5) < appRecords.size()) {
      const size_t k = static_cast<size_t>((i - 10) / 5);
      int32_t index = -1;
      for (int32_t j = 0; j < ml2rec_session_stream_count(s); ++j) {
        char name[64];
        ml2rec_session_stream_label(s, j, name, sizeof(name));
        if (appRecords[k].stream == name) index = j;
      }
      check(ml2rec_app_stream_write(s, index, k % 2 ? now - 1000000 : 0, appRecords[k].bytes.data(),
                                    static_cast<uint32_t>(appRecords[k].bytes.size())),
            "app stream write");
    }
    if (i == 110) check(ml2rec_session_note_state(s, "focus_lost", nullptr), "state");
    if (i == 130) check(ml2rec_session_note_state(s, "focus_gained", nullptr), "state");
    // A pause in which every stream goes on, as the eye tracker and the cameras did on the headset.
    if (i == 140) check(ml2rec_session_pause(s), "pause");
    if (i == 150) {
      int64_t asleep = 0;
      check(ml2rec_session_resume(s, &asleep), "resume");
    }
    // A recentre that leaves `world` where it was, so that every pose stays as it is.
    if (i == 120)
      fake_xr::changeSpace(static_cast<XrReferenceSpaceType>(fake_xr::gWorldType.load()), {});
    while (nextVideo < cv.size() && t0 + static_cast<int64_t>(nextVideo / fps * 1e9) <= now) {
      ml2rec_encoded_frame f{};
      f.capture_t_ns = t0 + static_cast<int64_t>(nextVideo / fps * 1e9);
      f.raw_capture_time_ns = f.capture_t_ns + fake_xr::gXrOffsetNs;
      f.frame_number = nextVideo;
      f.data = cv[nextVideo].data.data();
      f.size = static_cast<uint32_t>(cv[nextVideo].data.size());
      f.is_keyframe = cv[nextVideo].key;
      check(ml2rec_video_write_encoded(s, cvStream, &f), "write cv");
      if (mrStream >= 0 && nextVideo < mr.size()) {
        f.data = mr[nextVideo].data.data();
        f.size = static_cast<uint32_t>(mr[nextVideo].data.size());
        f.is_keyframe = mr[nextVideo].key;
        check(ml2rec_video_write_encoded(s, mrStream, &f), "write mr");
      }
      ++nextVideo;
    }
  }
  if (sleep) {
    check(ml2rec_session_pause(s), "pause");
    clock.advanceMs(20);
    clock.suspendNs(30000000000LL);
    int64_t asleep = 0;
    check(ml2rec_session_resume(s, &asleep), "resume");
    check(ml2rec_session_stop_after_sleep(s), "stop after sleep");
  } else {
    check(ml2rec_session_stop(s), "stop");
  }
  ml2rec_session_destroy(s);
  std::printf("wrote %s: %zu video frames\n", argv[1], nextVideo);
  return 0;
}
