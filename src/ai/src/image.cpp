#include "pi/ai/image.hpp"

#ifdef _MSC_VER
#pragma warning(disable: 4324 4611)
#endif

#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>

#ifdef PI_CPP_HAS_LIBPNG
#include <png.h>
#endif
#ifdef PI_CPP_HAS_LIBJPEG
extern "C" {
#include <jpeglib.h>
}
#endif
#ifdef PI_CPP_HAS_LIBWEBP
#include <webp/decode.h>
#endif

namespace pi::ai {

namespace {

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string baseMime(const std::string& mime) {
  const size_t semi = mime.find(';');
  std::string value = semi == std::string::npos ? mime : mime.substr(0, semi);
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  return lowerAscii(value.substr(begin));
}

uint16_t readLE16(const unsigned char* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
uint32_t readLE32(const unsigned char* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t readBE16(const unsigned char* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}
uint32_t readBE32(const unsigned char* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// ---------------------------------------------------------------------------
// Base64
// ---------------------------------------------------------------------------

const char* kBase64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int base64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

struct RgbaImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> pixels;
  bool valid() const { return width > 0 && height > 0 && pixels.size() >= static_cast<size_t>(width) * height * 4; }
};

// ---------------------------------------------------------------------------
// Header probes
// ---------------------------------------------------------------------------

ImageSize probePng(const std::string& bytes) {
  if (bytes.size() < 24) return {};
  if (static_cast<unsigned char>(bytes[0]) != 0x89 || bytes.compare(1, 3, "PNG") != 0) return {};
  ImageSize size;
  size.width = static_cast<int>(readBE32(reinterpret_cast<const unsigned char*>(bytes.data() + 16)));
  size.height = static_cast<int>(readBE32(reinterpret_cast<const unsigned char*>(bytes.data() + 20)));
  return size;
}

ImageSize probeJpeg(const std::string& bytes) {
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  size_t size = bytes.size();
  if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) return {};
  size_t pos = 2;
  while (pos + 1 < size) {
    while (pos < size && data[pos] != 0xFF) ++pos;
    while (pos < size && data[pos] == 0xFF) ++pos;
    if (pos >= size) break;
    const uint8_t marker = data[pos++];
    if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) continue;
    if (pos + 2 > size) break;
    const uint16_t length = readBE16(data + pos);
    if (length < 2 || pos + length > size) break;
    if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
        (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
      if (pos + 7 <= size) {
        ImageSize result;
        result.height = readBE16(data + pos + 3);
        result.width = readBE16(data + pos + 5);
        return result;
      }
    }
    pos += length;
  }
  return {};
}

ImageSize probeGif(const std::string& bytes) {
  if (bytes.size() < 10) return {};
  if (bytes.compare(0, 6, "GIF87a") != 0 && bytes.compare(0, 6, "GIF89a") != 0) return {};
  ImageSize result;
  result.width = readLE16(reinterpret_cast<const unsigned char*>(bytes.data() + 6));
  result.height = readLE16(reinterpret_cast<const unsigned char*>(bytes.data() + 8));
  return result;
}

ImageSize probeWebp(const std::string& bytes) {
  if (bytes.size() < 30) return {};
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WEBP", 4) != 0) return {};
  const uint32_t riffSize = readLE32(data + 4);
  const size_t end = std::min<size_t>(bytes.size(), static_cast<size_t>(riffSize) + 8);
  size_t pos = 12;
  while (pos + 8 <= end) {
    const std::string chunk(reinterpret_cast<const char*>(data + pos), 4);
    const uint32_t chunkSize = readLE32(data + pos + 4);
    const size_t payload = pos + 8;
    if (payload + chunkSize > end) break;
    if (chunk == "VP8X" && chunkSize >= 10) {
      ImageSize result;
      result.width = 1 + (static_cast<int>(data[payload + 4]) |
                          (static_cast<int>(data[payload + 5]) << 8) |
                          (static_cast<int>(data[payload + 6]) << 16));
      result.height = 1 + (static_cast<int>(data[payload + 7]) |
                           (static_cast<int>(data[payload + 8]) << 8) |
                           (static_cast<int>(data[payload + 9]) << 16));
      return result;
    }
    if (chunk == "VP8L" && chunkSize >= 5 && data[payload] == 0x2F) {
      const uint32_t bits = readLE32(data + payload + 1);
      ImageSize result;
      result.width = static_cast<int>((bits & 0x3FFF) + 1);
      result.height = static_cast<int>(((bits >> 14) & 0x3FFF) + 1);
      return result;
    }
    if (chunk == "VP8 " && chunkSize >= 10 && data[payload + 3] == 0x9D &&
        data[payload + 4] == 0x01 && data[payload + 5] == 0x2A) {
      ImageSize result;
      result.width = static_cast<int>(readLE16(data + payload + 6) & 0x3FFF);
      result.height = static_cast<int>(readLE16(data + payload + 8) & 0x3FFF);
      return result;
    }
    pos = payload + chunkSize + (chunkSize & 1u);
  }
  return {};
}

ImageSize probeBmp(const std::string& bytes) {
  if (bytes.size() < 26 || bytes.compare(0, 2, "BM") != 0) return {};
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  const uint32_t dibSize = readLE32(data + 14);
  if (dibSize == 12) {
    if (bytes.size() < 26) return {};
    ImageSize result;
    result.width = readLE16(data + 18);
    result.height = readLE16(data + 20);
    return result;
  }
  if (bytes.size() < 26) return {};
  const int32_t width = static_cast<int32_t>(readLE32(data + 18));
  const int32_t height = static_cast<int32_t>(readLE32(data + 22));
  ImageSize result;
  result.width = std::abs(width);
  result.height = std::abs(height);
  return result;
}

// ---------------------------------------------------------------------------
// Decoders
// ---------------------------------------------------------------------------

bool decodeBmp(const std::string& bytes, RgbaImage* out, std::string* error) {
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  if (bytes.size() < 54 || std::memcmp(data, "BM", 2) != 0) {
    if (error) *error = "Invalid BMP header";
    return false;
  }
  const uint32_t pixelOffset = readLE32(data + 10);
  const uint32_t dibSize = readLE32(data + 14);
  int width = 0;
  int height = 0;
  uint16_t bpp = 0;
  uint32_t compression = 0;
  if (dibSize == 12) {
    width = readLE16(data + 18);
    height = readLE16(data + 20);
    bpp = readLE16(data + 24);
  } else if (dibSize >= 40 && bytes.size() >= 54) {
    width = static_cast<int32_t>(readLE32(data + 18));
    height = static_cast<int32_t>(readLE32(data + 22));
    bpp = readLE16(data + 28);
    compression = readLE32(data + 30);
  } else {
    if (error) *error = "Unsupported BMP header";
    return false;
  }
  const bool topDown = height < 0;
  height = std::abs(height);
  if (width <= 0 || height <= 0 || (bpp != 24 && bpp != 32) || (compression != 0 && compression != 3)) {
    if (error) *error = "Unsupported BMP format";
    return false;
  }
  const size_t rowBytes = ((static_cast<size_t>(width) * bpp + 31) / 32) * 4;
  if (pixelOffset > bytes.size() || rowBytes * static_cast<size_t>(height) > bytes.size() - pixelOffset) {
    if (error) *error = "Truncated BMP data";
    return false;
  }
  out->width = width;
  out->height = height;
  out->pixels.assign(static_cast<size_t>(width) * height * 4, 255);
  for (int y = 0; y < height; ++y) {
    const int srcY = topDown ? y : (height - 1 - y);
    const unsigned char* row = data + pixelOffset + rowBytes * static_cast<size_t>(srcY);
    for (int x = 0; x < width; ++x) {
      const unsigned char* px = row + static_cast<size_t>(x) * (bpp / 8);
      uint8_t* dst = &out->pixels[(static_cast<size_t>(y) * width + x) * 4];
      dst[0] = px[2];
      dst[1] = px[1];
      dst[2] = px[0];
      dst[3] = bpp == 32 && compression == 3 ? px[3] : 255;
    }
  }
  return true;
}

#ifdef PI_CPP_HAS_LIBPNG
bool decodePng(const std::string& bytes, RgbaImage* out, std::string* error) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&image, bytes.data(), bytes.size())) {
    if (error) *error = image.message;
    return false;
  }
  image.format = PNG_FORMAT_RGBA;
  out->width = static_cast<int>(image.width);
  out->height = static_cast<int>(image.height);
  if (out->width <= 0 || out->height <= 0) {
    png_image_free(&image);
    if (error) *error = "Invalid PNG dimensions";
    return false;
  }
  out->pixels.resize(PNG_IMAGE_SIZE(image));
  if (!png_image_finish_read(&image, nullptr, out->pixels.data(), 0, nullptr)) {
    if (error) *error = image.message;
    png_image_free(&image);
    return false;
  }
  png_image_free(&image);
  return true;
}
#else
bool decodePng(const std::string&, RgbaImage*, std::string* error) {
  if (error) *error = "PNG decoding is not available in this build";
  return false;
}
#endif

