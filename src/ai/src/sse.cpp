#include "pi/ai/sse.hpp"

namespace pi::ai {

std::vector<SseEvent> SseParser::feed(std::string_view bytes) {
  std::vector<SseEvent> events;
  buffer_.append(bytes.data(), bytes.size());

  size_t start = 0;
  while (true) {
    size_t newline = buffer_.find('\n', start);
    if (newline == std::string::npos) {
      break;
    }
    std::string line = buffer_.substr(start, newline - start);
    start = newline + 1;
    // Accept CRLF input: strip one trailing '\r' only.
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    processLine(std::move(line), events);
  }
  buffer_.erase(0, start);
  return events;
}

std::vector<SseEvent> SseParser::end() {
  std::vector<SseEvent> events;
  if (!buffer_.empty()) {
    std::string line = buffer_;
    buffer_.clear();
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    processLine(std::move(line), events);
  }
  // Flush an unterminated event at EOF.
  if (pending()) {
    SseEvent event;
    event.event = eventName_;
    event.id = lastId_;
    for (size_t i = 0; i < dataLines_.size(); ++i) {
      if (i > 0) event.data.push_back('\n');
      event.data += dataLines_[i];
    }
    events.push_back(std::move(event));
    dataLines_.clear();
    eventName_.clear();
  }
  return events;
}

void SseParser::reset() {
  buffer_.clear();
  dataLines_.clear();
  eventName_.clear();
  lastId_.clear();
  seenCrLfOnly_ = false;
}

void SseParser::processLine(std::string line, std::vector<SseEvent>& out) {
  if (line.empty()) {
    if (!pending()) {
      return;
    }
    SseEvent event;
    event.event = eventName_;
    event.id = lastId_;
    for (size_t i = 0; i < dataLines_.size(); ++i) {
      if (i > 0) event.data.push_back('\n');
      event.data += dataLines_[i];
    }
    out.push_back(std::move(event));
    dataLines_.clear();
    eventName_.clear();
    return;
  }
  if (line[0] == ':') {
    return;  // comment
  }
  size_t colon = line.find(':');
  std::string field;
  std::string value;
  if (colon == std::string::npos) {
    field = line;
  } else {
    field = line.substr(0, colon);
    value = line.substr(colon + 1);
    if (!value.empty() && value[0] == ' ') {
      value.erase(0, 1);
    }
  }
  if (field == "event") {
    eventName_ = value;
  } else if (field == "data") {
    dataLines_.push_back(std::move(value));
  } else if (field == "id") {
    if (value.find('\0') == std::string::npos) {
      lastId_ = value;
    }
  }
  // `retry` and unknown fields are ignored.
}

}  // namespace pi::ai
