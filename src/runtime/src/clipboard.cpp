#include "clipboard.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

#include <reproc++/reproc.hpp>
#include <reproc++/run.hpp>

#include "pi/ai/image.hpp"


namespace pi::runtime {
namespace {

std::string asciiLower(std::string value) {
  for (char& c : value) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return value;
}

std::string trim(const std::string& value) {
  size_t begin = 0;
  size_t end = value.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string baseMimeType(const std::string& mimeType) {
  std::string value = asciiLower(trim(mimeType));
  const size_t semicolon = value.find(';');
  if (semicolon != std::string::npos) value = value.substr(0, semicolon);
  return trim(value);
}

bool isWaylandSession() {
  const char* wayland = std::getenv("WAYLAND_DISPLAY");
  if (wayland && *wayland) return true;
  const char* sessionType = std::getenv("XDG_SESSION_TYPE");
  return sessionType && std::string(sessionType) == "wayland";
}

bool isWsl() {
  const char* wslDistro = std::getenv("WSL_DISTRO_NAME");
  return wslDistro && *wslDistro;
}

// Splits a clipboard type list into individual entries.
std::vector<std::string> splitLines(const std::string& text) {
  std::vector<std::string> out;
  std::string current;
  for (const char c : text) {
    if (c == '\n' || c == '\r') {
      const std::string entry = trim(current);
      if (!entry.empty()) out.push_back(entry);
      current.clear();
      continue;
    }
    current.push_back(c);
  }
  const std::string entry = trim(current);
  if (!entry.empty()) out.push_back(entry);
  return out;
}

// Picks the preferred image type from a list of clipboard target types.
std::optional<std::string> pickImageType(const std::vector<std::string>& types) {
  static const char* const kPreferred[] = {"image/png", "image/jpeg", "image/webp", "image/gif"};
  for (const char* preferred : kPreferred) {
    for (const auto& type : types) {
      const std::string base = baseMimeType(type);
      if (base == preferred) return base;
    }
  }
  for (const auto& type : types) {
    const std::string base = baseMimeType(type);
    if (base.rfind("image/", 0) == 0) return base;
  }
  return std::nullopt;
}

// Extracts file paths from a uri-list / file URL payload.
std::vector<std::string> extractFilePaths(const std::string& payload) {
  std::vector<std::string> paths;
  for (const auto& rawLine : splitLines(payload)) {
    std::string line = rawLine;
    if (line.rfind("file://", 0) == 0) {
      line = line.substr(7);
      // file://host/path -> /path
      const size_t slash = line.find('/');
      if (slash == std::string::npos) continue;
      line = line.substr(slash);
    }
    if (line.empty()) continue;
    if (line.find('\n') != std::string::npos) continue;
    paths.push_back(line);
  }
  return paths;
}

#if defined(_WIN32)
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

std::optional<ClipboardImage> readImageViaWayland() {
  const auto list = runCaptureCommand({"wl-paste", "--list-types"}, 1500);
  if (!list) return std::nullopt;
  const auto type = pickImageType(splitLines(*list));
  if (!type) return std::nullopt;
  const auto data = runCaptureCommand({"wl-paste", "--type", *type, "--no-newline"}, 3000);
  if (!data || data->empty()) return std::nullopt;
  ClipboardImage image;
  image.bytes = *data;
  image.mimeType = *type;
  return image;
}

std::optional<ClipboardImage> readImageViaXclip() {
  const auto targets = runCaptureCommand(
      {"xclip", "-selection", "clipboard", "-t", "TARGETS", "-o"}, 1500);
  if (!targets) return std::nullopt;
  const auto type = pickImageType(splitLines(*targets));
  if (!type) return std::nullopt;
  const auto data =
      runCaptureCommand({"xclip", "-selection", "clipboard", "-t", *type, "-o"}, 3000);
  if (!data || data->empty()) return std::nullopt;
  ClipboardImage image;
  image.bytes = *data;
  image.mimeType = *type;
  return image;
}

std::optional<ClipboardImage> readImageViaPngpaste() {
  const auto data = runCaptureCommand({"pngpaste"}, 3000);
  if (!data || data->empty()) return std::nullopt;
  ClipboardImage image;
  image.bytes = *data;
  image.mimeType = "image/png";
  return image;
}

std::optional<ClipboardImage> readImageViaPowerShell() {
  // Writes the Windows clipboard image to a temporary file and reads it back.
  const char* tempDir = std::getenv("TEMP");
  if (!tempDir || !*tempDir) tempDir = std::getenv("TMP");
  if (!tempDir || !*tempDir) return std::nullopt;
  const std::string path = std::string(tempDir) + "\\pi-cpp-clipboard.png";
  const std::string script =
      "Add-Type -AssemblyName System.Windows.Forms; "
      "Add-Type -AssemblyName System.Drawing; "
      "$img = [System.Windows.Forms.Clipboard]::GetImage(); "
      "if ($img) { $img.Save('" + path + "', [System.Drawing.Imaging.ImageFormat]::Png); "
      "Write-Output 'ok' } else { Write-Output 'empty' }";
  const auto output =
      runCaptureCommand({"powershell.exe", "-NoProfile", "-Command", script}, 5000);
  if (!output || trim(*output) != "ok") return std::nullopt;
  const auto bytes = runCaptureCommand({"powershell.exe", "-NoProfile", "-Command",
                                        "[Console]::Out.Write([Convert]::ToBase64String("
                                        "[IO.File]::ReadAllBytes('" + path + "')]))"},
                                       5000);
  if (!bytes || bytes->empty()) return std::nullopt;
  std::string decoded;
  if (!pi::ai::imageBase64Decode(*bytes, &decoded)) return std::nullopt;
  ClipboardImage image;
  image.bytes = decoded;
  image.mimeType = "image/png";
  return image;
}

}  // namespace

std::optional<std::string> runCaptureCommand(const std::vector<std::string>& argv,
                                              int timeoutMs) {
  if (argv.empty()) return std::nullopt;
  reproc::options options;
  options.redirect.out.type = reproc::redirect::pipe;
  options.redirect.err.type = reproc::redirect::discard;
  options.redirect.in.type = reproc::redirect::discard;
  options.deadline = reproc::milliseconds(timeoutMs);

  std::string output;
  bool failed = false;
  const auto status = reproc::run(
      reproc::arguments(argv), options,
      [&output](reproc::stream, const uint8_t* buffer, size_t size) -> std::error_code {
        output.append(reinterpret_cast<const char*>(buffer), size);
        return {};
      },
      [](reproc::stream, const uint8_t*, size_t) -> std::error_code { return {}; });
  if (status.second) failed = true;
  if (status.first != 0) failed = true;
  if (failed) return std::nullopt;
  return output;
}

std::string extensionForImageMimeType(const std::string& mimeType) {
  const std::string base = baseMimeType(mimeType);
  if (base == "image/png") return "png";
  if (base == "image/jpeg" || base == "image/jpg") return "jpg";
  if (base == "image/webp") return "webp";
  if (base == "image/gif") return "gif";
  if (base == "image/bmp") return "bmp";
  return "";
}

std::optional<ClipboardImage> readClipboardImage() {
  if (isWaylandSession()) {
    if (auto image = readImageViaWayland()) return image;
  }
  if (auto image = readImageViaXclip()) return image;
  if (!kWindows) {
    if (auto image = readImageViaPngpaste()) return image;
  }
  if (kWindows || isWsl()) {
    if (auto image = readImageViaPowerShell()) return image;
  }
  return std::nullopt;
}

std::optional<std::string> readClipboardText() {
  if (isWaylandSession()) {
    if (auto text = runCaptureCommand({"wl-paste", "--no-newline"}, 1500)) {
      if (!text->empty()) return text;
    }
  }
  if (auto text = runCaptureCommand({"xclip", "-selection", "clipboard", "-o"}, 1500)) {
    if (!text->empty()) return text;
  }
  if (!kWindows) {
    if (auto text = runCaptureCommand({"pbpaste"}, 1500)) {
      if (!text->empty()) return text;
    }
  }
  if (kWindows || isWsl()) {
    if (auto text = runCaptureCommand(
            {"powershell.exe", "-NoProfile", "-Command", "Get-Clipboard -Raw"}, 3000)) {
      if (!text->empty()) return text;
    }
  }
  return std::nullopt;
}

std::optional<std::vector<std::string>> readClipboardFilePaths() {
  std::vector<std::string> paths;
  if (!kWindows) {
    // macOS: the clipboard exposes file URLs through AppleScript.
    const auto script = runCaptureCommand(
        {"osascript", "-e",
         "try\n"
         "  set theClipboard to the clipboard as «class «furl»»\n"
         "  set AppleScript's text item delimiters to linefeed\n"
         "  return theClipboard as text\n"
         "end try"},
        2000);
    if (script) paths = extractFilePaths(*script);
  }
  if (paths.empty() && isWaylandSession()) {
    const auto list = runCaptureCommand({"wl-paste", "--list-types"}, 1500);
    if (list) {
      const auto types = splitLines(*list);
      const bool hasUriList = std::find(types.begin(), types.end(), "text/uri-list") != types.end();
      if (hasUriList) {
        const auto data = runCaptureCommand({"wl-paste", "--type", "text/uri-list", "--no-newline"},
                                            2000);
        if (data) paths = extractFilePaths(*data);
      }
    }
  }
  if (paths.empty()) {
    const auto data =
        runCaptureCommand({"xclip", "-selection", "clipboard", "-t", "text/uri-list", "-o"}, 1500);
    if (data) paths = extractFilePaths(*data);
  }
  return paths;
}

}  // namespace pi::runtime
