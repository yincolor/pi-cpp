#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pi::ai {

struct ImageResizeOptions {
  int maxWidth = 2000;
  int maxHeight = 2000;
  // Maximum base64 payload size (default 4.5MB, below Anthropic's 5MB limit).
  int64_t maxBytes = static_cast<int64_t>(4.5 * 1024 * 1024);
  int jpegQuality = 80;
};

struct ImageSize {
  int width = 0;
  int height = 0;
  bool valid() const { return width > 0 && height > 0; }
};

struct ProcessedImage {
  bool ok = false;
  std::string data;  // base64
  std::string mimeType;
  std::vector<std::string> hints;
  std::string message;  // when !ok
  int originalWidth = 0;
  int originalHeight = 0;
  int width = 0;
  int height = 0;
  bool wasResized = false;
};

// Read image dimensions from a supported header (png/jpeg/gif/webp/bmp).
ImageSize probeImageSize(const std::string& bytes, const std::string& mimeType);

// Convert/resize an image to fit inline provider limits (pi-compatible).
// Supported inputs: image/png, image/jpeg, image/gif, image/webp, image/bmp.
ProcessedImage processImage(const std::string& bytes, const std::string& mimeType,
                            const ImageResizeOptions& options = {},
                            bool autoResize = true);

// Fit an image inside maxWidth/maxHeight and encode it in `format` ("png" or
// "jpeg", empty means the input's inline format) without the byte-size ladder.
// Extension image jobs encode at sizes they pick themselves.
ProcessedImage processImageAs(const std::string& bytes, const std::string& mimeType,
                              const ImageResizeOptions& options, const std::string& format,
                              int jpegQuality = 0);

// Sniff a supported image mime type from its header bytes ("" when unknown).
std::string detectImageMimeType(const std::string& bytes);

std::string imageBase64Encode(const std::string& bytes);
bool imageBase64Decode(const std::string& input, std::string* out);

// Decoded RGBA raster for terminal previews and other display-only uses.
struct RasterImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> pixels;  // RGBA, row-major
  bool valid() const {
    return width > 0 && height > 0 &&
           pixels.size() >= static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
  }
};

// Decode PNG/JPEG/WebP/GIF/BMP bytes into RGBA. Returns false with `error` on failure.
bool decodeImageRgba(const std::string& bytes, const std::string& mimeType, RasterImage* out,
                     std::string* error = nullptr);

// Resize an RGBA raster to exact pixel dimensions (for display thumbnails).
RasterImage resizeImageRgba(const RasterImage& image, int width, int height);

// Decode any supported image (or the given mime type) and encode as PNG bytes.
bool convertImageToPng(const std::string& bytes, const std::string& mimeType, std::string* out,
                       std::string* error = nullptr);

}  // namespace pi::ai
