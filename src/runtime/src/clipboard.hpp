#pragma once

#include <optional>
#include <string>
#include <vector>

namespace pi::runtime {

// An image read from the system clipboard.
struct ClipboardImage {
  std::string bytes;
  std::string mimeType;
};

// Runs `argv` and captures stdout as raw bytes. Returns nullopt when the
// command cannot be started, times out, or exits with a non-zero status.
std::optional<std::string> runCaptureCommand(const std::vector<std::string>& argv,
                                              int timeoutMs = 2000);

// Reads an image from the system clipboard. Backends are tried in the order
// Wayland, X11, macOS, Windows/WSL; the first one that reports an image wins.
std::optional<ClipboardImage> readClipboardImage();

// Reads plain text from the system clipboard.
std::optional<std::string> readClipboardText();

// Reads file paths from the system clipboard (macOS file URLs, X11/Wayland
// uri-lists). An empty vector means the clipboard holds no files.
std::optional<std::vector<std::string>> readClipboardFilePaths();

// Maps an image mime type to a file extension ("" when unsupported).
std::string extensionForImageMimeType(const std::string& mimeType);

}  // namespace pi::runtime
