// The streams are what the registry says they are.
#include <gtest/gtest.h>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "ml2rec/ml2rec.h"
#include "source_state.h"
#include "stream_factory.h"

namespace {

using namespace ml2rec;
using rapidjson::Document;
using rapidjson::Value;

class Registry : public ::testing::Test {
 protected:
  Registry() {
    std::ifstream in(ML2REC_REGISTRY);
    std::stringstream text;
    text << in.rdbuf();
    document_.Parse(text.str().c_str());
  }
  const Value& streams() { return document_["streams"]; }
  // A stream's part with every option at its default, but one that is replaced.
  std::unique_ptr<StreamBase> make(const std::string& name, const std::string& option = "",
                                   double value = 0) {
    Value part(rapidjson::kObjectType);
    const Value& entry = streams()[name.c_str()];
    if (entry.HasMember("options")) {
      for (const auto& o : entry["options"].GetObject()) {
        Value v;
        // The largest live dimension requires a recording that can contain it.
        if ((option == "live_width" || option == "live_height") &&
            (o.name == "width" || o.name == "height")) {
          v.SetInt64(o.value["max"].GetInt64());
        } else if (option == o.name.GetString()) {
          if (std::string(o.value["type"].GetString()) == "integer") v.SetInt64(std::llround(value));
          else v.SetDouble(value);
        } else {
          v.CopyFrom(o.value["default"], document_.GetAllocator());
        }
        part.AddMember(Value(o.name, document_.GetAllocator()), v, document_.GetAllocator());
      }
    }
    const auto& classes = streamFactories();
    const auto c = std::find_if(classes.begin(), classes.end(),
                                [&](const StreamFactory& other) { return name == other.name; });
    if (c == classes.end()) return nullptr;
    ConfigPart config(part, name);
    auto stream = c->make(config);
    config.finish();
    return stream;
  }

