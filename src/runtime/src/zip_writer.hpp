#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pi::runtime {

// CRC-32 (IEEE 802.3) of a byte range.
uint32_t crc32Of(const std::string& data);

// Minimal ZIP writer. Entries are stored uncompressed, which keeps the writer
// dependency free and is fine for the small text payloads of a bug report.
class ZipWriter {
 public:
  // Adds a file entry. Returns false and fills `error` when the name is empty.
  bool addFile(const std::string& name, const std::string& contents, std::string* error);

  // Writes the archive to `path`. Returns false and fills `error` on failure.
  bool write(const std::string& path, std::string* error) const;

  bool empty() const { return entries_.empty(); }
  size_t size() const { return entries_.size(); }

 private:
  struct Entry {
    std::string name;
    std::string data;
    uint32_t crc = 0;
  };
  std::vector<Entry> entries_;
};

}  // namespace pi::runtime
