#include "zip_writer.hpp"

#include <array>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace pi::runtime {
namespace {

void put16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
}

void put32(std::string& out, uint32_t value) {
  out.push_back(static_cast<char>(value & 0xFF));
  out.push_back(static_cast<char>((value >> 8) & 0xFF));
  out.push_back(static_cast<char>((value >> 16) & 0xFF));
  out.push_back(static_cast<char>((value >> 24) & 0xFF));
}

// MS-DOS date/time pair (the ZIP timestamp format).
void dosTimestamp(uint16_t* time, uint16_t* date) {
  const std::time_t now = std::time(nullptr);
  std::tm parts{};
#if defined(_WIN32)
  localtime_s(&parts, &now);
#else
  localtime_r(&now, &parts);
#endif
  const int year = parts.tm_year + 1900;
  if (year < 1980) {
    *time = 0;
    *date = static_cast<uint16_t>((1 << 5) | 1);
    return;
  }
  *time = static_cast<uint16_t>((parts.tm_hour << 11) | (parts.tm_min << 5) |
                                (parts.tm_sec / 2));
  *date = static_cast<uint16_t>(((year - 1980) << 9) | ((parts.tm_mon + 1) << 5) |
                                parts.tm_mday);
}

}  // namespace

uint32_t crc32Of(const std::string& data) {
  static const std::array<uint32_t, 256> kTable = []() {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1U) ? (0xEDB88320U ^ (value >> 1)) : (value >> 1);
      }
      table[i] = value;
    }
    return table;
  }();
  uint32_t crc = 0xFFFFFFFFU;
  for (const char c : data) {
    crc = kTable[(crc ^ static_cast<uint8_t>(c)) & 0xFFU] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFU;
}

bool ZipWriter::addFile(const std::string& name, const std::string& contents,
                        std::string* error) {
  if (name.empty()) {
    if (error) *error = "zip entry name must not be empty";
    return false;
  }
  Entry entry;
  entry.name = name;
  entry.data = contents;
  entry.crc = crc32Of(contents);
  entries_.push_back(std::move(entry));
  return true;
}

bool ZipWriter::write(const std::string& path, std::string* error) const {
  uint16_t dosTime = 0;
  uint16_t dosDate = 0;
  dosTimestamp(&dosTime, &dosDate);

  std::string out;
  std::vector<uint32_t> offsets;
  offsets.reserve(entries_.size());
  for (const Entry& entry : entries_) {
    offsets.push_back(static_cast<uint32_t>(out.size()));
    put32(out, 0x04034B50U);  // local file header
    put16(out, 20);           // version needed
    put16(out, 0);            // flags
    put16(out, 0);            // method: stored
    put16(out, dosTime);
    put16(out, dosDate);
    put32(out, entry.crc);
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put16(out, static_cast<uint16_t>(entry.name.size()));
    put16(out, 0);  // extra length
    out += entry.name;
    out += entry.data;
  }
  const uint32_t centralOffset = static_cast<uint32_t>(out.size());
  for (size_t i = 0; i < entries_.size(); ++i) {
    const Entry& entry = entries_[i];
    put32(out, 0x02014B50U);  // central directory header
    put16(out, 20);           // version made by
    put16(out, 20);           // version needed
    put16(out, 0);            // flags
    put16(out, 0);            // method: stored
    put16(out, dosTime);
    put16(out, dosDate);
    put32(out, entry.crc);
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put16(out, static_cast<uint16_t>(entry.name.size()));
    put16(out, 0);  // extra length
    put16(out, 0);  // comment length
    put16(out, 0);  // disk number
    put16(out, 0);  // internal attributes
    put32(out, 0);  // external attributes
    put32(out, offsets[i]);
    out += entry.name;
  }
  const uint32_t centralSize = static_cast<uint32_t>(out.size()) - centralOffset;
  put32(out, 0x06054B50U);  // end of central directory
  put16(out, 0);            // disk number
  put16(out, 0);            // disk with central directory
  put16(out, static_cast<uint16_t>(entries_.size()));
  put16(out, static_cast<uint16_t>(entries_.size()));
  put32(out, centralSize);
  put32(out, centralOffset);
  put16(out, 0);  // comment length

  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    if (error) *error = "could not open " + path + " for writing";
    return false;
  }
  file.write(out.data(), static_cast<std::streamsize>(out.size()));
  file.close();
  if (!file) {
    if (error) *error = "could not write " + path;
    return false;
  }
  return true;
}

}  // namespace pi::runtime