#ifdef PI_CPP_HAS_LIBJPEG
struct JpegErrorManager {
  jpeg_error_mgr pub;
  jmp_buf jump;
  char message[JMSG_LENGTH_MAX];
};

void jpegErrorExit(j_common_ptr cinfo) {
  auto* err = reinterpret_cast<JpegErrorManager*>(cinfo->err);
  (*cinfo->err->format_message)(cinfo, err->message);
  longjmp(err->jump, 1);
}

bool decodeJpeg(const std::string& bytes, RgbaImage* out, std::string* error) {
  jpeg_decompress_struct cinfo;
  JpegErrorManager jerr;
  unsigned char* volatile buffer = nullptr;
  cinfo.err = jpeg_std_error(&jerr.pub);
  jerr.pub.error_exit = jpegErrorExit;
  jerr.message[0] = '\0';
  if (setjmp(jerr.jump)) {
    jpeg_destroy_decompress(&cinfo);
    std::free(buffer);
    if (error) *error = jerr.message;
    return false;
  }
  jpeg_create_decompress(&cinfo);
  jpeg_mem_src(&cinfo, reinterpret_cast<const unsigned char*>(bytes.data()),
               static_cast<unsigned long>(bytes.size()));
  jpeg_read_header(&cinfo, TRUE);
  cinfo.out_color_space = JCS_RGB;
  jpeg_start_decompress(&cinfo);
  const int width = static_cast<int>(cinfo.output_width);
  const int height = static_cast<int>(cinfo.output_height);
  if (width <= 0 || height <= 0) {
    jpeg_destroy_decompress(&cinfo);
    if (error) *error = "Invalid JPEG dimensions";
    return false;
  }
  auto* rgba = static_cast<unsigned char*>(
      std::malloc(static_cast<size_t>(width) * height * 4));
  if (!rgba) {
    jpeg_destroy_decompress(&cinfo);
    if (error) *error = "Out of memory";
    return false;
  }
  std::vector<unsigned char> row(static_cast<size_t>(width) * 3);
  while (cinfo.output_scanline < cinfo.output_height) {
    unsigned char* rowPtr = row.data();
    jpeg_read_scanlines(&cinfo, &rowPtr, 1);
    const size_t y = cinfo.output_scanline - 1;
    for (int x = 0; x < width; ++x) {
      unsigned char* dst = rgba + (y * width + x) * 4;
      dst[0] = row[static_cast<size_t>(x) * 3];
      dst[1] = row[static_cast<size_t>(x) * 3 + 1];
      dst[2] = row[static_cast<size_t>(x) * 3 + 2];
      dst[3] = 255;
    }
  }
  jpeg_finish_decompress(&cinfo);
  jpeg_destroy_decompress(&cinfo);
  buffer = rgba;
  out->width = width;
  out->height = height;
  out->pixels.assign(buffer, buffer + static_cast<size_t>(width) * height * 4);
  std::free(buffer);
  return true;
}
#else
bool decodeJpeg(const std::string&, RgbaImage*, std::string* error) {
  if (error) *error = "JPEG decoding is not available in this build";
  return false;
}
#endif

