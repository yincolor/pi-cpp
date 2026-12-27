#pragma once

#include <string>
#include <vector>

#include "pi/ai/types.hpp"

namespace pi::runtime::detail {

struct ProcessedFileArgs {
  std::string text;
  std::vector<pi::ai::ContentBlock> images;
};

// Process CLI @file arguments into text blocks and image attachments.
// Mirrors pi's file-processor: missing/unreadable files fail, empty files are
// skipped, text files are wrapped in <file name="...">...</file>, images are
// attached as base64 blocks with an empty <file> reference.
bool processFileArguments(const std::vector<std::string>& fileArgs, const std::string& cwd,
                          ProcessedFileArgs* out, std::string* error);

}  // namespace pi::runtime::detail
