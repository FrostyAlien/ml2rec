// The JSON document that configures a session.
#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <rapidjson/fwd.h>

namespace ml2rec {

// One stream's part. Every reader throws std::invalid_argument, with the path of the key, for a key that
// is missing or has a wrong value.
class ConfigPart {
 public:
  ConfigPart(const rapidjson::Value& object, std::string path);

  bool has(const char* key) const;
  double number(const char* key, double min, double max);
  uint32_t integer(const char* key, uint32_t min, uint32_t max);
  // The index of the key's value.
  size_t choice(const char* key, std::initializer_list<const char*> choices);
  // Throws for a key that nothing read.
  void finish() const;
  [[noreturn]] void fail(const char* key, const std::string& problem) const;

 private:
  const rapidjson::Value& get(const char* key);

  const rapidjson::Value& object_;
  const std::string path_;
  std::set<std::string> read_;
};

// A field of an app stream (docs/format.md, App streams).
enum class AppType : uint8_t { kI8, kU8, kI16, kU16, kI32, kU32, kI64, kU64, kF32, kF64, kF32Array };

struct AppField {
  std::string name;
  AppType type = AppType::kU8;
  uint32_t count = 1;  // the N of f32[N]; 1 for the rest
  uint32_t bytes() const;
  uint32_t alignment() const;  // that of one element
};

// A stream the app declares under "app_streams" and writes itself.
struct AppStreamDeclaration {
  static constexpr size_t kMaxStreams = 16;
  static constexpr size_t kMaxFields = 64;
  static constexpr uint32_t kMaxPayloadBytes = 4096;
  static constexpr uint32_t kMaxArray = 64;

  std::string name;
  double rateHz = 0;  // 0: an event stream
  std::vector<AppField> fields;
  uint32_t payloadBytes() const;
};

// Throws std::invalid_argument.
class ConfigDocument {
 public:
  explicit ConfigDocument(const char* json);
  ~ConfigDocument();

  // Calls `use` with each stream's part and checks that all of the part was read.
  void forEachStream(const std::function<void(const std::string& name, ConfigPart& part)>& use) const;
  // Top-level session option `main_camera_owner`: "library" (default if omitted) or "app".
  std::string mainCameraOwner() const;
  // `app_streams`, checked whole; none if it is absent.
  std::vector<AppStreamDeclaration> appStreams() const;

 private:
  std::unique_ptr<rapidjson::Document> document_;
};

}  // namespace ml2rec