#ifdef PI_CPP_HAS_LIBWEBP
bool decodeWebp(const std::string& bytes, RgbaImage* out, std::string* error) {
  int width = 0;
  int height = 0;
  uint8_t* decoded = WebPDecodeRGBA(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
                                    &width, &height);
  if (!decoded || width <= 0 || height <= 0) {
    if (decoded) WebPFree(decoded);
    if (error) *error = "Invalid WebP data";
    return false;
  }
  out->width = width;
  out->height = height;
  out->pixels.assign(decoded, decoded + static_cast<size_t>(width) * height * 4);
  WebPFree(decoded);
  return true;
}
#else
bool decodeWebp(const std::string&, RgbaImage*, std::string* error) {
  if (error) *error = "WebP decoding is not available in this build";
  return false;
}
#endif

bool decodeGif(const std::string& bytes, RgbaImage* out, std::string* error) {
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  const size_t size = bytes.size();
  if (size < 13 || (std::memcmp(data, "GIF87a", 6) != 0 && std::memcmp(data, "GIF89a", 6) != 0)) {
    if (error) *error = "Invalid GIF header";
    return false;
  }
  const int canvasWidth = readLE16(data + 6);
  const int canvasHeight = readLE16(data + 8);
  const uint8_t packed = data[10];
  size_t pos = 13;
  std::vector<uint8_t> globalTable;
  int globalTableSize = 0;
  if (packed & 0x80) {
    const int entries = 1 << ((packed & 0x07) + 1);
    if (pos + static_cast<size_t>(entries) * 3 > size) {
      if (error) *error = "Truncated GIF color table";
      return false;
    }
    globalTable.assign(data + pos, data + pos + static_cast<size_t>(entries) * 3);
    globalTableSize = entries;
    pos += static_cast<size_t>(entries) * 3;
  }
  int transparentIndex = -1;
  std::vector<uint8_t> colorTable = globalTable;
  int colorTableSize = globalTableSize;
  auto skipSubBlocks = [&]() {
    while (pos < size) {
      const uint8_t blockSize = data[pos++];
      if (blockSize == 0) break;
      if (pos + blockSize > size) {
        pos = size;
        break;
      }
      pos += blockSize;
    }
  };
  while (pos < size) {
    const uint8_t block = data[pos++];
    if (block == 0x3B) break;
    if (block == 0x21) {
      if (pos >= size) break;
      const uint8_t label = data[pos++];
      if (label == 0xF9 && pos + 5 < size && data[pos] == 4) {
        const uint8_t flags = data[pos + 1];
        const uint8_t trans = data[pos + 4];
        if (flags & 0x01) transparentIndex = trans;
      }
      skipSubBlocks();
      continue;
    }
    if (block != 0x2C) continue;
    if (pos + 9 > size) break;
    const int left = readLE16(data + pos);
    const int top = readLE16(data + pos + 2);
    const int imageWidth = readLE16(data + pos + 4);
    const int imageHeight = readLE16(data + pos + 6);
    const uint8_t imageFlags = data[pos + 8];
    pos += 9;
    if (imageFlags & 0x80) {
      const int entries = 1 << ((imageFlags & 0x07) + 1);
      if (pos + static_cast<size_t>(entries) * 3 > size) break;
      colorTable.assign(data + pos, data + pos + static_cast<size_t>(entries) * 3);
      colorTableSize = entries;
      pos += static_cast<size_t>(entries) * 3;
    } else {
      colorTable = globalTable;
      colorTableSize = globalTableSize;
    }
    if (pos >= size) break;
    const int minCodeSize = data[pos++];
    if (minCodeSize < 2 || minCodeSize > 8) {
      if (error) *error = "Unsupported GIF LZW code size";
      return false;
    }
    std::vector<uint8_t> lzwData;
    while (pos < size) {
      const uint8_t blockSize = data[pos++];
      if (blockSize == 0) break;
      if (pos + blockSize > size) break;
      lzwData.insert(lzwData.end(), data + pos, data + pos + blockSize);
      pos += blockSize;
    }
    const int clearCode = 1 << minCodeSize;
    const int endCode = clearCode + 1;
    int codeSize = minCodeSize + 1;
    int nextCode = endCode + 1;
    std::vector<std::vector<uint8_t>> table(4096);
    for (int i = 0; i < clearCode; ++i) table[i] = {static_cast<uint8_t>(i)};
    std::vector<uint8_t> indices;
    size_t bitPos = 0;
    auto readCode = [&](int bits, int* value) -> bool {
      if (bitPos + static_cast<size_t>(bits) > lzwData.size() * 8) return false;
      int result = 0;
      for (int i = 0; i < bits; ++i) {
        const size_t byteIndex = bitPos / 8;
        const int bitIndex = static_cast<int>(bitPos % 8);
        result |= ((lzwData[byteIndex] >> bitIndex) & 1) << i;
        ++bitPos;
      }
      *value = result;
      return true;
    };
    int oldCode = -1;
    while (true) {
      int code = 0;
      if (!readCode(codeSize, &code)) break;
      if (code == clearCode) {
        codeSize = minCodeSize + 1;
        nextCode = endCode + 1;
        oldCode = -1;
        continue;
      }
      if (code == endCode) break;
      std::vector<uint8_t> entry;
      if (code < nextCode) {
        entry = table[code];
      } else if (code == nextCode && oldCode >= 0) {
        entry = table[oldCode];
        if (!entry.empty()) entry.push_back(entry[0]);
      } else {
        break;
      }
      indices.insert(indices.end(), entry.begin(), entry.end());
      if (oldCode >= 0 && nextCode < 4096 && !entry.empty()) {
        table[nextCode] = table[oldCode];
        table[nextCode].push_back(entry[0]);
        ++nextCode;
        if (nextCode == (1 << codeSize) && codeSize < 12) ++codeSize;
      }
      oldCode = code;
    }
    out->width = canvasWidth;
    out->height = canvasHeight;
    out->pixels.assign(static_cast<size_t>(canvasWidth) * canvasHeight * 4, 0);
    std::vector<int> rows;
    if (imageFlags & 0x40) {
      const int starts[4] = {0, 4, 2, 1};
      const int steps[4] = {8, 8, 4, 2};
      for (int pass = 0; pass < 4; ++pass) {
        for (int y = starts[pass]; y < imageHeight; y += steps[pass]) rows.push_back(y);
      }
    } else {
      for (int y = 0; y < imageHeight; ++y) rows.push_back(y);
    }
    for (size_t i = 0; i < indices.size() && i < static_cast<size_t>(imageWidth) * static_cast<size_t>(imageHeight); ++i) {
      const int x = static_cast<int>(i % imageWidth);
      const int rowIndex = static_cast<int>(i / imageWidth);
      if (rowIndex >= static_cast<int>(rows.size())) break;
      const int y = rows[static_cast<size_t>(rowIndex)];
      const int dx = left + x;
      const int dy = top + y;
      if (dx < 0 || dy < 0 || dx >= canvasWidth || dy >= canvasHeight) continue;
      const int index = indices[i];
      if (index == transparentIndex) continue;
      uint8_t* dst = &out->pixels[(static_cast<size_t>(dy) * canvasWidth + dx) * 4];
      if (index < colorTableSize) {
        dst[0] = colorTable[static_cast<size_t>(index) * 3];
        dst[1] = colorTable[static_cast<size_t>(index) * 3 + 1];
        dst[2] = colorTable[static_cast<size_t>(index) * 3 + 2];
        dst[3] = 255;
      }
    }
    return true;
  }
  if (error) *error = "GIF contains no image frame";
  return false;
}