  Document document_;
};

TEST_F(Registry, HasEveryStream) {
  ASSERT_FALSE(document_.HasParseError());
  EXPECT_EQ(streams().MemberCount(), streamFactories().size());
  for (const StreamFactory& c : streamFactories()) {
    EXPECT_TRUE(streams().HasMember(c.name)) << c.name;
  }
}

// The app's streams are named app_..., so none may be the recorder's.
TEST_F(Registry, HasNoStreamNamedAsTheAppsAre) {
  for (const auto& s : streams().GetObject()) {
    EXPECT_NE(std::string(s.name.GetString()).rfind("app_", 0), 0u) << s.name.GetString();
  }
}

TEST_F(Registry, SaysWhatTheStreamsAre) {
  for (const auto& entry : streams().GetObject()) {
    const std::string name = entry.name.GetString();
    const auto stream = make(name);  // throws if the options are not the stream's
    ASSERT_NE(stream, nullptr) << name;
    EXPECT_EQ(stream->label(), name);
    EXPECT_EQ(static_cast<int>(stream->getRecordableTypeId()), entry.value["vrs_class"].GetInt()) << name;
    EXPECT_EQ(stream->getStreamFlavor(), entry.value["flavor"].GetString()) << name;
    EXPECT_EQ(stream->getTags().at("source_clock"), entry.value["source_clock"].GetString()) << name;
    const bool sourced = !entry.value.HasMember("source_state") || entry.value["source_state"].GetBool();
    EXPECT_EQ(stream->hasSource(), sourced) << name;
    const bool event = entry.value.HasMember("kind") && std::string(entry.value["kind"].GetString()) == "event";
    EXPECT_EQ(stream->eventKind(), event) << name;
  }
}

TEST_F(Registry, HasTheLimitsOfTheOptions) {
  int checked = 0;
  for (const auto& entry : streams().GetObject()) {
    if (!entry.value.HasMember("options")) continue;
    for (const auto& o : entry.value["options"].GetObject()) {
      if (!o.value.HasMember("min")) continue;
      const std::string name = entry.name.GetString(), option = o.name.GetString();
      const double min = o.value["min"].GetDouble(), max = o.value["max"].GetDouble();
      const double step = std::string(o.value["type"].GetString()) == "integer" ? 1 : 0.01;
      EXPECT_NO_THROW(make(name, option, min)) << name << " " << option;
      EXPECT_NO_THROW(make(name, option, max)) << name << " " << option;
      EXPECT_THROW(make(name, option, min - step), std::invalid_argument) << name << " " << option;
      EXPECT_THROW(make(name, option, max + step), std::invalid_argument) << name << " " << option;
      ++checked;
    }
  }
  EXPECT_GE(checked, 11);
}

// The core refuses, in the resolvers' words, any session-option requirement or stream conflict
// declared in the registry: a config that skips the resolvers must not record a black or stolen camera.
TEST_F(Registry, CoreRefusesWhatTheResolversRefuse) {
  int checked = 0;
  const auto defaultPart = [&](const char* streamName, Document::AllocatorType& a) {
    Value part(rapidjson::kObjectType);
    if (streams()[streamName].HasMember("options")) {
      for (const auto& o : streams()[streamName]["options"].GetObject()) {
        Value v;
        v.CopyFrom(o.value["default"], a);
        part.AddMember(Value(o.name, a), v, a);
      }
    }
    return part;
  };
  const auto otherChoice = [&](const char* sessionKey, const char* required) -> std::string {
    for (const auto& c : document_["session"][sessionKey]["choices"].GetArray()) {
      if (std::string(c.GetString()) != required) return c.GetString();
    }
    return "";
  };
  const auto expectRefused = [](const Document& config, const std::string& expectedError) {
    rapidjson::StringBuffer json;
    rapidjson::Writer<rapidjson::StringBuffer> writer(json);
    config.Accept(writer);
    ml2rec_session* s = nullptr;
    ASSERT_EQ(ml2rec_session_create(&s), ML2REC_OK);
    EXPECT_EQ(ml2rec_session_configure(s, json.GetString()), ML2REC_ERR_INVALID_ARG) << json.GetString();
    EXPECT_EQ(std::string(ml2rec_last_error()), "session_configure: " + expectedError);
    ml2rec_session_destroy(s);
  };

  for (const auto& entry : streams().GetObject()) {
    const char* name = entry.name.GetString();
    if (entry.value.HasMember("needs_session")) {
      for (const auto& need : entry.value["needs_session"].GetObject()) {
        Document config(rapidjson::kObjectType);
        auto& a = config.GetAllocator();
        config.AddMember("version", 1, a);
        const std::string wrong = otherChoice(need.name.GetString(), need.value.GetString());
        ASSERT_FALSE(wrong.empty());
        config.AddMember(Value(need.name, a), Value(wrong.c_str(), a), a);
        Value streamsPart(rapidjson::kObjectType);
        streamsPart.AddMember(Value(name, a), defaultPart(name, a), a);
        config.AddMember("streams", streamsPart, a);
        expectRefused(config, std::string("streams.") + name + ": needs " + need.name.GetString() +
                                  " to be " + need.value.GetString());
        ++checked;
      }
    }
    if (!entry.value.HasMember("option_needs")) continue;
    for (const auto& needs : entry.value["option_needs"].GetObject()) {
      const Value& option = entry.value["options"][needs.name.GetString()];
      if (needs.value.HasMember("session")) {
        for (const auto& need : needs.value["session"].GetObject()) {
          Document config(rapidjson::kObjectType);
          auto& a = config.GetAllocator();
          config.AddMember("version", 1, a);
          const std::string wrong = otherChoice(need.name.GetString(), need.value.GetString());
          ASSERT_FALSE(wrong.empty());
          config.AddMember(Value(need.name, a), Value(wrong.c_str(), a), a);
          Value streamsPart(rapidjson::kObjectType);
          Value part = defaultPart(name, a);
          part[needs.name.GetString()].CopyFrom(
              option["default"] == option["max"] ? option["min"] : option["max"], a);
          streamsPart.AddMember(Value(name, a), part, a);
          config.AddMember("streams", streamsPart, a);
          expectRefused(config, std::string("streams.") + name + "." + needs.name.GetString() +
                                    ": needs " + need.name.GetString() + " to be " +
                                    need.value.GetString());
          ++checked;
        }
      }
      if (!needs.value.HasMember("not_with")) continue;
      for (const auto& other : needs.value["not_with"].GetObject()) {
        Document config(rapidjson::kObjectType);
        auto& a = config.GetAllocator();
        Value streamsPart(rapidjson::kObjectType);
        for (const char* sName : {name, other.name.GetString()}) {
          streamsPart.AddMember(Value(sName, a), defaultPart(sName, a), a);
        }
        Value& changed = streamsPart[name][needs.name.GetString()];
        changed.CopyFrom(option["default"] == option["max"] ? option["min"] : option["max"], a);
        config.AddMember("version", 1, a);
        config.AddMember("streams", streamsPart, a);
        expectRefused(config, std::string("streams.") + name + "." + needs.name.GetString() +
                                  ": not while " + other.name.GetString() +
                                  " is recorded: " + other.value.GetString());
        ++checked;
      }
    }
  }
  EXPECT_GT(checked, 0);
}

}  // namespace
