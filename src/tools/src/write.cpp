#include "internal.hpp"

#include <stdexcept>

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

class WriteTool : public Tool {
 public:
  explicit WriteTool(fs::path cwd) : cwd_(std::move(cwd)) {}

  std::string name() const override { return "write"; }
  std::string promptSnippet() const override { return "Create or overwrite files"; }
  std::vector<std::string> promptGuidelines() const override {
    return {"Use write only for new files or complete rewrites."};
  }
  std::string description() const override {
    return "Write content to a file. Creates the file if it doesn't exist, overwrites if it does. "
           "Automatically creates parent directories.";
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"path":{"type":"string","description":"Path to the file to write (relative or absolute)"},"content":{"type":"string","description":"Content to write to the file"}},"required":["path","content"]})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&, const ToolExecutionContext& context) override {
    detail::checkCancelled(cancel);
    const std::string inputPath = detail::requireString(args, "path");
    const std::string content = detail::requireString(args, "content");
    const fs::path effectiveCwd = context.cwd.empty() ? cwd_ : context.cwd;
    const fs::path absPath = detail::resolveToCwd(inputPath, effectiveCwd);
    const fs::path dir = absPath.parent_path();
    if (!dir.empty()) {
      std::error_code ec;
      fs::create_directories(dir, ec);
      if (ec) {
        throw std::runtime_error("Could not create directory: " + dir.string() + ". " +
                                 ec.message());
      }
    }
    detail::checkCancelled(cancel);
    detail::writeFileBytes(absPath, content);
    detail::checkCancelled(cancel);
    ToolResult result;
    result.content.push_back(ContentBlock::makeText("Successfully wrote to " + inputPath));
    return result;
  }

 private:
  fs::path cwd_;
};

}  // namespace

std::shared_ptr<pi::agent::Tool> createWriteTool(std::filesystem::path cwd) {
  return std::make_shared<WriteTool>(std::move(cwd));
}

}  // namespace pi::tools
