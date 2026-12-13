#include "config.h"

#include <rapidjson/document.h>
#include <rapidjson/error/en.h>

#include <algorithm>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ml2rec {

ConfigPart::ConfigPart(const rapidjson::Value& object, std::string path)
    : object_(object), path_(std::move(path)) {
  if (!object_.IsObject()) {
    throw std::invalid_argument(path_ + ": not an object");
  }
  std::set<std::string> keys;
  for (const auto& member : object_.GetObject()) {
    if (!keys.insert(member.name.GetString()).second) {
      fail(member.name.GetString(), "given twice");
    }
  }
}

void ConfigPart::fail(const char* key, const std::string& problem) const {
  throw std::invalid_argument(path_ + "." + key + ": " + problem);
}

bool ConfigPart::has(const char* key) const { return object_.HasMember(key); }

const rapidjson::Value& ConfigPart::get(const char* key) {
  const auto member = object_.FindMember(key);
  if (member == object_.MemberEnd()) {
    fail(key, "missing");
  }
  read_.insert(key);
  return member->value;
}

double ConfigPart::number(const char* key, double min, double max) {
  const rapidjson::Value& value = get(key);
  if (!value.IsNumber() || !(value.GetDouble() >= min && value.GetDouble() <= max)) {
    std::ostringstream problem;
    problem << "must be a number from " << min << " to " << max;
    fail(key, problem.str());
  }
  return value.GetDouble();
}

uint32_t ConfigPart::integer(const char* key, uint32_t min, uint32_t max) {
  const rapidjson::Value& value = get(key);
  if (!value.IsUint() || value.GetUint() < min || value.GetUint() > max) {
    fail(key, "must be an integer from " + std::to_string(min) + " to " + std::to_string(max));
  }
  return value.GetUint();
}

size_t ConfigPart::choice(const char* key, std::initializer_list<const char*> choices) {
  const rapidjson::Value& value = get(key);
  std::string problem = "must be one of";
  size_t index = 0;
  for (const char* choice : choices) {
    if (value.IsString() && std::string(value.GetString()) == choice) {
      return index;
    }
    problem += std::string(" ") + choice;
    ++index;
  }
  fail(key, problem);
}

void ConfigPart::finish() const {
  for (const auto& member : object_.GetObject()) {
    if (read_.count(member.name.GetString()) == 0) {
      fail(member.name.GetString(), "unknown");
    }
  }
}

ConfigDocument::ConfigDocument(const char* json) : document_(std::make_unique<rapidjson::Document>()) {
  // Iterative: a document nested too deep must not end the app.
  document_->Parse<rapidjson::kParseIterativeFlag>(json);
  if (document_->HasParseError()) {
    throw std::invalid_argument(std::string("not JSON: ") +
                                rapidjson::GetParseError_En(document_->GetParseError()) + " at byte " +
                                std::to_string(document_->GetErrorOffset()));
  }
  if (!document_->IsObject()) {
    throw std::invalid_argument("not an object");
  }
  const auto version = document_->FindMember("version");
  if (version == document_->MemberEnd() || !version->value.IsInt() || version->value.GetInt() != 1) {
    throw std::invalid_argument("version: must be 1");
  }
  const auto streams = document_->FindMember("streams");
  if (streams == document_->MemberEnd()) {
    throw std::invalid_argument("streams: missing");
  }
  ConfigPart(streams->value, "streams");  // checks it
}

ConfigDocument::~ConfigDocument() = default;

void ConfigDocument::forEachStream(
    const std::function<void(const std::string& name, ConfigPart& part)>& use) const {
  for (const auto& member : (*document_)["streams"].GetObject()) {
    ConfigPart part(member.value, std::string("streams.") + member.name.GetString());
    use(member.name.GetString(), part);
    part.finish();
  }
}

std::string ConfigDocument::mainCameraOwner() const {
  const auto member = document_->FindMember("main_camera_owner");
  if (member == document_->MemberEnd()) {
    return "library";
  }
  if (member->value.IsString()) {
    const std::string owner(member->value.GetString());
    if (owner == "library" || owner == "app") {
      return owner;
    }
  }
  throw std::invalid_argument("main_camera_owner: must be one of library, app");
}

uint32_t AppField::bytes() const {
  static constexpr uint32_t kBytes[] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 4};
  return kBytes[static_cast<size_t>(type)] * count;
}

uint32_t AppField::alignment() const { return bytes() / count; }

uint32_t AppStreamDeclaration::payloadBytes() const {
  uint32_t bytes = 0;
  for (const AppField& f : fields) bytes += f.bytes();
  return bytes;
}