// ---------------------------------------------------------------------------
// JPEG EXIF orientation
// ---------------------------------------------------------------------------

int readJpegOrientation(const std::string& bytes) {
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  const size_t size = bytes.size();
  if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) return 1;
  size_t pos = 2;
  while (pos + 4 <= size) {
    if (data[pos] != 0xFF) return 1;
    while (pos < size && data[pos] == 0xFF) ++pos;
    if (pos >= size) break;
    const uint8_t marker = data[pos++];
    if (marker == 0xD9 || marker == 0xDA) break;
    if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) continue;
    if (pos + 2 > size) break;
    const uint16_t length = readBE16(data + pos);
    if (length < 2 || pos + length > size) break;
    if (marker == 0xE1 && length >= 8 && std::memcmp(data + pos + 2, "Exif\0\0", 6) == 0) {
      const size_t tiff = pos + 8;
      const size_t end = pos + length;
      if (tiff + 8 <= end) {
        const bool little = data[tiff] == 'I' && data[tiff + 1] == 'I';
        const bool big = data[tiff] == 'M' && data[tiff + 1] == 'M';
        if (little || big) {
          auto u16 = [&](size_t offset) -> uint16_t {
            if (offset + 2 > end) return 0;
            return little ? readLE16(data + offset) : readBE16(data + offset);
          };
          auto u32 = [&](size_t offset) -> uint32_t {
            if (offset + 4 > end) return 0;
            return little ? readLE32(data + offset) : readBE32(data + offset);
          };
          if (u16(tiff + 2) == 42) {
            const uint32_t ifdOffset = u32(tiff + 4);
            const size_t ifd = tiff + ifdOffset;
            if (ifd + 2 <= end) {
              const uint16_t count = u16(ifd);
              for (uint16_t i = 0; i < count; ++i) {
                const size_t entry = ifd + 2 + static_cast<size_t>(i) * 12;
                if (entry + 12 > end) break;
                if (u16(entry) == 0x0112) {
                  const int value = u16(entry + 8);
                  return value >= 1 && value <= 8 ? value : 1;
                }
              }
            }
          }
        }
      }
    }
    pos += length;
  }
  return 1;
}

void applyOrientation(RgbaImage* image, int orientation) {
  if (orientation <= 1 || orientation > 8 || !image->valid()) return;
  const int w = image->width;
  const int h = image->height;
  const bool swap = orientation >= 5;
  const int outW = swap ? h : w;
  const int outH = swap ? w : h;
  std::vector<uint8_t> out(static_cast<size_t>(outW) * outH * 4);
  auto src = [&](int x, int y) -> const uint8_t* {
    return &image->pixels[(static_cast<size_t>(y) * w + x) * 4];
  };
  for (int y = 0; y < outH; ++y) {
    for (int x = 0; x < outW; ++x) {
      int sx = x;
      int sy = y;
      switch (orientation) {
        case 2: sx = w - 1 - x; sy = y; break;
        case 3: sx = w - 1 - x; sy = h - 1 - y; break;
        case 4: sx = x; sy = h - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = h - 1 - x; break;
        case 7: sx = w - 1 - y; sy = h - 1 - x; break;
        case 8: sx = w - 1 - y; sy = x; break;
        default: break;
      }
      const uint8_t* s = src(std::clamp(sx, 0, w - 1), std::clamp(sy, 0, h - 1));
      uint8_t* d = &out[(static_cast<size_t>(y) * outW + x) * 4];
      d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
    }
  }
  image->width = outW;
  image->height = outH;
  image->pixels = std::move(out);
}

// ---------------------------------------------------------------------------
// Encoders
// ---------------------------------------------------------------------------

#ifdef PI_CPP_HAS_LIBPNG
bool encodePng(const RgbaImage& image, std::string* out) {
  png_image png{};
  png.version = PNG_IMAGE_VERSION;
  png.width = static_cast<png_uint_32>(image.width);
  png.height = static_cast<png_uint_32>(image.height);
  png.format = PNG_FORMAT_RGBA;
  png_alloc_size_t size = 0;
  if (!png_image_write_to_memory(&png, nullptr, &size, 0, image.pixels.data(), 0, nullptr)) {
    return false;
  }
  out->resize(size);
  if (!png_image_write_to_memory(&png, &(*out)[0], &size, 0, image.pixels.data(), 0, nullptr)) {
    out->clear();
    return false;
  }
  return true;
}
#else
bool encodePng(const RgbaImage&, std::string*) { return false; }
#endif

