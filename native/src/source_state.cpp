#include "source_state.h"

#include <cstdio>

namespace ml2rec {

const char* sourceStateName(SourceState state) {
  switch (state) {
    case SourceState::kOpening: return "opening";
    case SourceState::kReady: return "ready";
    case SourceState::kUnavailable: return "unavailable";
    case SourceState::kFailed: return "failed";
    default: return "";
  }
}

const char* sourceReasonName(uint32_t reason) {
  switch (reason) {
    case kNoReason: return "";
    case kPermissionMissing: return "permission_missing";
    case kNeeds: return "needs";
    case kOpenTimeout: return "open_timeout";
    case kSourceError: return "error";
    default: return nullptr;
  }
}

namespace {

void appendString(std::string& out, std::string_view text) {
  out += '"';
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char escaped[8];
      std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned char>(c));
      out += escaped;
    } else {
      out += c;
    }
  }
  out += '"';
}

}  // namespace

std::string sourceStateJson(std::string_view label, const SourceNote& note) {
  std::string out = "{\"stream\": ";
  appendString(out, label);
  out += ", \"state\": ";
  appendString(out, sourceStateName(note.state));
  out += ", \"reason\": ";
  const char* reason = sourceReasonName(note.reason);
  appendString(out, reason != nullptr ? reason : "");
  out += ", \"detail\": ";
  appendString(out, std::string_view(note.detail, strnlen(note.detail, sizeof(note.detail))));
  char numbers[64];
  std::snprintf(numbers, sizeof(numbers), ", \"seq\": %u, \"observed_ns\": %lld}", note.seq,
                static_cast<long long>(note.observedNs));
  out += numbers;
  return out;
}

}  // namespace ml2rec
