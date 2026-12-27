#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pi::ai {

struct SseEvent {
  // Empty when the stream did not provide an `event:` field.
  std::string event;
  // Data lines joined with '\n' (no trailing newline).
  std::string data;
  std::string id;
};

// Incremental Server-Sent Events decoder with strict LF framing.
//
// Records are delimited only by LF (`\n`). A single preceding CR is stripped
// to accept CRLF input. Unicode line/paragraph separators (U+2028/U+2029) are
// ordinary data bytes and never split records, matching pi's RPC/SSE framing.
class SseParser {
 public:
  SseParser() = default;

  std::vector<SseEvent> feed(std::string_view bytes);
  std::vector<SseEvent> end();
  void reset();

  // Exposed for tests: returns true if the line was an event boundary.
  bool pending() const { return !dataLines_.empty() || !eventName_.empty(); }

 private:
  void processLine(std::string line, std::vector<SseEvent>& out);

  std::string buffer_;
  std::vector<std::string> dataLines_;
  std::string eventName_;
  std::string lastId_;
  bool seenCrLfOnly_ = false;
};

}  // namespace pi::ai