#ifdef PI_CPP_HAS_LIBJPEG
struct JpegCompressError {
  jpeg_error_mgr pub;
  jmp_buf jump;
};

void jpegCompressErrorExit(j_common_ptr cinfo) {
  longjmp(reinterpret_cast<JpegCompressError*>(cinfo->err)->jump, 1);
}

bool encodeJpeg(const RgbaImage& image, int quality, std::string* out) {
  jpeg_compress_struct cinfo;
  JpegCompressError jerr;
  cinfo.err = jpeg_std_error(&jerr.pub);
  jerr.pub.error_exit = jpegCompressErrorExit;
  if (setjmp(jerr.jump)) {
    jpeg_destroy_compress(&cinfo);
    return false;
  }
  jpeg_create_compress(&cinfo);
  unsigned char* mem = nullptr;
  unsigned long memSize = 0;
  jpeg_mem_dest(&cinfo, &mem, &memSize);
  cinfo.image_width = static_cast<JDIMENSION>(image.width);
  cinfo.image_height = static_cast<JDIMENSION>(image.height);
  cinfo.input_components = 3;
  cinfo.in_color_space = JCS_RGB;
  jpeg_set_defaults(&cinfo);
  jpeg_set_quality(&cinfo, std::clamp(quality, 1, 100), TRUE);
  jpeg_start_compress(&cinfo, TRUE);
  std::vector<unsigned char> row(static_cast<size_t>(image.width) * 3);
  while (cinfo.next_scanline < cinfo.image_height) {
    const size_t y = cinfo.next_scanline;
    for (int x = 0; x < image.width; ++x) {
      const uint8_t* p = &image.pixels[(y * image.width + x) * 4];
      const int a = p[3];
      // Composite transparent pixels over white for JPEG.
      row[static_cast<size_t>(x) * 3] = static_cast<unsigned char>((p[0] * a + 255 * (255 - a)) / 255);
      row[static_cast<size_t>(x) * 3 + 1] = static_cast<unsigned char>((p[1] * a + 255 * (255 - a)) / 255);
      row[static_cast<size_t>(x) * 3 + 2] = static_cast<unsigned char>((p[2] * a + 255 * (255 - a)) / 255);
    }
    unsigned char* rowPtr = row.data();
    jpeg_write_scanlines(&cinfo, &rowPtr, 1);
  }
  jpeg_finish_compress(&cinfo);
  out->assign(reinterpret_cast<const char*>(mem), memSize);
  std::free(mem);
  jpeg_destroy_compress(&cinfo);
  return true;
}
#else
bool encodeJpeg(const RgbaImage&, int, std::string*) { return false; }
#endif

// ---------------------------------------------------------------------------
// Resizing (Lanczos3 separable)
// ---------------------------------------------------------------------------

double sinc(double x) {
  if (std::abs(x) < 1e-9) return 1.0;
  const double pi = 3.14159265358979323846;
  const double px = pi * x;
  return std::sin(px) / px;
}

double lanczos3(double x) {
  if (x <= -3.0 || x >= 3.0) return 0.0;
  return sinc(x) * sinc(x / 3.0);
}

std::vector<double> buildWeights(int srcSize, int dstSize, int dstIndex) {
  const double scale = static_cast<double>(srcSize) / static_cast<double>(dstSize);
  const double center = (dstIndex + 0.5) * scale - 0.5;
  const double filterScale = std::max(1.0, scale);
  const int radius = static_cast<int>(std::ceil(3.0 * filterScale));
  const int left = static_cast<int>(std::ceil(center - radius));
  const int right = static_cast<int>(std::floor(center + radius));
  std::vector<double> weights;
  weights.reserve(static_cast<size_t>(right - left + 1) + 2);
  weights.push_back(static_cast<double>(left));  // index start
  double total = 0.0;
  std::vector<double> values;
  for (int i = left; i <= right; ++i) {
    const double w = lanczos3((i - center) / filterScale);
    values.push_back(w);
    total += w;
  }
  if (std::abs(total) < 1e-12) total = 1.0;
  for (double& w : values) w /= total;
  std::vector<double> result;
  result.push_back(static_cast<double>(left));
  for (double w : values) result.push_back(w);
  return result;
}

