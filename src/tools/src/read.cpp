#include "internal.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace pi::tools {

using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolResult;
using pi::agent::ToolExecutionContext;
using pi::agent::ToolUpdateCallback;
using pi::ai::ContentBlock;
using pi::ai::Json;
namespace fs = std::filesystem;

namespace {

std::string detectImageMime(const fs::path& path, const std::string& bytes) {
  std::string ext = detail::toLower(path.extension().string());
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".png") return "image/png";
  if (ext == ".gif") return "image/gif";
  if (ext == ".webp") return "image/webp";
  if (ext == ".bmp") return "image/bmp";
  if (bytes.size() >= 8 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) return "image/png";
  if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
      static_cast<unsigned char>(bytes[1]) == 0xD8) {
    return "image/jpeg";
  }
  if (bytes.size() >= 6 && bytes.compare(0, 6, "GIF87a") == 0) return "image/gif";
  if (bytes.size() >= 6 && bytes.compare(0, 6, "GIF89a") == 0) return "image/gif";
  if (bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 &&
      bytes.compare(8, 4, "WEBP") == 0) {
    return "image/webp";
  }
  if (bytes.size() >= 2 && bytes.compare(0, 2, "BM") == 0) return "image/bmp";
  return "";
}

std::vector<std::string> splitPreserveTrailing(const std::string& content) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (true) {
    size_t newline = content.find('\n', start);
    if (newline == std::string::npos) {
      lines.push_back(content.substr(start));
      break;
    }
    lines.push_back(content.substr(start, newline - start));
    start = newline + 1;
  }
  return lines;
}

class ReadTool : public Tool {
 public:
  ReadTool(fs::path cwd, ReadToolOptions options)
      : cwd_(std::move(cwd)), options_(options) {}