namespace {

[[noreturn]] void refuse(const std::string& path, const std::string& problem) {
  throw std::invalid_argument(path + ": " + problem);
}

// The keys of an object, which must all be among `allowed`; `required` must be there.
void checkKeys(const rapidjson::Value& object, const std::string& path,
               std::initializer_list<const char*> allowed, std::initializer_list<const char*> required) {
  if (!object.IsObject()) refuse(path, "not an object");
  std::set<std::string> seen;
  for (const auto& member : object.GetObject()) {
    const std::string key = member.name.GetString();
    if (!seen.insert(key).second) refuse(path + "." + key, "given twice");
    if (std::find_if(allowed.begin(), allowed.end(), [&](const char* a) { return key == a; }) ==
        allowed.end()) {
      refuse(path + "." + key, "unknown");
    }
  }
  for (const char* key : required) {
    if (seen.count(key) == 0) refuse(path + "." + key, "missing");
  }
}

AppField readField(const rapidjson::Value& value, const std::string& path) {
  checkKeys(value, path, {"name", "type"}, {"name", "type"});
  static const std::regex kName("[a-z][a-z0-9_]{0,47}|T_[a-z][a-z0-9_]{0,45}");
  const rapidjson::Value& name = value["name"];
  if (!name.IsString() || !std::regex_match(name.GetString(), kName)) {
    refuse(path + ".name",
           "must be lowercase snake_case, a letter then up to 47 letters, digits or _, or a "
           "transform named T_a_b");
  }
  AppField field;
  field.name = name.GetString();
  if (field.name == "capture_timestamp_ns" || field.name == "record_timestamp_s") {
    refuse(path + ".name", field.name + " is the reader's own");
  }
  static const char* const kTypes[] = {"i8",  "u8",  "i16", "u16", "i32",
                                       "u32", "i64", "u64", "f32", "f64"};
  const rapidjson::Value& type = value["type"];
  const std::string text = type.IsString() ? type.GetString() : "";
  static const std::regex kArray("f32\\[([1-9][0-9]?)\\]");
  std::smatch array;
  bool known = false;
  for (size_t i = 0; i < std::size(kTypes); ++i) {
    if (text == kTypes[i]) {
      field.type = static_cast<AppType>(i);
      known = true;
    }
  }
  if (!known && std::regex_match(text, array, kArray) &&
      std::stoul(array[1]) <= AppStreamDeclaration::kMaxArray) {
    field.type = AppType::kF32Array;
    field.count = static_cast<uint32_t>(std::stoul(array[1]));
    known = true;
  }
  if (!known) refuse(path + ".type", "must be one of i8 u8 i16 u16 i32 u32 i64 u64 f32 f64 f32[N], N 1 to 64");
  return field;
}

AppStreamDeclaration readAppStream(const std::string& name, const rapidjson::Value& value,
                                   const std::string& path) {
  static const std::regex kName("app_[a-z][a-z0-9_]{0,31}");
  if (!std::regex_match(name, kName)) {
    refuse(path, "an app stream's name is app_, then a lowercase letter and up to 31 letters, digits or _");
  }
  checkKeys(value, path, {"fields", "rate_hz"}, {"fields"});
  AppStreamDeclaration d;
  d.name = name;
  if (value.HasMember("rate_hz")) {
    const rapidjson::Value& rate = value["rate_hz"];
    if (!rate.IsNumber() || !(rate.GetDouble() == 0 || (rate.GetDouble() >= 0.1 && rate.GetDouble() <= 1000))) {
      refuse(path + ".rate_hz", "must be 0 (an event stream) or a number from 0.1 to 1000");
    }
    d.rateHz = rate.GetDouble();
  }
  const rapidjson::Value& fields = value["fields"];
  if (!fields.IsArray() || fields.Empty() || fields.Size() > AppStreamDeclaration::kMaxFields) {
    refuse(path + ".fields", "must be an array of 1 to 64 fields");
  }
  // Every column a reader or a CSV gives the stream, an array's flattened as name_0, name_1, ...
  std::set<std::string> columns{"capture_timestamp_ns", "record_timestamp_s"};
  for (rapidjson::SizeType i = 0; i < fields.Size(); ++i) {
    const std::string at = path + ".fields[" + std::to_string(i) + "]";
    AppField f = readField(fields[i], at);
    if (!d.fields.empty() && f.alignment() > d.fields.back().alignment()) {
      refuse(at, "fields come in order of falling alignment (8-byte types, then 4, 2, 1), so that a "
                 "C# struct has padding only at its end");
    }
    std::vector<std::string> names{f.name};
    if (f.type == AppType::kF32Array) {
      names.clear();
      for (uint32_t k = 0; k < f.count; ++k) names.push_back(f.name + "_" + std::to_string(k));
      names.push_back(f.name);
    }
    for (const std::string& n : names) {
      if (!columns.insert(n).second) refuse(at + ".name", "the column " + n + " is there twice");
    }
    d.fields.push_back(std::move(f));
  }
  if (d.payloadBytes() > AppStreamDeclaration::kMaxPayloadBytes) {
    refuse(path + ".fields", "the fields take " + std::to_string(d.payloadBytes()) +
                                 " bytes, more than 4096");
  }
  return d;
}

}  // namespace

std::vector<AppStreamDeclaration> ConfigDocument::appStreams() const {
  std::vector<AppStreamDeclaration> out;
  const auto member = document_->FindMember("app_streams");
  if (member == document_->MemberEnd()) return out;
  if (!member->value.IsObject()) refuse("app_streams", "not an object");
  std::set<std::string> names;
  for (const auto& s : member->value.GetObject()) {
    const std::string name = s.name.GetString();
    const std::string path = "app_streams." + name;
    if (!names.insert(name).second) refuse(path, "given twice");
    if (names.size() > AppStreamDeclaration::kMaxStreams) refuse("app_streams", "more than 16 streams");
    out.push_back(readAppStream(name, s.value, path));
  }
  return out;
}

}  // namespace ml2rec