RgbaImage resizeRgba(const RgbaImage& src, int dstW, int dstH) {
  RgbaImage out;
  if (dstW <= 0 || dstH <= 0 || !src.valid()) return out;
  out.width = dstW;
  out.height = dstH;
  // Horizontal pass: src.width x src.height -> dstW x src.height (4 channels)
  std::vector<double> temp(static_cast<size_t>(dstW) * src.height * 4, 0.0);
  std::vector<std::vector<double>> xWeights;
  xWeights.reserve(static_cast<size_t>(dstW));
  for (int x = 0; x < dstW; ++x) xWeights.push_back(buildWeights(src.width, dstW, x));
  for (int y = 0; y < src.height; ++y) {
    for (int x = 0; x < dstW; ++x) {
      const auto& weights = xWeights[static_cast<size_t>(x)];
      const int start = static_cast<int>(weights[0]);
      double r = 0, g = 0, b = 0, a = 0;
      for (size_t k = 1; k < weights.size(); ++k) {
        const int sx = std::clamp(start + static_cast<int>(k) - 1, 0, src.width - 1);
        const double w = weights[k];
        const uint8_t* p = &src.pixels[(static_cast<size_t>(y) * src.width + sx) * 4];
        r += p[0] * w;
        g += p[1] * w;
        b += p[2] * w;
        a += p[3] * w;
      }
      const size_t idx = (static_cast<size_t>(y) * dstW + x) * 4;
      temp[idx] = r;
      temp[idx + 1] = g;
      temp[idx + 2] = b;
      temp[idx + 3] = a;
    }
  }
  out.pixels.assign(static_cast<size_t>(dstW) * dstH * 4, 0);
  std::vector<std::vector<double>> yWeights;
  yWeights.reserve(static_cast<size_t>(dstH));
  for (int y = 0; y < dstH; ++y) yWeights.push_back(buildWeights(src.height, dstH, y));
  for (int y = 0; y < dstH; ++y) {
    const auto& weights = yWeights[static_cast<size_t>(y)];
    const int start = static_cast<int>(weights[0]);
    for (int x = 0; x < dstW; ++x) {
      double r = 0, g = 0, b = 0, a = 0;
      for (size_t k = 1; k < weights.size(); ++k) {
        const int sy = std::clamp(start + static_cast<int>(k) - 1, 0, src.height - 1);
        const double w = weights[k];
        const size_t idx = (static_cast<size_t>(sy) * dstW + x) * 4;
        r += temp[idx] * w;
        g += temp[idx + 1] * w;
        b += temp[idx + 2] * w;
        a += temp[idx + 3] * w;
      }
      uint8_t* p = &out.pixels[(static_cast<size_t>(y) * dstW + x) * 4];
      p[0] = static_cast<uint8_t>(std::clamp(std::lround(r), 0L, 255L));
      p[1] = static_cast<uint8_t>(std::clamp(std::lround(g), 0L, 255L));
      p[2] = static_cast<uint8_t>(std::clamp(std::lround(b), 0L, 255L));
      p[3] = static_cast<uint8_t>(std::clamp(std::lround(a), 0L, 255L));
    }
  }
  return out;
}

std::string formatDimensionNote(const ImageSize& original, const ImageSize& resized) {
  if (original.width <= 0 || resized.width <= 0) return {};
  const double scale = static_cast<double>(original.width) / static_cast<double>(resized.width);
  std::ostringstream out;
  out.setf(std::ios::fixed);
  out.precision(2);
  out << "[Image: original " << original.width << "x" << original.height << ", displayed at "
      << resized.width << "x" << resized.height << ". Multiply coordinates by " << scale
      << " to map to original image.]";
  return out.str();
}

}  // namespace

std::string imageBase64Encode(const std::string& bytes) {
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  size_t i = 0;
  const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
  while (i + 2 < bytes.size()) {
    const uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                            (static_cast<uint32_t>(data[i + 1]) << 8) | data[i + 2];
    out.push_back(kBase64Alphabet[(triple >> 18) & 0x3F]);
    out.push_back(kBase64Alphabet[(triple >> 12) & 0x3F]);
    out.push_back(kBase64Alphabet[(triple >> 6) & 0x3F]);
    out.push_back(kBase64Alphabet[triple & 0x3F]);
    i += 3;
  }
  if (i < bytes.size()) {
    uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < bytes.size()) triple |= static_cast<uint32_t>(data[i + 1]) << 8;
    out.push_back(kBase64Alphabet[(triple >> 18) & 0x3F]);
    out.push_back(kBase64Alphabet[(triple >> 12) & 0x3F]);
    if (i + 1 < bytes.size()) out.push_back(kBase64Alphabet[(triple >> 6) & 0x3F]);
    else out.push_back('=');
    out.push_back('=');
  }
  return out;
}

bool imageBase64Decode(const std::string& input, std::string* out) {
  out->clear();
  int accumulated = 0;
  int bits = 0;
  for (char c : input) {
    if (std::isspace(static_cast<unsigned char>(c))) continue;
    if (c == '=') break;
    const int v = base64Value(c);
    if (v < 0) return false;
    accumulated = (accumulated << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back(static_cast<char>((accumulated >> bits) & 0xFF));
    }
  }
  return true;
}

ImageSize probeImageSize(const std::string& bytes, const std::string& mimeType) {
  const std::string mime = baseMime(mimeType);
  if (mime == "image/png") return probePng(bytes);
  if (mime == "image/jpeg" || mime == "image/jpg") return probeJpeg(bytes);
  if (mime == "image/gif") return probeGif(bytes);
  if (mime == "image/webp") return probeWebp(bytes);
  if (mime == "image/bmp") return probeBmp(bytes);
  return {};
}