  std::string name() const override { return "read"; }
  std::string promptSnippet() const override { return "Read file contents"; }
  std::vector<std::string> promptGuidelines() const override {
    return {"Use read to examine files instead of cat or sed."};
  }
  Json outputSchema() const override {
    return Json::parse(
        R"json({"anyOf":[{"type":"string"},{"type":"object","properties":{"type":{"const":"image"},"data":{"type":"string"},"mimeType":{"type":"string"},"note":{"type":"string"}},"required":["type","data","mimeType","note"]}]})json");
  }
  std::string description() const override {
    return "Read the contents of a file. Supports text files and images (jpg, png, gif, webp, bmp). "
           "Images are sent as attachments. For text files, output is truncated to 2000 lines or "
           "50KB (whichever is hit first). Use offset/limit for large files. When you need the full "
           "file, continue with offset until complete.";
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"path":{"type":"string","description":"Path to the file to read (relative or absolute)"},"offset":{"type":"number","description":"Line number to start reading from (1-indexed)"},"limit":{"type":"number","description":"Maximum number of lines to read"}},"required":["path"]})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&, const ToolExecutionContext& context) override {
    detail::checkCancelled(cancel);
    const std::string inputPath = detail::requireString(args, "path");
    const fs::path effectiveCwd = context.cwd.empty() ? cwd_ : context.cwd;
    std::string shownPath = inputPath;
    const fs::path absPath = detail::findExistingPath(inputPath, effectiveCwd, &shownPath);
    auto offsetOpt = detail::optionalNumber(args, "offset");
    auto limitOpt = detail::optionalNumber(args, "limit");

    std::string bytes;
    try {
      bytes = detail::readFileBytes(absPath);
    } catch (const std::exception& error) {
      throw std::runtime_error(std::string(error.what()) + " (" + inputPath + ")");
    }
    detail::checkCancelled(cancel);

    const std::string mime = detectImageMime(absPath, bytes);
    if (!mime.empty()) {
      ToolResult result;
      pi::ai::ProcessedImage processed = pi::ai::processImage(
          bytes, mime, options_.resizeOptions, options_.autoResizeImages);
      if (!processed.ok) {
        const std::string note =
            "Read image file " + shownPath + " [" + mime + "]\n" + processed.message;
        result.content.push_back(ContentBlock::makeText(note));
        result.structuredContent = Json(note);
        return result;
      }
      std::string note = "Read image file " + shownPath + " [" + processed.mimeType + "]";
      for (const auto& hint : processed.hints) note += "\n" + hint;
      result.content.push_back(ContentBlock::makeText(note));
      result.content.push_back(
          ContentBlock::makeImage(processed.data, processed.mimeType));
      if (context.model && std::find(context.model->input.begin(), context.model->input.end(),
                                     "image") == context.model->input.end()) {
        Json details = Json::object();
        details.set("imageUnsupportedByModel", context.model->id);
        result.details = std::move(details);
      }
      Json structured = Json::object();
      structured.set("type", "image");
      structured.set("data", processed.data);
      structured.set("mimeType", processed.mimeType);
      structured.set("note", note);
      result.structuredContent = std::move(structured);
      return result;
    }

    const auto allLines = splitPreserveTrailing(bytes);
    const int64_t totalFileLines = static_cast<int64_t>(allLines.size());
    int64_t startLine = 0;
    if (offsetOpt && *offsetOpt != 0) {
      double offsetValue = *offsetOpt;
      if (!std::isfinite(offsetValue)) {
        throw std::runtime_error("Invalid offset: must be a finite number");
      }
      startLine = std::max<int64_t>(0, static_cast<int64_t>(offsetValue) - 1);
    }
    if (startLine >= totalFileLines) {
      throw std::runtime_error("Offset " + std::to_string(static_cast<int64_t>(offsetOpt.value_or(0))) +
                               " is beyond end of file (" + std::to_string(totalFileLines) +
                               " lines total)");
    }
    int64_t endLine = totalFileLines;
    if (limitOpt) {
      if (!std::isfinite(*limitOpt)) {
        throw std::runtime_error("Invalid limit: must be a finite number");
      }
      int64_t lim = static_cast<int64_t>(*limitOpt);
      if (lim < 0) lim = 0;
      endLine = std::min(totalFileLines, startLine + lim);
    }
    std::string selected;
    for (int64_t i = startLine; i < endLine; ++i) {
      if (i > startLine) selected += "\n";
      selected += allLines[static_cast<size_t>(i)];
    }

    TruncationResult truncation = truncateHead(selected);
    const int64_t startLineDisplay = startLine + 1;
    std::string outputText;
    ToolResult result;
    if (truncation.firstLineExceedsLimit) {
      const int64_t firstLineBytes = static_cast<int64_t>(
          allLines[static_cast<size_t>(startLine)].size());
      outputText = "[Line " + std::to_string(startLineDisplay) + " is " +
                   formatSize(firstLineBytes) + ", exceeds " + formatSize(kDefaultMaxBytes) +
                   " limit. Use bash: sed -n '" + std::to_string(startLineDisplay) + "p' " +
                   inputPath + " | head -c " + std::to_string(kDefaultMaxBytes) + "]";
      Json details = Json::object();
      details.set("truncation", detail::truncationToJson(truncation));
      result.details = details;
    } else if (truncation.truncated) {
      const int64_t endLineDisplay = startLineDisplay + truncation.outputLines - 1;
      const int64_t nextOffset = endLineDisplay + 1;
      outputText = truncation.content;
      if (truncation.truncatedBy == "lines") {
        outputText += "\n\n[Showing lines " + std::to_string(startLineDisplay) + "-" +
                      std::to_string(endLineDisplay) + " of " + std::to_string(totalFileLines) +
                      ". Use offset=" + std::to_string(nextOffset) + " to continue.]";
      } else {
        outputText += "\n\n[Showing lines " + std::to_string(startLineDisplay) + "-" +
                      std::to_string(endLineDisplay) + " of " + std::to_string(totalFileLines) +
                      " (" + formatSize(kDefaultMaxBytes) + " limit). Use offset=" +
                      std::to_string(nextOffset) + " to continue.]";
      }
      Json details = Json::object();
      details.set("truncation", detail::truncationToJson(truncation));
      result.details = details;
    } else if (limitOpt && startLine + (endLine - startLine) < totalFileLines) {
      const int64_t remaining = totalFileLines - endLine;
      const int64_t nextOffset = endLine + 1;
      outputText = truncation.content + "\n\n[" + std::to_string(remaining) +
                   " more lines in file. Use offset=" + std::to_string(nextOffset) +
                   " to continue.]";
    } else {
      outputText = truncation.content;
    }
    result.content.push_back(ContentBlock::makeText(outputText));
    result.structuredContent = Json(outputText);
    return result;
  }

 private:
  fs::path cwd_;
  ReadToolOptions options_;
};

}  // namespace

std::shared_ptr<pi::agent::Tool> createReadTool(std::filesystem::path cwd,
                                                ReadToolOptions options) {
  return std::make_shared<ReadTool>(std::move(cwd), options);
}

}  // namespace pi::tools
