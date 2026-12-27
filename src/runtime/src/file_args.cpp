#include "file_args.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace pi::runtime::detail {

namespace fs = std::filesystem;

namespace {

std::string expandHome(const std::string& value) {
  if (value == "~" || value.rfind("~/", 0) == 0 || value.rfind("~\\", 0) == 0) {
    std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    if (home.empty()) home = std::getenv("USERPROFILE") ? std::getenv("USERPROFILE") : "";
    if (!home.empty()) return home + value.substr(1);
  }
  return value;
}

std::string stripBom(std::string value) {
  if (value.size() >= 3 && static_cast<unsigned char>(value[0]) == 0xEF &&
      static_cast<unsigned char>(value[1]) == 0xBB &&
      static_cast<unsigned char>(value[2]) == 0xBF) {
    value.erase(0, 3);
  }
  return value;
}

std::string stripQuotes(const std::string& value) {
  if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                            (value.front() == '\'' && value.back() == '\''))) {
    return value.substr(1, value.size() - 2);
  }
  return value;
}

std::string base64Encode(const std::string& bytes) {
  static const char* alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  size_t i = 0;
  const unsigned char* data = reinterpret_cast<const unsigned char*>(bytes.data());
  const size_t size = bytes.size();
  while (i + 2 < size) {
    const uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                            (static_cast<uint32_t>(data[i + 1]) << 8) | data[i + 2];
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    out.push_back(alphabet[(triple >> 6) & 0x3f]);
    out.push_back(alphabet[triple & 0x3f]);
    i += 3;
  }
  if (i < size) {
    uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < size) triple |= static_cast<uint32_t>(data[i + 1]) << 8;
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    if (i + 1 < size) out.push_back(alphabet[(triple >> 6) & 0x3f]);
    else out.push_back('=');
    out.push_back('=');
  }
  return out;
}

bool startsWithBytes(const std::string& data, const std::vector<uint8_t>& prefix) {
  if (data.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (static_cast<unsigned char>(data[i]) != prefix[i]) return false;
  }
  return true;
}

bool startsWithAscii(const std::string& data, size_t offset, const char* text) {
  const size_t length = std::char_traits<char>::length(text);
  if (data.size() < offset + length) return false;
  return data.compare(offset, length, text) == 0;
}

uint32_t readUint32BE(const std::string& data, size_t offset) {
  auto byte = [&](size_t index) -> uint32_t {
    return index < data.size() ? static_cast<unsigned char>(data[index]) : 0;
  };
  return (byte(offset) << 24) | (byte(offset + 1) << 16) | (byte(offset + 2) << 8) | byte(offset + 3);
}

bool isAnimatedPng(const std::string& data) {
  size_t offset = 8;
  while (offset + 8 <= data.size()) {
    const uint32_t chunkLength = readUint32BE(data, offset);
    if (startsWithAscii(data, offset + 4, "acTL")) return true;
    if (startsWithAscii(data, offset + 4, "IDAT")) return false;
    const size_t nextOffset = offset + 8 + static_cast<size_t>(chunkLength) + 4;
    if (nextOffset <= offset || nextOffset > data.size()) return false;
    offset = nextOffset;
  }
  return false;
}

// Detect supported inline image types by sniffing file contents (matches pi mime.ts).
std::string detectImageMimeType(const std::string& data) {
  if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xFF &&
      static_cast<unsigned char>(data[1]) == 0xD8 &&
      static_cast<unsigned char>(data[2]) == 0xFF) {
    if (data.size() >= 4 && static_cast<unsigned char>(data[3]) == 0xF7) return {};
    return "image/jpeg";
  }
  const std::vector<uint8_t> pngSignature = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  if (startsWithBytes(data, pngSignature)) {
    if (data.size() >= 16 && readUint32BE(data, 8) == 13 &&
        startsWithAscii(data, 12, "IHDR") && !isAnimatedPng(data)) {
      return "image/png";
    }
    return {};
  }
  if (startsWithAscii(data, 0, "GIF87a") || startsWithAscii(data, 0, "GIF89a")) {
    return "image/gif";
  }
  if (startsWithAscii(data, 0, "RIFF") && startsWithAscii(data, 8, "WEBP")) {
    return "image/webp";
  }
  return {};
}

}  // namespace

bool processFileArguments(const std::vector<std::string>& fileArgs, const std::string& cwd,
                          ProcessedFileArgs* out, std::string* error) {
  ProcessedFileArgs processed;
  for (const std::string& rawArg : fileArgs) {
    const std::string expanded = expandHome(stripQuotes(rawArg));
    fs::path path(expanded);
    if (path.is_relative()) path = fs::path(cwd) / path;
    std::error_code ec;
    fs::path absolute = fs::absolute(path, ec);
    if (ec) absolute = path;
    absolute = absolute.lexically_normal();
    const std::string absoluteString = absolute.string();

    std::error_code existsEc;
    if (!fs::exists(absolute, existsEc) || existsEc) {
      if (error) *error = "File not found: " + absoluteString;
      return false;
    }
    std::error_code sizeEc;
    if (!fs::is_regular_file(absolute, sizeEc) || sizeEc) {
      if (error) *error = "Could not read file " + absoluteString + ": not a regular file";
      return false;
    }
    if (fs::file_size(absolute, sizeEc) == 0 && !sizeEc) continue;

    std::ifstream stream(absolute, std::ios::binary);
    if (!stream) {
      if (error) *error = "Could not read file " + absoluteString;
      return false;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    if (!stream && !stream.eof()) {
      if (error) *error = "Could not read file " + absoluteString;
      return false;
    }
    const std::string data = buffer.str();
    if (data.empty()) continue;

    const std::string imageMime = detectImageMimeType(data);
    if (!imageMime.empty()) {
      processed.images.push_back(
          pi::ai::ContentBlock::makeImage(base64Encode(data), imageMime));
      processed.text += "<file name=\"" + absoluteString + "\"></file>\n";
    } else {
      processed.text += "<file name=\"" + absoluteString + "\">\n" + stripBom(data) +
                        "\n</file>\n";
    }
  }
  if (out) *out = std::move(processed);
  return true;
}

}  // namespace pi::runtime::detail