ProcessedImage processImage(const std::string& bytes, const std::string& mimeType,
                            const ImageResizeOptions& options, bool autoResize) {
  ProcessedImage result;
  std::string mime = baseMime(mimeType);
  std::string normalized;
  if (mime == "image/png") normalized = "image/png";
  else if (mime == "image/jpeg" || mime == "image/jpg") normalized = "image/jpeg";
  else if (mime == "image/gif") normalized = "image/gif";
  else if (mime == "image/webp") normalized = "image/webp";
  else if (mime == "image/bmp") normalized = "image/bmp";

  auto decodeAny = [&](const std::string& inputBytes, const std::string& inputMime,
                       RgbaImage* image, std::string* error) -> bool {
    const std::string m = baseMime(inputMime);
    if (m == "image/png") return decodePng(inputBytes, image, error);
    if (m == "image/jpeg" || m == "image/jpg") {
      if (!decodeJpeg(inputBytes, image, error)) return false;
      const int orientation = readJpegOrientation(inputBytes);
      applyOrientation(image, orientation);
      return true;
    }
    if (m == "image/webp") return decodeWebp(inputBytes, image, error);
    if (m == "image/gif") return decodeGif(inputBytes, image, error);
    if (m == "image/bmp") return decodeBmp(inputBytes, image, error);
    if (error) *error = "Unsupported image type";
    return false;
  };

  bool converted = false;
  std::string convertedFrom;
  std::string workingBytes = bytes;
  std::string workingMime = normalized;

  if (workingMime.empty() || workingMime == "image/bmp") {
    if (mime.empty()) {
      result.ok = false;
      result.message = "[Image omitted: could not be converted to a supported inline image format.]";
      return result;
    }
    RgbaImage convertedImage;
    std::string error;
    if (!decodeAny(bytes, mime, &convertedImage, &error)) {
      result.ok = false;
      result.message = "[Image omitted: could not be converted to a supported inline image format.]";
      return result;
    }
    std::string png;
    if (!encodePng(convertedImage, &png)) {
      result.ok = false;
      result.message = "[Image omitted: could not be converted to a supported inline image format.]";
      return result;
    }
    workingBytes = std::move(png);
    workingMime = "image/png";
    converted = true;
    convertedFrom = mime;
  }

  const ImageSize headerSize = probeImageSize(workingBytes, workingMime);
  if (!autoResize) {
    result.ok = true;
    result.data = imageBase64Encode(workingBytes);
    result.mimeType = workingMime;
    result.originalWidth = headerSize.width;
    result.originalHeight = headerSize.height;
    result.width = headerSize.width;
    result.height = headerSize.height;
    result.wasResized = false;
    if (converted && convertedFrom != workingMime) {
      result.hints.push_back("[Image converted from " + convertedFrom + " to " + workingMime + ".]");
    }
    return result;
  }

  const int64_t inputBase64Size =
      static_cast<int64_t>(((workingBytes.size() + 2) / 3) * 4);
  if (headerSize.valid() && headerSize.width <= options.maxWidth &&
      headerSize.height <= options.maxHeight && inputBase64Size < options.maxBytes) {
    result.ok = true;
    result.data = imageBase64Encode(workingBytes);
    result.mimeType = workingMime;
    result.originalWidth = headerSize.width;
    result.originalHeight = headerSize.height;
    result.width = headerSize.width;
    result.height = headerSize.height;
    result.wasResized = false;
    if (converted && convertedFrom != workingMime) {
      result.hints.push_back("[Image converted from " + convertedFrom + " to " + workingMime + ".]");
    }
    return result;
  }

  RgbaImage image;
  std::string decodeError;
  if (!decodeAny(workingBytes, workingMime, &image, &decodeError) || !image.valid()) {
    result.ok = false;
    result.message = "[Image omitted: could not be resized below the inline image size limit.]";
    return result;
  }
  const ImageSize original{image.width, image.height};
  int targetWidth = original.width;
  int targetHeight = original.height;
  if (targetWidth > options.maxWidth) {
    targetHeight = static_cast<int>(std::lround(
        static_cast<double>(targetHeight) * options.maxWidth / targetWidth));
    targetWidth = options.maxWidth;
  }
  if (targetHeight > options.maxHeight) {
    targetWidth = static_cast<int>(std::lround(
        static_cast<double>(targetWidth) * options.maxHeight / targetHeight));
    targetHeight = options.maxHeight;
  }
  targetWidth = std::max(1, targetWidth);
  targetHeight = std::max(1, targetHeight);

  std::vector<int> qualities;
  for (int q : {options.jpegQuality, 85, 70, 55, 40}) {
    if (std::find(qualities.begin(), qualities.end(), q) == qualities.end()) qualities.push_back(q);
  }
  int currentWidth = targetWidth;
  int currentHeight = targetHeight;
  while (true) {
    RgbaImage resized = (currentWidth == original.width && currentHeight == original.height)
                            ? image
                            : resizeRgba(image, currentWidth, currentHeight);
    struct Candidate {
      std::string base64;
      std::string mime;
    };
    std::vector<Candidate> candidates;
    std::string pngBytes;
    if (encodePng(resized, &pngBytes)) {
      candidates.push_back({imageBase64Encode(pngBytes), "image/png"});
    }
    for (int quality : qualities) {
      std::string jpegBytes;
      if (encodeJpeg(resized, quality, &jpegBytes)) {
        candidates.push_back({imageBase64Encode(jpegBytes), "image/jpeg"});
      }
    }
    std::vector<Candidate> ordered;
    if (candidates.size() >= 2 && candidates[1].base64.size() < candidates[0].base64.size()) {
      ordered.push_back(candidates[1]);
      ordered.push_back(candidates[0]);
      for (size_t i = 2; i < candidates.size(); ++i) ordered.push_back(candidates[i]);
    } else {
      for (const auto& candidate : candidates) ordered.push_back(candidate);
    }
    for (const auto& candidate : ordered) {
      if (static_cast<int64_t>(candidate.base64.size()) < options.maxBytes) {
        result.ok = true;
        result.data = candidate.base64;
        result.mimeType = candidate.mime;
        result.originalWidth = original.width;
        result.originalHeight = original.height;
        result.width = currentWidth;
        result.height = currentHeight;
        result.wasResized = true;
        if (converted && convertedFrom != candidate.mime) {
          result.hints.push_back("[Image converted from " + convertedFrom + " to " +
                                 candidate.mime + ".]");
        }
        const std::string note = formatDimensionNote(original, {currentWidth, currentHeight});
        if (!note.empty()) result.hints.push_back(note);
        return result;
      }
    }
    if (currentWidth == 1 && currentHeight == 1) break;
    const int nextWidth = currentWidth == 1 ? 1 : std::max(1, static_cast<int>(std::floor(currentWidth * 0.75)));
    const int nextHeight = currentHeight == 1 ? 1 : std::max(1, static_cast<int>(std::floor(currentHeight * 0.75)));
    if (nextWidth == currentWidth && nextHeight == currentHeight) break;
    currentWidth = nextWidth;
    currentHeight = nextHeight;
  }
  result.ok = false;
  result.message = "[Image omitted: could not be resized below the inline image size limit.]";
  return result;
}

std::string detectImageMimeType(const std::string& bytes) {
  if (bytes.size() >= 8 && static_cast<unsigned char>(bytes[0]) == 0x89 && bytes.compare(1, 3, "PNG") == 0) {
    return "image/png";
  }
  if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
      static_cast<unsigned char>(bytes[1]) == 0xD8 && static_cast<unsigned char>(bytes[2]) == 0xFF) {
    return "image/jpeg";
  }
  if (bytes.size() >= 6 && (bytes.compare(0, 6, "GIF87a") == 0 || bytes.compare(0, 6, "GIF89a") == 0)) {
    return "image/gif";
  }
  if (bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 && bytes.compare(8, 4, "WEBP") == 0) {
    return "image/webp";
  }
  if (bytes.size() >= 2 && bytes.compare(0, 2, "BM") == 0) {
    return "image/bmp";
  }
  return "";
}

ProcessedImage processImageAs(const std::string& bytes, const std::string& mimeType,
                              const ImageResizeOptions& options, const std::string& format,
                              int jpegQuality) {
  ProcessedImage result;
  const std::string mime = baseMime(mimeType);

  RgbaImage image;
  std::string decodeError;
  bool decoded = false;
  if (mime == "image/png") {
    decoded = decodePng(bytes, &image, &decodeError);
  } else if (mime == "image/jpeg" || mime == "image/jpg") {
    decoded = decodeJpeg(bytes, &image, &decodeError);
    if (decoded) applyOrientation(&image, readJpegOrientation(bytes));
  } else if (mime == "image/webp") {
    decoded = decodeWebp(bytes, &image, &decodeError);
  } else if (mime == "image/gif") {
    decoded = decodeGif(bytes, &image, &decodeError);
  } else if (mime == "image/bmp") {
    decoded = decodeBmp(bytes, &image, &decodeError);
  }
  if (!decoded || !image.valid()) {
    result.ok = false;
    result.message = "[Image omitted: could not decode the image.]";
    return result;
  }

  const ImageSize original{image.width, image.height};
  int targetWidth = original.width;
  int targetHeight = original.height;
  if (options.maxWidth > 0 && targetWidth > options.maxWidth) {
    targetHeight = static_cast<int>(
        std::lround(static_cast<double>(targetHeight) * options.maxWidth / targetWidth));
    targetWidth = options.maxWidth;
  }
  if (options.maxHeight > 0 && targetHeight > options.maxHeight) {
    targetWidth = static_cast<int>(
        std::lround(static_cast<double>(targetWidth) * options.maxHeight / targetHeight));
    targetHeight = options.maxHeight;
  }
  targetWidth = std::max(1, targetWidth);
  targetHeight = std::max(1, targetHeight);

  const RgbaImage fitted = (targetWidth == original.width && targetHeight == original.height)
                               ? image
                               : resizeRgba(image, targetWidth, targetHeight);
  if (!fitted.valid()) {
    result.ok = false;
    result.message = "[Image omitted: could not be resized.]";
    return result;
  }

  const bool wantJpeg = format == "jpg" || format == "jpeg" || format == "image/jpeg";
  std::string encoded;
  const int quality = jpegQuality > 0 ? jpegQuality : options.jpegQuality;
  const bool encodedOk = wantJpeg ? encodeJpeg(fitted, quality, &encoded) : encodePng(fitted, &encoded);
  if (!encodedOk || encoded.empty()) {
    result.ok = false;
    result.message = "[Image omitted: could not be encoded.]";
    return result;
  }
  result.ok = true;
  result.data = imageBase64Encode(encoded);
  result.mimeType = wantJpeg ? "image/jpeg" : "image/png";
  result.originalWidth = original.width;
  result.originalHeight = original.height;
  result.width = targetWidth;
  result.height = targetHeight;
  result.wasResized = targetWidth != original.width || targetHeight != original.height;
  return result;
}

RasterImage resizeImageRgba(const RasterImage& image, int width, int height) {
  RasterImage out;
  if (!image.valid() || width <= 0 || height <= 0) return out;
  RgbaImage source;
  source.width = image.width;
  source.height = image.height;
  source.pixels = image.pixels;
  RgbaImage resized = (width == image.width && height == image.height)
                          ? source
                          : resizeRgba(source, width, height);
  if (!resized.valid()) return out;
  out.width = resized.width;
  out.height = resized.height;
  out.pixels = std::move(resized.pixels);
  return out;
}

bool decodeImageRgba(const std::string& bytes, const std::string& mimeType, RasterImage* out,
                     std::string* error) {
  if (!out) return false;
  *out = RasterImage{};
  auto decode = [&](const std::string& mime, RgbaImage* image, std::string* err) -> bool {
    const std::string normalized = baseMime(mime);
    if (normalized == "image/png") return decodePng(bytes, image, err);
    if (normalized == "image/jpeg" || normalized == "image/jpg") {
      if (!decodeJpeg(bytes, image, err)) return false;
      applyOrientation(image, readJpegOrientation(bytes));
      return true;
    }
    if (normalized == "image/webp") return decodeWebp(bytes, image, err);
    if (normalized == "image/gif") return decodeGif(bytes, image, err);
    if (normalized == "image/bmp") return decodeBmp(bytes, image, err);
    return false;
  };
  RgbaImage image;
  std::string localError;
  bool ok = decode(mimeType, &image, &localError);
  if (!ok && mimeType.empty()) {
    for (const char* candidate : {"image/png", "image/jpeg", "image/webp", "image/gif",
                                  "image/bmp"}) {
      localError.clear();
      if (decode(candidate, &image, &localError)) {
        ok = true;
        break;
      }
    }
  }
  if (!ok || !image.valid()) {
    if (error) *error = localError.empty() ? "Unsupported or invalid image data" : localError;
    return false;
  }
  out->width = image.width;
  out->height = image.height;
  out->pixels = std::move(image.pixels);
  return true;
}

bool convertImageToPng(const std::string& bytes, const std::string& mimeType, std::string* out,
                       std::string* error) {
  if (!out) return false;
  RasterImage raster;
  std::string localError;
  if (!decodeImageRgba(bytes, mimeType, &raster, &localError)) {
    if (error) *error = localError;
    return false;
  }
  RgbaImage image;
  image.width = raster.width;
  image.height = raster.height;
  image.pixels = std::move(raster.pixels);
  if (!encodePng(image, out)) {
    if (error) *error = "PNG encoding failed";
    return false;
  }
  return true;
}

}  // namespace pi::ai
