#include "tui.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <reproc++/reproc.hpp>

#include "auth_cli.hpp"
#include "changelog.hpp"
#include "clipboard.hpp"
#include "pi_changelog.hpp"
#include "ecosystem_cli.hpp"
#include "keybindings.hpp"
#include "md4c.h"
extern "C" {
#include "entity.h"
}
#include "pi/ai/image.hpp"
#include "pi/ai/json.hpp"
#include "pi/session/prompt_history.hpp"
#include "prompt_history_store.hpp"
#include "session_resolve.hpp"
#include "stdio_json.hpp"

#ifdef PI_CPP_HAVE_FTXUI
#include "ftxui/component/app.hpp"
#include "ftxui/component/component.hpp"
#include "ftxui/component/component_options.hpp"
#include "ftxui/component/event.hpp"
#include "ftxui/dom/elements.hpp"
#endif

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

std::string contentText(const Json& content) {
  if (content.isString()) return content.asString();
  std::string text;
  if (!content.isArray()) return text;
  for (const auto& block : content.asArray()) {
    if (!block.isObject()) continue;
    const std::string type = block.stringOr("type");
    if (type == "text") {
      text += block.stringOr("text");
    } else if (type == "image") {
      const std::string mime = block.stringOr("mimeType");
      if (!text.empty() && text.back() != '\n') text += "\n";
      text += "[image";
      if (!mime.empty()) text += ": " + mime;
      if (block.has("width") && block.has("height")) {
        text += " " + std::to_string(block.intOr("width", 0)) + "x" +
                std::to_string(block.intOr("height", 0));
      }
      text += "]";
    }
  }
  return text;
}

std::string messageText(const Json& message) {
  if (!message.isObject()) return "";
  if (const Json* content = message.find("content")) return contentText(*content);
  return "";
}

std::string truncateText(const std::string& text, size_t maxChars) {
  if (text.size() <= maxChars) return text;
  return text.substr(0, maxChars) + "\n...[" + std::to_string(text.size() - maxChars) +
         " more characters truncated in TUI]";
}

std::string trim(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string base64Encode(const std::string& input) {
  static const char* table =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((input.size() + 2) / 3) * 4);
  size_t index = 0;
  while (index + 2 < input.size()) {
    const unsigned int value =
        (static_cast<unsigned char>(input[index]) << 16) |
        (static_cast<unsigned char>(input[index + 1]) << 8) |
        static_cast<unsigned char>(input[index + 2]);
    out.push_back(table[(value >> 18) & 63]);
    out.push_back(table[(value >> 12) & 63]);
    out.push_back(table[(value >> 6) & 63]);
    out.push_back(table[value & 63]);
    index += 3;
  }
  if (index < input.size()) {
    unsigned int value = static_cast<unsigned char>(input[index]) << 16;
    if (index + 1 < input.size()) {
      value |= static_cast<unsigned char>(input[index + 1]) << 8;
    }
    out.push_back(table[(value >> 18) & 63]);
    out.push_back(table[(value >> 12) & 63]);
    out.push_back(index + 1 < input.size() ? table[(value >> 6) & 63] : '=');
    out.push_back('=');
  }
  return out;
}

std::string oneLinePreview(const std::string& text, size_t maxChars) {
  std::string value;
  for (char c : text) {
    if (c == '\n' || c == '\r' || c == '\t') {
      if (!value.empty() && value.back() != ' ') value.push_back(' ');
    } else {
      value.push_back(c);
    }
  }
  value = trim(value);
  if (value.size() > maxChars) value = value.substr(0, maxChars) + "...";
  return value;
}

fs::path defaultConfigDirForTui() {
  const char* overrideDir = std::getenv("PI_CPP_AGENT_DIR");
  if (overrideDir && *overrideDir) return fs::path(overrideDir);
#ifdef _WIN32
  const char* appData = std::getenv("APPDATA");
  if (appData && *appData) return fs::path(appData) / "pi-cpp";
  const char* home = std::getenv("USERPROFILE");
  if (home && *home) return fs::path(home) / ".config" / "pi-cpp";
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) return fs::path(xdg) / "pi-cpp";
  const char* home = std::getenv("HOME");
  if (home && *home) return fs::path(home) / ".config" / "pi-cpp";
#endif
  return fs::path("pi-cpp");
}

fs::path resolveExecutable(const std::string& executablePath) {
#ifndef _WIN32
  std::error_code ec;
  const fs::path self = fs::read_symlink("/proc/self/exe", ec);
  if (!ec) return self;
#endif
  fs::path path(executablePath);
  if (path.is_relative()) {
    const fs::path candidate = fs::path(".") / path;
    std::error_code ec;
    if (fs::is_regular_file(candidate, ec)) return fs::absolute(candidate, ec);
  }
  return path;
}

std::vector<std::string> buildRpcArgs(const CliOptions& options) {
  std::vector<std::string> args;
  args.push_back("--mode");
  args.push_back("rpc");
  auto add = [&](const std::string& flag, const std::string& value) {
    if (value.empty()) return;
    args.push_back(flag);
    args.push_back(value);
  };
  add("--agent-dir", options.agentDir);
  add("--provider", options.provider);
  add("--model", options.model);
  add("--thinking", options.thinking);
  add("--api-key", options.apiKey);
  add("--system-prompt", options.systemPrompt);
  for (const auto& value : options.appendSystemPrompt) add("--append-system-prompt", value);
  for (const auto& value : options.skillPaths) add("--skill", value);
  for (const auto& value : options.promptTemplatePaths) add("--prompt-template", value);
  for (const auto& value : options.extensionPaths) add("--extension", value);
  for (const auto& value : options.themePaths) add("--theme", value);
  add("--use-theme", options.useTheme);
  if (options.noThemes) args.push_back("--no-themes");
  add("--tui-mode", options.tuiMode);
  add("--session", options.sessionPath);
  add("--session-id", options.sessionId);
  add("--session-dir", options.sessionDir);
  add("--name", options.sessionName);
  if (options.continueRecent) args.push_back("--continue");
  if (!options.forkSession.empty()) {
    args.push_back("--fork");
    args.push_back(options.forkSession);
  }
  if (options.noSession) args.push_back("--no-session");
  if (options.verbose) args.push_back("--verbose");
  if (options.noExtensions) args.push_back("--no-extensions");
  if (options.noMcp) args.push_back("--no-mcp");
  if (options.noSkills) args.push_back("--no-skills");
  if (options.noPromptTemplates) args.push_back("--no-prompt-templates");
  if (options.noContextFiles) args.push_back("--no-context-files");
  if (options.projectTrustOverride.has_value()) {
    args.push_back(*options.projectTrustOverride ? "--approve" : "--no-approve");
  }
  if (!options.toolPatterns.empty()) {
    std::string joined;
    for (size_t i = 0; i < options.toolPatterns.size(); ++i) {
      if (i) joined += ",";
      joined += options.toolPatterns[i];
    }
    args.push_back("--tools");
    args.push_back(joined);
  }
  if (!options.excludeToolPatterns.empty()) {
    std::string joined;
    for (size_t i = 0; i < options.excludeToolPatterns.size(); ++i) {
      if (i) joined += ",";
      joined += options.excludeToolPatterns[i];
    }
    args.push_back("--exclude-tools");
    args.push_back(joined);
  }
  if (options.noTools) args.push_back("--no-tools");
  if (options.noBuiltinTools) args.push_back("--no-builtin-tools");
  if (!options.modelPatterns.empty()) {
    std::string joined;
    for (size_t i = 0; i < options.modelPatterns.size(); ++i) {
      if (i) joined += ",";
      joined += options.modelPatterns[i];
    }
    args.push_back("--models");
    args.push_back(joined);
  }
  add("--max-turns", options.maxTurnsInput);
  add("--max-cost", options.maxCostInput);
  add("--output-schema", options.outputSchema);
  return args;
}

}  // namespace

#ifdef PI_CPP_HAVE_FTXUI

namespace {

using namespace ftxui;

constexpr int kSelectPageSize = 8;
constexpr int kSelectorPageSize = 10;

enum class NativeImageProtocol { HalfBlock, Kitty, Iterm2 };

NativeImageProtocol detectNativeImageProtocol() {
  auto env = [](const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
  };
  std::string override = env("PI_TUI_IMAGE_PROTOCOL");
  for (char& c : override) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (override == "halfblock" || override == "half" || override == "none" || override == "off") {
    return NativeImageProtocol::HalfBlock;
  }
  if (override == "kitty") return NativeImageProtocol::Kitty;
  if (override == "iterm2" || override == "iterm") return NativeImageProtocol::Iterm2;
  const std::string term = env("TERM");
  const std::string termProgram = env("TERM_PROGRAM");
  const std::string lcTerminal = env("LC_TERMINAL");
  if (!env("KITTY_WINDOW_ID").empty() || term.find("kitty") != std::string::npos ||
      env("TERM") == "xterm-ghostty" || !env("WEZTERM_EXECUTABLE").empty()) {
    return NativeImageProtocol::Kitty;
  }
  if (termProgram == "iTerm.app" || lcTerminal == "iTerm2" ||
      termProgram == "WezTerm" || termProgram == "ghostty") {
    return NativeImageProtocol::Iterm2;
  }
  return NativeImageProtocol::HalfBlock;
}

bool isEnterEvent(const Event& event) {
  return event == Event::CtrlM;
}

std::string keyDataFromEvent(const Event& event) {
  if (event == Event::Escape) return "\x1b";
  if (event == Event::ArrowUp) return "\x1b[A";
  if (event == Event::ArrowDown) return "\x1b[B";
  if (event == Event::ArrowRight) return "\x1b[C";
  if (event == Event::ArrowLeft) return "\x1b[D";
  if (isEnterEvent(event) || event == Event::Return) return "\r";
  if (event == Event::Tab) return "\t";
  if (event == Event::Backspace) return "\x7f";
  const std::string input = event.input();
  return input;
}

std::string extensionShortcutKey(const std::string& data) {
  if (data.size() == 1) {
    const unsigned char c = static_cast<unsigned char>(data[0]);
    if (c >= 1 && c <= 26) {
      return "ctrl+" + std::string(1, static_cast<char>('a' + c - 1));
    }
  }
  if (data == "\r") return "enter";
  if (data == "\t") return "tab";
  if (data == "\x1b") return "escape";
  if (data == "\x7f") return "backspace";
  return "";
}


std::string keyIdFromEvent(const Event& event) {
  if (event == Event::Escape) return "escape";
  if (event == Event::ArrowUp) return "up";
  if (event == Event::ArrowDown) return "down";
  if (event == Event::ArrowRight) return "right";
  if (event == Event::ArrowLeft) return "left";
  if (event == Event::CtrlM) return "enter";
  if (event == Event::Return || event == Event::Special("\x1b\r")) return "shift+enter";
  if (event == Event::Tab) return "tab";
  if (event == Event::Backspace) return "backspace";
  if (event == Event::PageUp) return "pageUp";
  if (event == Event::PageDown) return "pageDown";
  if (event == Event::Home) return "home";
  if (event == Event::End) return "end";
  const std::string input = event.input();
  if (input.empty()) return "";
  if (input.size() > 1) {
    if (input == "\x1b[A") return "up";
    if (input == "\x1b[B") return "down";
    if (input == "\x1b[C") return "right";
    if (input == "\x1b[D") return "left";
    // xterm-style modifier sequences: Alt+Arrow is `\x1b[1;3<dir>`.
    if (input == "\x1b[1;3A") return "alt+up";
    if (input == "\x1b[1;3B") return "alt+down";
    if (input == "\x1b[1;3C") return "alt+right";
    if (input == "\x1b[1;3D") return "alt+left";
    if (input == "\x1b[1;5A") return "shift+alt+up";
    if (input == "\x1b[1;5B") return "shift+alt+down";
    if (input == "\x1b[5~") return "pageUp";
    if (input == "\x1b[6~") return "pageDown";
    if (input == "\x1b[H" || input == "\x1b[1~") return "home";
    if (input == "\x1b[F" || input == "\x1b[4~") return "end";
    if (input == "\x1b[3~") return "delete";
    if (input == "\x1b[Z") return "shift+tab";
    return "";
  }
  const unsigned char c = static_cast<unsigned char>(input[0]);
  if (c == '\r') return "enter";
  if (c == '\n') return "ctrl+j";
  if (c == '\t') return "tab";
  if (c == 0x1b) return "escape";
  if (c == 0x7f || c == 8) return "backspace";
  if (c >= 1 && c <= 26) {
    return "ctrl+" + std::string(1, static_cast<char>('a' + c - 1));
  }
  if (c >= 'A' && c <= 'Z') {
    return "shift+" + std::string(1, static_cast<char>(std::tolower(c)));
  }
  if (c >= 32 && c < 127) {
    char ch = static_cast<char>(c);
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return std::string(1, ch);
  }
  return "";
}

namespace {

struct MarkdownStyle {
  bool bold = false;
  bool italic = false;
  bool code = false;
  bool link = false;
  bool strike = false;
  bool underline = false;
  bool heading = false;
  bool tableHeader = false;
};

struct MarkdownPiece {
  std::string text;
  MarkdownStyle style;
};

struct MarkdownWord {
  std::vector<MarkdownPiece> pieces;
};

struct MarkdownListState {
  bool ordered = false;
  unsigned next = 1;
  bool tight = true;
};

struct MarkdownItemState {
  std::string marker;
  std::string continuation;
  bool firstLine = true;
};

struct MarkdownLinkState {
  std::string href;
  std::string visible;
  bool image = false;
};

bool sameMarkdownStyle(const MarkdownStyle& a, const MarkdownStyle& b) {
  return a.bold == b.bold && a.italic == b.italic && a.code == b.code &&
         a.link == b.link && a.strike == b.strike && a.underline == b.underline &&
         a.heading == b.heading && a.tableHeader == b.tableHeader;
}

void appendUtf8Codepoint(std::string& out, unsigned cp) {
  if (cp <= 0x7f) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7ff) {
    out.push_back(static_cast<char>(0xc0 | ((cp >> 6) & 0x1f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp <= 0xffff) {
    out.push_back(static_cast<char>(0xe0 | ((cp >> 12) & 0xf)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp <= 0x10ffff) {
    out.push_back(static_cast<char>(0xf0 | ((cp >> 18) & 0x7)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  }
}

std::string decodeMarkdownEntity(const MD_CHAR* raw, size_t size) {
  if (!raw || size < 3 || raw[0] != '&' || raw[size - 1] != ';') {
    return raw ? std::string(raw, size) : std::string();
  }
  if (size > 3 && raw[1] == '#') {
    unsigned cp = 0;
    bool valid = true;
    size_t i = 2;
    if (i < size - 1 && (raw[i] == 'x' || raw[i] == 'X')) {
      ++i;
      if (i >= size - 1) valid = false;
      for (; valid && i < size - 1; ++i) {
        const char c = raw[i];
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
        else valid = false;
        if (valid) cp = cp * 16 + digit;
        if (cp > 0x10ffff) valid = false;
      }
    } else {
      for (; valid && i < size - 1; ++i) {
        const char c = raw[i];
        if (c < '0' || c > '9') {
          valid = false;
          break;
        }
        cp = cp * 10 + static_cast<unsigned>(c - '0');
        if (cp > 0x10ffff) valid = false;
      }
    }
    if (valid && cp > 0) {
      std::string out;
      appendUtf8Codepoint(out, cp);
      return out;
    }
    return std::string(raw, size);
  }
  const ENTITY* entity = entity_lookup(raw, size);
  if (!entity) return std::string(raw, size);
  std::string out;
  if (entity->codepoints[0]) appendUtf8Codepoint(out, entity->codepoints[0]);
  if (entity->codepoints[1]) appendUtf8Codepoint(out, entity->codepoints[1]);
  return out;
}

std::string decodeMarkdownAttribute(const MD_ATTRIBUTE& attr) {
  if (!attr.text || attr.size == 0) return "";
  if (!attr.substr_offsets || !attr.substr_types) {
    return std::string(attr.text, attr.size);
  }
  std::string out;
  for (int i = 0; attr.substr_offsets[i] < attr.size; ++i) {
    const MD_OFFSET off = attr.substr_offsets[i];
    const MD_SIZE len = attr.substr_offsets[i + 1] - off;
    if (attr.substr_types[i] == MD_TEXT_ENTITY) {
      out += decodeMarkdownEntity(attr.text + off, len);
    } else if (attr.substr_types[i] != MD_TEXT_NULLCHAR) {
      out.append(attr.text + off, len);
    }
  }
  return out;
}

int markdownDisplayWidth(const std::string& value) {
  int width = 0;
  for (size_t i = 0; i < value.size();) {
    const unsigned char c = static_cast<unsigned char>(value[i]);
    if (c < 0x80) {
      ++i;
      ++width;
    } else if ((c & 0xe0) == 0xc0) {
      i += 2;
      ++width;
    } else if ((c & 0xf0) == 0xe0) {
      i += 3;
      width += (c == 0xe2 && i <= value.size() &&
                (static_cast<unsigned char>(value[i - 2]) == 0x98 ||
                 static_cast<unsigned char>(value[i - 2]) == 0x99))
                   ? 2
                   : 1;
    } else {
      i += 4;
      ++width;
    }
  }
  return width;
}

Element markdownStyledText(const std::string& value, const MarkdownStyle& style) {
  Element element = text(value);
  if (style.bold) element = element | bold;
  if (style.italic) element = element | italic;
  if (style.underline) element = element | underlined;
  if (style.strike) element = element | strikethrough;
  if (style.code) element = element | color(Color::Yellow);
  if (style.link) element = element | color(Color::Blue) | underlined;
  if (style.heading) element = element | color(Color::Cyan);
  if (style.tableHeader) element = element | color(Color::Cyan);
  return element;
}

class MarkdownRenderer {
 public:
  Elements render(const std::string& markdown) {
    MD_PARSER parser = {};
    parser.abi_version = 0;
    parser.flags = MD_DIALECT_GITHUB | MD_FLAG_COLLAPSEWHITESPACE | MD_FLAG_NOHTML;
    parser.enter_block = &MarkdownRenderer::enterBlockCb;
    parser.leave_block = &MarkdownRenderer::leaveBlockCb;
    parser.enter_span = &MarkdownRenderer::enterSpanCb;
    parser.leave_span = &MarkdownRenderer::leaveSpanCb;
    parser.text = &MarkdownRenderer::textCb;
    md_parse(markdown.data(), static_cast<MD_SIZE>(markdown.size()), &parser, this);
    flushLine();
    if (out_.empty()) out_.push_back(text(""));
    return std::move(out_);
  }

 private:
  static int enterBlockCb(MD_BLOCKTYPE type, void* detail, void* user) {
    return static_cast<MarkdownRenderer*>(user)->enterBlock(type, detail);
  }
  static int leaveBlockCb(MD_BLOCKTYPE type, void* detail, void* user) {
    return static_cast<MarkdownRenderer*>(user)->leaveBlock(type, detail);
  }
  static int enterSpanCb(MD_SPANTYPE type, void* detail, void* user) {
    return static_cast<MarkdownRenderer*>(user)->enterSpan(type, detail);
  }
  static int leaveSpanCb(MD_SPANTYPE type, void* detail, void* user) {
    return static_cast<MarkdownRenderer*>(user)->leaveSpan(type, detail);
  }
  static int textCb(MD_TEXTTYPE type, const MD_CHAR* textPtr, MD_SIZE size, void* user) {
    return static_cast<MarkdownRenderer*>(user)->onText(type, textPtr, size);
  }

  MarkdownStyle currentStyle() const {
    MarkdownStyle result = style_;
    if (headingLevel_ > 0) {
      result.bold = true;
      result.heading = true;
    }
    if (tableHeaderCell_) result.bold = true;
    return result;
  }

  void finishWord() {
    if (!currentWord_.pieces.empty()) {
      words_.push_back(std::move(currentWord_));
      currentWord_ = MarkdownWord();
    }
  }

  void appendPiece(const std::string& value, const MarkdownStyle& style) {
    if (value.empty()) return;
    if (!currentWord_.pieces.empty() &&
        sameMarkdownStyle(currentWord_.pieces.back().style, style)) {
      currentWord_.pieces.back().text += value;
    } else {
      currentWord_.pieces.push_back(MarkdownPiece{value, style});
    }
  }

  void appendText(const std::string& input, bool preserveSpaces = false,
                  const MarkdownStyle* overrideStyle = nullptr) {
    if (input.empty()) return;
    const MarkdownStyle style = overrideStyle ? *overrideStyle : currentStyle();
    if (!links_.empty() && !overrideStyle) links_.back().visible += input;
    if (preserveSpaces) {
      appendPiece(input, style);
      return;
    }
    for (char ch : input) {
      if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        finishWord();
      } else {
        appendPiece(std::string(1, ch), style);
      }
    }
  }

  std::string linePrefix() const {
    std::string prefix;
    for (int i = 0; i < quoteDepth_; ++i) prefix += "│ ";
    if (!items_.empty()) {
      for (size_t i = 0; i + 1 < items_.size(); ++i) prefix += items_[i].continuation;
      prefix += items_.back().firstLine ? items_.back().marker : items_.back().continuation;
    }
    return prefix;
  }

  void markLineEmitted() {
    if (!items_.empty()) items_.back().firstLine = false;
  }

  void flushLine() {
    finishWord();
    if (words_.empty()) return;
    bool singleStyle = true;
    MarkdownStyle uniformStyle;
    for (size_t i = 0; i < words_.size(); ++i) {
      if (words_[i].pieces.size() != 1) {
        singleStyle = false;
        break;
      }
      if (i == 0) {
        uniformStyle = words_[i].pieces.front().style;
      } else if (!sameMarkdownStyle(uniformStyle, words_[i].pieces.front().style)) {
        singleStyle = false;
        break;
      }
    }
    Element content;
    const std::string prefix = linePrefix();
    if (singleStyle && uniformStyle.heading) {
      std::string joined;
      for (const auto& word : words_) {
        if (!joined.empty()) joined += ' ';
        joined += word.pieces.front().text;
      }
      words_.clear();
      content = markdownStyledText(joined, uniformStyle);
      if (prefix.empty()) {
        out_.push_back(std::move(content));
      } else {
        out_.push_back(hbox({text(prefix), std::move(content) | flex}));
      }
      markLineEmitted();
      return;
    }
    Elements parts;
    parts.reserve(words_.size());
    for (const auto& word : words_) {
      if (word.pieces.size() == 1) {
        parts.push_back(markdownStyledText(word.pieces.front().text, word.pieces.front().style));
      } else {
        Elements pieces;
        pieces.reserve(word.pieces.size());
        for (const auto& piece : word.pieces) {
          pieces.push_back(markdownStyledText(piece.text, piece.style));
        }
        parts.push_back(hbox(std::move(pieces)));
      }
    }
    words_.clear();
    static const FlexboxConfig config = FlexboxConfig().SetGap(1, 0);
    content = flexbox(std::move(parts), config);
    if (prefix.empty()) {
      out_.push_back(std::move(content));
    } else {
      out_.push_back(hbox({text(prefix), std::move(content) | flex}));
    }
    markLineEmitted();
  }

  void emitBlank() {
    flushLine();
    out_.push_back(text(""));
  }

  int enterBlock(MD_BLOCKTYPE type, void* detail) {
    switch (type) {
      case MD_BLOCK_QUOTE:
        ++quoteDepth_;
        break;
      case MD_BLOCK_UL:
        flushLine();
        lists_.push_back(MarkdownListState{false, 1,
                                           detail ? static_cast<MD_BLOCK_UL_DETAIL*>(detail)->is_tight != 0
                                                  : true});
        break;
      case MD_BLOCK_OL: {
        flushLine();
        const auto* ol = static_cast<MD_BLOCK_OL_DETAIL*>(detail);
        lists_.push_back(MarkdownListState{true, ol ? ol->start : 1,
                                           ol ? ol->is_tight != 0 : true});
        break;
      }
      case MD_BLOCK_LI: {
        flushLine();
        const auto* li = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
        MarkdownItemState item;
        if (li && li->is_task) {
          item.marker = li->task_mark == ' ' ? "☐ " : "☑ ";
        } else if (!lists_.empty() && lists_.back().ordered) {
          item.marker = std::to_string(lists_.back().next++) + ". ";
        } else {
          item.marker = "• ";
        }
        const int width = std::max(2, markdownDisplayWidth(item.marker));
        item.continuation.assign(static_cast<size_t>(width), ' ');
        item.firstLine = true;
        items_.push_back(std::move(item));
        break;
      }
      case MD_BLOCK_HR:
        flushLine();
        out_.push_back(text("────────") | color(Color::GrayDark));
        break;
      case MD_BLOCK_H: {
        const auto* h = static_cast<MD_BLOCK_H_DETAIL*>(detail);
        headingLevel_ = h ? static_cast<int>(h->level) : 1;
        break;
      }
      case MD_BLOCK_CODE:
        inCode_ = true;
        codeBuffer_.clear();
        break;
      case MD_BLOCK_TABLE:
        inTable_ = true;
        break;
      case MD_BLOCK_TR:
        flushLine();
        tableRowHasCell_ = false;
        break;
      case MD_BLOCK_TH:
        if (tableRowHasCell_) appendText(" │ ", false);
        tableRowHasCell_ = true;
        tableHeaderCell_ = true;
        break;
      case MD_BLOCK_TD:
        if (tableRowHasCell_) appendText(" │ ", false);
        tableRowHasCell_ = true;
        tableHeaderCell_ = false;
        break;
      case MD_BLOCK_P:
        flushLine();
        break;
      default:
        break;
    }
    return 0;
  }

  int leaveBlock(MD_BLOCKTYPE type, void* detail) {
    (void)detail;
    switch (type) {
      case MD_BLOCK_QUOTE:
        flushLine();
        if (quoteDepth_ > 0) --quoteDepth_;
        break;
      case MD_BLOCK_UL:
      case MD_BLOCK_OL:
        flushLine();
        if (!lists_.empty()) lists_.pop_back();
        if (items_.empty() && quoteDepth_ == 0) emitBlank();
        break;
      case MD_BLOCK_LI:
        flushLine();
        if (!items_.empty()) items_.pop_back();
        break;
      case MD_BLOCK_HR:
        if (items_.empty() && quoteDepth_ == 0) emitBlank();
        break;
      case MD_BLOCK_H:
        flushLine();
        headingLevel_ = 0;
        if (items_.empty() && quoteDepth_ == 0) emitBlank();
        break;
      case MD_BLOCK_CODE: {
        inCode_ = false;
        std::vector<std::string> lines;
        std::string line;
        for (char ch : codeBuffer_) {
          if (ch == '\n') {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
            line.clear();
          } else {
            line.push_back(ch);
          }
        }
        if (!line.empty()) {
          if (line.back() == '\r') line.pop_back();
          lines.push_back(line);
        }
        codeBuffer_.clear();
        for (const auto& codeLine : lines) {
          const std::string prefix = linePrefix();
          if (prefix.empty()) {
            out_.push_back(text(codeLine) | color(Color::GrayLight));
          } else {
            out_.push_back(hbox({text(prefix), text(codeLine) | color(Color::GrayLight)}));
          }
          markLineEmitted();
        }
        if (items_.empty() && quoteDepth_ == 0) emitBlank();
        break;
      }
      case MD_BLOCK_TABLE:
        flushLine();
        inTable_ = false;
        tableHeaderCell_ = false;
        tableRowHasCell_ = false;
        if (items_.empty() && quoteDepth_ == 0) emitBlank();
        break;
      case MD_BLOCK_TR:
        flushLine();
        break;
      case MD_BLOCK_P:
        flushLine();
        if (items_.empty() && quoteDepth_ == 0 && !inTable_) emitBlank();
        break;
      default:
        break;
    }
    return 0;
  }

  int enterSpan(MD_SPANTYPE type, void* detail) {
    styleStack_.push_back(style_);
    switch (type) {
      case MD_SPAN_EM:
        style_.italic = true;
        break;
      case MD_SPAN_STRONG:
        style_.bold = true;
        break;
      case MD_SPAN_CODE:
        style_.code = true;
        break;
      case MD_SPAN_DEL:
        style_.strike = true;
        break;
      case MD_SPAN_U:
        style_.underline = true;
        break;
      case MD_SPAN_A: {
        const auto* a = static_cast<MD_SPAN_A_DETAIL*>(detail);
        style_.link = true;
        links_.push_back(MarkdownLinkState{a ? decodeMarkdownAttribute(a->href) : "", "", false});
        break;
      }
      case MD_SPAN_IMG: {
        const auto* img = static_cast<MD_SPAN_IMG_DETAIL*>(detail);
        style_.link = true;
        links_.push_back(MarkdownLinkState{img ? decodeMarkdownAttribute(img->src) : "", "", true});
        break;
      }
      default:
        break;
    }
    return 0;
  }

  int leaveSpan(MD_SPANTYPE type, void* detail) {
    (void)detail;
    const bool isLink = type == MD_SPAN_A || type == MD_SPAN_IMG;
    std::string href;
    std::string visible;
    bool image = false;
    if (isLink && !links_.empty()) {
      href = links_.back().href;
      visible = links_.back().visible;
      image = links_.back().image;
      links_.pop_back();
    }
    style_ = styleStack_.empty() ? MarkdownStyle() : styleStack_.back();
    if (!styleStack_.empty()) styleStack_.pop_back();
    if (isLink) {
      if (visible.empty() && !href.empty()) {
        appendText(href);
      } else if (!href.empty() && visible != href) {
        MarkdownStyle urlStyle = currentStyle();
        urlStyle.link = false;
        urlStyle.underline = false;
        appendText((image ? " [" : " (") + href + (image ? "]" : ")"), false, &urlStyle);
      }
    }
    return 0;
  }

  int onText(MD_TEXTTYPE type, const MD_CHAR* textPtr, MD_SIZE size) {
    if (inCode_) {
      if (textPtr && size) codeBuffer_.append(textPtr, size);
      return 0;
    }
    const std::string value = textPtr ? std::string(textPtr, size) : std::string();
    switch (type) {
      case MD_TEXT_BR:
      case MD_TEXT_SOFTBR:
        flushLine();
        return 0;
      case MD_TEXT_NULLCHAR:
        return 0;
      case MD_TEXT_ENTITY: {
        const std::string decoded = decodeMarkdownEntity(textPtr, size);
        appendText(decoded);
        return 0;
      }
      case MD_TEXT_CODE: {
        const MarkdownStyle style = currentStyle();
        appendText(value, true, &style);
        return 0;
      }
      case MD_TEXT_HTML:
      case MD_TEXT_LATEXMATH:
        return 0;
      default:
        appendText(value, currentStyle().code);
        return 0;
    }
  }

  Elements out_;
  std::vector<MarkdownListState> lists_;
  std::vector<MarkdownItemState> items_;
  int quoteDepth_ = 0;
  int headingLevel_ = 0;
  bool inCode_ = false;
  bool inTable_ = false;
  bool tableHeaderCell_ = false;
  bool tableRowHasCell_ = false;
  std::string codeBuffer_;
  MarkdownStyle style_;
  std::vector<MarkdownStyle> styleStack_;
  std::vector<MarkdownLinkState> links_;
  std::vector<MarkdownWord> words_;
  MarkdownWord currentWord_;
};

}  // namespace

Elements markdownElements(const std::string& markdown) {
  MarkdownRenderer renderer;
  return renderer.render(markdown);
}
struct TranscriptItem {
  std::string role;  // "user" | "assistant" | "tool" | "error" | "system" | "custom" | "notice"
  std::string text;
  std::string thinking;
  std::string toolName;
  std::string toolCallId;
  std::string customType;
  Json raw = Json();
  std::vector<Json> images;
  bool streaming = false;
  bool isError = false;
  bool toolHasResult = false;
  // Set when another tool (for example a codemode script) made this call.
  std::string parentToolCallId;
};

struct PendingUi {
  bool active = false;
  std::string id;
  std::string method;
  std::string title;
  std::string message;
  std::vector<std::string> options;
  std::vector<std::string> allOptions;
  std::string search;
  int selected = 0;
  int scrollOffset = 0;
  bool inputModal = false;
  std::string savedDraft;
};

std::string lowerAscii(std::string value) {
  for (char& c : value) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return value;
}

// Shell-like command argument splitting: supports single/double quotes and
// backslash escapes so paths with spaces can be passed to /share, /bug, etc.
std::vector<std::string> splitCommandWords(const std::string& line) {
  std::vector<std::string> words;
  std::string current;
  bool inSingle = false;
  bool inDouble = false;
  bool escaped = false;
  bool hasToken = false;
  for (char c : line) {
    if (escaped) {
      current.push_back(c);
      hasToken = true;
      escaped = false;
      continue;
    }
    if (inSingle) {
      if (c == '\'') inSingle = false;
      else current.push_back(c);
      hasToken = true;
      continue;
    }
    if (inDouble) {
      if (c == '"') inDouble = false;
      else if (c == '\\') escaped = true;
      else current.push_back(c);
      hasToken = true;
      continue;
    }
    if (c == '\\') {
      escaped = true;
      hasToken = true;
    } else if (c == '\'') {
      inSingle = true;
      hasToken = true;
    } else if (c == '"') {
      inDouble = true;
      hasToken = true;
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      if (hasToken) {
        words.push_back(current);
        current.clear();
        hasToken = false;
      }
    } else {
      current.push_back(c);
      hasToken = true;
    }
  }
  if (escaped) current.push_back('\\');
  if (hasToken) words.push_back(current);
  return words;
}

// ---------------------------------------------------------------------------
// /scoped-models selection model
//
// Mirrors upstream `ScopedModelsSelectorComponent`: the enabled set is either
// "all" (upstream's null state) or an ordered list of `provider/id` keys.
// ---------------------------------------------------------------------------

std::string scopedModelProvider(const std::string& key) {
  const size_t sep = key.find('/');
  return sep == std::string::npos ? std::string() : key.substr(0, sep);
}

// Matches a configured scope pattern against a `provider/id` key. Patterns may
// carry a thinking-level suffix (`provider/id:high`) and may be provider globs
// (`provider/*`).
bool scopedModelPatternMatches(const std::string& pattern, const std::string& key) {
  std::string base = pattern;
  const size_t colon = base.rfind(':');
  if (colon != std::string::npos && base.find('/', colon) == std::string::npos) {
    base = base.substr(0, colon);
  }
  if (base == key) return true;
  if (base.size() > 2 && base.compare(base.size() - 2, 2, "/*") == 0) {
    return scopedModelProvider(key) == base.substr(0, base.size() - 2);
  }
  return false;
}

bool scopedListContains(const std::vector<std::string>& list, const std::string& key) {
  return std::find(list.begin(), list.end(), key) != list.end();
}

// Upstream `normalizeEnabled`: an explicit list covering every model collapses
// back to the "all enabled" state.
bool scopedListCoversAll(const std::vector<std::string>& enabled,
                         const std::vector<std::string>& all) {
  if (enabled.size() != all.size()) return false;
  for (const auto& key : all) {
    if (!scopedListContains(enabled, key)) return false;
  }
  return true;
}

// Case-insensitive subsequence match, used as the /scoped-models search filter.
bool scopedSearchMatches(const std::string& needle, const std::string& haystack) {
  if (needle.empty()) return true;
  size_t pos = 0;
  for (const char c : haystack) {
    if (pos < needle.size() &&
        std::tolower(static_cast<unsigned char>(c)) ==
            std::tolower(static_cast<unsigned char>(needle[pos]))) {
      ++pos;
    }
  }
  return pos == needle.size();
}

struct SelectorItem {
  std::string label;
  std::string value;
  std::string secondary;
  bool disabled = false;
};

struct Selector {
  bool active = false;
  bool readOnly = false;
  std::string kind;
  std::string title;
  std::vector<SelectorItem> items;
  int selected = 0;
  int scrollOffset = 0;
};

struct LoginPrompt {
  bool active = true;
  bool select = false;
  bool secret = false;
  bool fresh = true;
  std::string title;
  std::string message;
  std::vector<AuthSelectOption> options;
  int selected = 0;
  bool done = false;
  bool cancelled = false;
  std::string value;
};

struct LoginState {
  bool active = false;
  bool cancelRequested = false;
  std::string provider;
  std::string status;
  std::vector<std::string> lines;
  std::shared_ptr<LoginPrompt> prompt;
};

std::string formatDecimal(double value) {
  std::ostringstream stream;
  stream.setf(std::ios::fixed);
  stream.precision(2);
  stream << value;
  return stream.str();
}

std::string imagePlaceholderText(const Json& block, int width = 0, int height = 0) {
  const std::string mime = block.stringOr("mimeType");
  if (width <= 0) width = static_cast<int>(block.intOr("width", 0));
  if (height <= 0) height = static_cast<int>(block.intOr("height", 0));
  std::string text = "[image";
  if (!mime.empty()) text += ": " + mime;
  if (width > 0 && height > 0) {
    text += " " + std::to_string(width) + "x" + std::to_string(height);
  }
  text += "]";
  return text;
}

void extractImageBlocks(const Json* content, std::vector<Json>* images) {
  if (!content || !content->isArray() || !images) return;
  for (const auto& block : content->asArray()) {
    if (!block.isObject()) continue;
    if (block.stringOr("type") == "image") images->push_back(block);
  }
}

std::string formatClassifierResult(const Json& result) {
  const Json* answers = result.find("answers");
  if (!answers || !answers->isObject()) return "";
  std::string out = "Classification";
  const std::string provider = result.stringOr("provider");
  const std::string model = result.stringOr("model");
  if (!model.empty()) {
    out += " (" + (provider.empty() ? std::string() : provider + "/") + model + ")";
  }
  out += ":";
  for (const auto& entry : answers->asObject()) {
    if (!entry.second.isObject()) continue;
    const Json& answer = entry.second;
    const std::string type = answer.stringOr("type");
    out += "\n  " + entry.first + ": ";
    if (type == "choice") {
      out += "choice=" + answer.stringOr("choice");
      if (const Json* probabilities = answer.find("probabilities");
          probabilities && probabilities->isObject()) {
        out += " [";
        bool first = true;
        for (const auto& probability : probabilities->asObject()) {
          if (!first) out += ", ";
          first = false;
          out += probability.first + "=" + formatDecimal(probability.second.asDouble());
        }
        out += "]";
      }
      if (const Json* confidence = answer.find("confidence");
          confidence && confidence->isNumber()) {
        out += " confidence=" + formatDecimal(confidence->asDouble());
      }
    } else if (type == "score") {
      out += "score=" + formatDecimal(answer.doubleOr("score", 0.0));
      if (const Json* confidence = answer.find("confidence");
          confidence && confidence->isNumber()) {
        out += " confidence=" + formatDecimal(confidence->asDouble());
      }
    } else {
      out += "probability=" + formatDecimal(answer.doubleOr("probability", 0.0));
    }
  }
  const std::string error = result.stringOr("errorMessage");
  if (!error.empty()) out += "\n  error: " + error;
  return out;
}

std::string toolResultDisplayText(const Json& result, const std::string& toolName,
                                  std::vector<Json>* images) {
  std::string displayText;
  if (result.isString()) {
    displayText = result.asString();
  } else if (result.isObject()) {
    const Json* content = result.find("content");
    if (content && content->isArray()) {
      for (const auto& block : content->asArray()) {
        if (!block.isObject()) continue;
        const std::string type = block.stringOr("type");
        if (type == "text") {
          if (!displayText.empty() && displayText.back() != '\n') displayText += "\n";
          displayText += block.stringOr("text");
        } else if (type == "image") {
          if (images) images->push_back(block);
          if (!displayText.empty() && displayText.back() != '\n') displayText += "\n";
          displayText += imagePlaceholderText(block);
        }
      }
    } else if (content && content->isString()) {
      displayText = content->asString();
    }
    if (toolName == "classify") {
      const Json* candidate = nullptr;
      Json parsed;
      if (const Json* details = result.find("details");
          details && details->isObject() && details->find("answers")) {
        candidate = details;
      } else {
        std::string parseError;
        Json maybe = Json::parse(trim(displayText), &parseError);
        if (parseError.empty() && maybe.isObject() && maybe.find("answers")) {
          parsed = std::move(maybe);
          candidate = &parsed;
        }
      }
      if (candidate) {
        const std::string formatted = formatClassifierResult(*candidate);
        if (!formatted.empty()) displayText = formatted;
      }
    }
    if (displayText.empty()) {
      if (const Json* details = result.find("details"); details && !details->isNull()) {
        displayText = details->dump();
      } else {
        displayText = result.dump();
      }
    }
  }
  return displayText;
}

void ensurePendingVisible(PendingUi& pending) {
  if (pending.selected < pending.scrollOffset) pending.scrollOffset = pending.selected;
  if (pending.selected >= pending.scrollOffset + kSelectPageSize) {
    pending.scrollOffset = pending.selected - kSelectPageSize + 1;
  }
  const int maxOffset =
      std::max(0, static_cast<int>(pending.options.size()) - kSelectPageSize);
  if (pending.scrollOffset > maxOffset) pending.scrollOffset = maxOffset;
  if (pending.scrollOffset < 0) pending.scrollOffset = 0;
}

void rebuildPendingSelectOptions(PendingUi& pending) {
  if (pending.allOptions.empty() && !pending.options.empty()) {
    pending.allOptions = pending.options;
  }
  const std::vector<std::string> source = pending.allOptions;
  const std::string query = lowerAscii(pending.search);
  pending.options.clear();
  for (const auto& option : source) {
    if (query.empty() || lowerAscii(option).find(query) != std::string::npos) {
      pending.options.push_back(option);
    }
  }
  pending.selected = 0;
  pending.scrollOffset = 0;
  ensurePendingVisible(pending);
}

void ensureSelectorVisible(Selector& selector) {
  if (selector.selected < selector.scrollOffset) selector.scrollOffset = selector.selected;
  if (selector.selected >= selector.scrollOffset + kSelectorPageSize) {
    selector.scrollOffset = selector.selected - kSelectorPageSize + 1;
  }
  const int maxOffset =
      std::max(0, static_cast<int>(selector.items.size()) - kSelectorPageSize);
  if (selector.scrollOffset > maxOffset) selector.scrollOffset = maxOffset;
  if (selector.scrollOffset < 0) selector.scrollOffset = 0;
}

struct SlashEntry {
  std::string name;
  std::string description;
};

struct TuiState {
  std::vector<TranscriptItem> items;
  // Startup-only transcript items (What's New / Extension Updates). Kept
  // separate because init_messages/sync_messages replaces `items`.
  std::vector<TranscriptItem> startupItems;
  bool collapseChangelog = false;
  std::string lastChangelogVersion;
  bool radiusIntroShown = false;
  std::map<std::string, std::string> extensionChangelogVersions;
  std::vector<PackageChangelogEntry> extensionChangelogs;
  std::string provider;
  std::string model;
  std::string thinking = "off";
  std::string sessionId;
  std::string sessionName;
  std::string sessionFile;
  std::string sessionDir;
  bool streaming = false;
  bool compacting = false;
  bool childExited = false;
  std::string notice;
  bool noticeError = false;
  std::string extensionStatus;
  std::vector<std::string> widgetLines;
  std::vector<std::string> footerLines;
  std::vector<std::string> headerLines;
  std::map<std::string, Json> renderCache;
  std::map<std::string, std::string> markdownCache;
  bool customActive = false;
  int64_t customId = 0;
  bool customOverlay = false;
  std::vector<std::string> customLines;
  bool terminalInputEnabled = false;
  bool customEditorEnabled = false;
  bool editorDirty = false;
  std::vector<std::string> editorLines;
  bool toolsExpanded = false;
  // `hideThinkingBlock`: never render thinking blocks (persisted setting).
  bool hideThinkingBlock = false;
  // `externalEditor`: Ctrl+G editor command; empty → $VISUAL/$EDITOR/nano.
  std::string externalEditor;
  // `doubleEscapeAction`: empty-editor double Escape behavior.
  std::string doubleEscapeAction = "tree";
  // `treeFilterMode`: default `/tree` filter from settings, and the active
  // selector-local filter (toggleable with app.tree.filter.* keys).
  std::string treeFilterModeSetting = "default";
  std::string treeFilterMode = "default";
  std::string treeSearch;
  bool treeSearchEditing = false;
  std::set<std::string> treeFolded;
  // `warnings`: display switches synced from get_ui_settings.
  bool warningsTrust = true;
  bool warningsSettings = true;
  bool warningsAnthropicExtraUsage = true;
  // Raw `get_tree` payload used to rebuild the filtered /tree selector.
  Json treeData = Json::array();
  // Timestamp of the previous empty-editor Escape for double-escape detection.
  std::chrono::steady_clock::time_point lastEscapeTime{};
  // `enabledModels`: model scope patterns shown as `[x]` in /scoped-models.
  std::vector<std::string> enabledModels;
  // Draft selection for the /scoped-models selector. `scopedModelsAll` is the
  // upstream "null" state (every model enabled); otherwise
  // `scopedModelsEnabled` holds the ordered list of enabled `provider/id` keys.
  bool scopedModelsAll = true;
  std::vector<std::string> scopedModelsEnabled;
  // Every known model key in catalog order (enableAll/clearAll operate on it).
  std::vector<std::string> scopedModelsAllKeys;
  // Model catalog entries (`provider/id` + display name) for /scoped-models.
  std::vector<std::pair<std::string, std::string>> scopedModelsCatalog;
  // Configured scope patterns that matched no available model; kept so saving
  // does not silently drop them (upstream keeps them as "unavailable" ids).
  std::vector<std::string> scopedModelsUnmatched;
  // Search filter for the /scoped-models selector.
  std::string scopedModelsSearch;
  // `/bug` flow: the user hint and the selected bundle options.
  std::string bugHint;
  bool bugIncludeTranscript = false;
  bool bugIncludeSummary = false;
  // `/import` path awaiting confirmation.
  std::string pendingImportPath;
  bool showImages = true;
  int64_t imageWidthCells = 60;
  // Effective `quietStartup`: "off" (header + details), "header" (header only),
  // "all" (no start-up output). `--verbose` overrides it at render time.
  std::string quietStartup = "off";
  bool workingVisible = true;
  std::string workingMessage;
  std::vector<std::string> workingFrames;
  int workingIntervalMs = 0;
  std::string hiddenThinkingLabel;
  std::string title;
  std::map<std::string, size_t> activeTools;
  std::map<std::string, std::string> shortcuts;
  KeybindingsManager keybindings;
  std::vector<std::string> keybindingDiagnostics;
  std::vector<SlashEntry> commands;
  PendingUi pendingUi;
  Selector selector;
  LoginState login;
  bool branchSummarySkipPrompt = false;
  std::string treeLeafId;
  std::map<std::string, std::string> treeEntryKinds;
  std::map<std::string, std::string> treeLabels;
  bool labelEditActive = false;
  std::string labelEditEntryId;
  std::string pendingTreeEntryId;
  std::string treeReturnSelection;
  bool summaryCustomActive = false;
  std::string summaryCustomEntryId;
  std::string editorTextToApply;
  std::vector<Json> trustOptions;
  Json settingsData;
  int settingsSelectedIndex = 0;
  std::string settingsSearch;
  bool settingsSearchEditing = false;
  int assistantItemIndex = -1;
  double cost = 0.0;
  bool costKnown = false;
  std::string billingLabel;
  Json cacheWarmingStatusData;
  size_t messageCount = 0;
};

std::vector<SlashEntry> builtinSlashCommands() {
  return {
      {"help", "Show available slash commands"},
      {"status", "Show current session/model/status"},
      {"model", "Select model or /model provider/model"},
      {"scoped-models", "Enable/disable models for Ctrl+P cycling"},
      {"thinking", "Select thinking level or /thinking <level>"},
      {"session", "Show session info and stats"},
      {"settings", "Show effective runtime settings"},
      {"resume", "Resume another session"},
      {"tree", "Inspect / switch session tree branches"},
      {"fork", "Fork from a user message"},
      {"clone", "Clone the current session branch"},
      {"compact", "Compact the conversation with optional instructions"},
      {"new", "Start a new session: /new [name]"},
      {"name", "Rename current session: /name <name>"},
      {"export", "Export session: /export [html|md|jsonl] [path]"},
      {"import", "Import a JSONL session: /import <session.jsonl>"},
      {"changelog", "Show changelog entries"},
      {"hotkeys", "Show all keyboard shortcuts"},
      {"copy", "Copy the last assistant message"},
      {"trust", "Review or save project trust decision"},
      {"share", "Export current session HTML: /share [--gist] [--output <file>]"},
      {"bug", "Create a local redacted bug report: /bug [message] [--json] [--output <file>]"},
      {"mcp", "Show connected MCP servers and tools"},
      {"login", "Sign in to a provider: /login [provider] [--api-key]"},
      {"logout", "Remove stored credentials: /logout <provider>"},
      {"reload", "Reload settings, resources, extensions, MCP and packages"},
      {"quit", "Exit the TUI (alias: /exit)"},
  };
}

}  // namespace

int runTui(const CliOptions& options, const std::string& executablePath) {
  const fs::path exe = resolveExecutable(executablePath);
  JsonlProcess child("rpc", exe.string(), buildRpcArgs(options), {}, fs::path(), true);
  std::string startError;
  if (!child.start(&startError)) {
    std::cerr << "pi-cpp: failed to start RPC child for TUI: " << startError << "\n";
    return 1;
  }

  TuiState state;
  std::recursive_mutex stateMutex;
  std::atomic<bool> stopReader{false};
  std::mutex writeMutex;
  int nextRequestId = 1;

  const fs::path configDir = options.agentDir.empty() ? defaultConfigDirForTui()
                                                       : fs::path(options.agentDir);
  const fs::path historyPath = configDir / "prompt-history.jsonl";
  pi::session::PromptHistory history;
  detail::loadPromptHistoryFile(historyPath, &history, 1000, nullptr);

  App screen = App::Fullscreen();
  screen.ForceHandleCtrlC(false);
  screen.ForceHandleCtrlZ(false);
  const NativeImageProtocol nativeImageProtocol = detectNativeImageProtocol();

  auto wake = [&screen]() { screen.PostEvent(Event::Custom); };

  auto sendRaw = [&](const Json& record) {
    std::lock_guard<std::mutex> lock(writeMutex);
    try {
      child.writeLine(record.dump(), JsonlProcess::Clock::now() + std::chrono::seconds(5), nullptr);
    } catch (const std::exception& error) {
      std::lock_guard<std::recursive_mutex> stateLock(stateMutex);
      state.notice = std::string("Failed to write to RPC process: ") + error.what();
      state.noticeError = true;
    }
  };

  struct SyncPending {
    bool done = false;
    Json response = Json();
  };
  std::mutex syncMutex;
  std::condition_variable syncCv;
  std::map<std::string, std::shared_ptr<SyncPending>> syncPending;
  std::atomic<int> nextSyncId{1};
  auto requestSync = [&](const std::string& type, const Json& params, int timeoutMs = 300) -> Json {
    const std::string id = "tuisync_" + std::to_string(nextSyncId.fetch_add(1));
    auto pending = std::make_shared<SyncPending>();
    {
      std::lock_guard<std::mutex> lock(syncMutex);
      syncPending[id] = pending;
    }
    Json request = params.isObject() ? params : Json::object();
    if (!request.isObject()) request = Json::object();
    request.set("id", id);
    request.set("type", type);
    sendRaw(request);
    std::unique_lock<std::mutex> lock(syncMutex);
    syncCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                    [&]() { return pending->done || stopReader.load(); });
    syncPending.erase(id);
    if (!pending->done) return Json();
    return pending->response;
  };

  auto addNoticeLocked = [&](const std::string& message, bool isError) {
    state.notice = message;
    state.noticeError = isError;
  };

  auto addItemLocked = [&](TranscriptItem item) -> int {
    if (state.items.size() >= 500) {
      state.items.erase(state.items.begin(), state.items.begin() + 100);
      state.activeTools.clear();
      state.assistantItemIndex = -1;
    }
    state.items.push_back(std::move(item));
    return static_cast<int>(state.items.size()) - 1;
  };

  auto sendSimpleRequest = [&](const std::string& id, const std::string& type) {
    Json request = Json::object();
    request.set("id", id);
    request.set("type", type);
    sendRaw(request);
  };

  std::condition_variable_any loginCv;
  std::thread loginThread;
  std::function<void(const std::string&, bool, bool)> startLogin;

  auto appendLoginLine = [&](const std::string& line) {
    state.login.lines.push_back(line);
    if (state.login.lines.size() > 24) {
      state.login.lines.erase(state.login.lines.begin(),
                              state.login.lines.begin() + 8);
    }
  };

  auto promptLoginText = [&](const std::string& message, bool secret, bool trimValue,
                             const std::function<bool()>& cancelled, std::string* value,
                             std::string* error) -> bool {
    auto prompt = std::make_shared<LoginPrompt>();
    prompt->select = false;
    prompt->secret = secret;
    prompt->fresh = true;
    prompt->title = secret ? "Login Secret" : "Login Input";
    prompt->message = message;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      if (state.login.cancelRequested) {
        if (error) *error = "Login cancelled";
        return false;
      }
      state.login.prompt = prompt;
    }
    wake();
    std::string submitted;
    bool wasCancelled = false;
    {
      std::unique_lock<std::recursive_mutex> lock(stateMutex);
      while (!prompt->done) {
        if (state.login.cancelRequested || (cancelled && cancelled())) {
          prompt->done = true;
          prompt->cancelled = true;
          prompt->active = false;
          wasCancelled = true;
          break;
        }
        loginCv.wait_for(lock, std::chrono::milliseconds(100));
      }
      if (!wasCancelled) {
        wasCancelled = prompt->cancelled;
        submitted = prompt->value;
      }
      if (state.login.prompt == prompt) state.login.prompt.reset();
    }
    wake();
    if (wasCancelled) {
      if (error) *error = "Login cancelled";
      return false;
    }
    if (value) *value = trimValue ? trim(submitted) : submitted;
    return true;
  };

  auto promptLoginSelect = [&](const OAuthPrompt& oauthPrompt,
                               const std::function<bool()>& cancelled, std::string* value,
                               std::string* error) -> bool {
    if (oauthPrompt.options.empty()) {
      if (error) *error = "No login methods available";
      return false;
    }
    if (oauthPrompt.options.size() == 1) {
      *value = oauthPrompt.options[0].id;
      return true;
    }
    auto prompt = std::make_shared<LoginPrompt>();
    prompt->select = true;
    prompt->fresh = false;
    prompt->title = "Login Method";
    prompt->message = oauthPrompt.message;
    prompt->options = oauthPrompt.options;
    if (!oauthPrompt.defaultOption.empty()) {
      for (size_t i = 0; i < prompt->options.size(); ++i) {
        if (prompt->options[i].id == oauthPrompt.defaultOption) {
          prompt->selected = static_cast<int>(i);
          break;
        }
      }
    }
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      if (state.login.cancelRequested) {
        if (error) *error = "Login cancelled";
        return false;
      }
      state.login.prompt = prompt;
    }
    wake();
    bool wasCancelled = false;
    std::string selectedValue;
    {
      std::unique_lock<std::recursive_mutex> lock(stateMutex);
      while (!prompt->done) {
        if (state.login.cancelRequested || (cancelled && cancelled())) {
          prompt->done = true;
          prompt->cancelled = true;
          prompt->active = false;
          wasCancelled = true;
          break;
        }
        loginCv.wait_for(lock, std::chrono::milliseconds(100));
      }
      if (!wasCancelled) {
        wasCancelled = prompt->cancelled;
        selectedValue = prompt->value;
      }
      if (state.login.prompt == prompt) state.login.prompt.reset();
    }
    wake();
    if (wasCancelled) {
      if (error) *error = "Login cancelled";
      return false;
    }
    if (value) *value = selectedValue;
    return true;
  };

  startLogin = [&](const std::string& requestedProvider, bool apiKey, bool noBrowser) {
    if (requestedProvider.empty()) return;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      if (state.login.active) {
        addNoticeLocked("Login already in progress.", true);
        return;
      }
      state.login.active = true;
      state.login.cancelRequested = false;
      state.login.provider = requestedProvider;
      state.login.status = "Logging in to " + requestedProvider + "...";
      state.login.lines.clear();
      state.login.prompt.reset();
      state.notice.clear();
      state.noticeError = false;
    }
    if (!apiKey) {
      if (const char* env = std::getenv("PI_CPP_OAUTH_NO_BROWSER");
          env && *env && std::string(env) != "0") {
        noBrowser = true;
      }
    }
    if (loginThread.joinable()) loginThread.join();
    wake();
    loginThread = std::thread([&, requestedProvider, apiKey, noBrowser]() {
      AuthLoginUi ui;
      ui.noBrowser = noBrowser;
      ui.isCancelled = [&]() {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        return state.login.cancelRequested;
      };
      ui.info = [&](const std::string& message) {
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          std::istringstream stream(message);
          std::string line;
          bool any = false;
          while (std::getline(stream, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            appendLoginLine(line);
            any = true;
          }
          if (!any) appendLoginLine(message);
          if (!message.empty()) state.login.status = message;
        }
        wake();
      };
      ui.readInput = [&](const std::string& prompt, bool secret,
                         const std::function<bool()>& cancelled, std::string* value,
                         std::string* error) -> bool {
        return promptLoginText(prompt, secret, secret, cancelled, value, error);
      };
      ui.oauthPrompt = [&](const OAuthPrompt& prompt,
                           const std::function<bool()>& cancelled, std::string* value,
                           std::string* error) -> bool {
        if (prompt.type == OAuthPrompt::Type::Select) {
          return promptLoginSelect(prompt, cancelled, value, error);
        }
        std::string text = prompt.message;
        if (!prompt.placeholder.empty()) text += " (" + prompt.placeholder + ")";
        text += ": ";
        return promptLoginText(text, prompt.type == OAuthPrompt::Type::Secret, true,
                               cancelled, value, error);
      };
      ui.notify = [&](const OAuthNotify& event) {
        bool shouldOpen = false;
        std::string openUrl;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          switch (event.type) {
            case OAuthNotify::Type::Info:
              appendLoginLine(event.message);
              for (const auto& link : event.links) {
                appendLoginLine((link.label.empty() ? "More information" : link.label) + ": " +
                                link.url);
              }
              state.login.status = event.message;
              break;
            case OAuthNotify::Type::AuthUrl:
              appendLoginLine("Open this URL to sign in:");
              appendLoginLine(event.url);
              if (!event.instructions.empty()) appendLoginLine(event.instructions);
              state.login.status = "Waiting for browser sign-in...";
              if (!noBrowser) {
                shouldOpen = true;
                openUrl = event.url;
              }
              break;
            case OAuthNotify::Type::DeviceCode:
              appendLoginLine("Open " + event.verificationUri + " and enter code: " +
                              event.userCode);
              appendLoginLine("Waiting for authentication...");
              state.login.status = "Waiting for authentication...";
              if (!noBrowser && event.openBrowserOnConfirm) {
                shouldOpen = true;
                openUrl = event.verificationUriComplete.empty()
                              ? event.verificationUri
                              : event.verificationUriComplete;
              }
              break;
            case OAuthNotify::Type::Progress:
              appendLoginLine(event.message);
              state.login.status = event.message;
              break;
          }
        }
        if (shouldOpen && !openUrl.empty()) openAuthBrowser(openUrl);
        wake();
      };
      std::string error;
      const int code = runAuthLoginInteractive(requestedProvider, configDir.string(), apiKey, ui,
                                               &error);
      const bool success = code == 0;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (state.login.prompt) {
          state.login.prompt->active = false;
          state.login.prompt->done = true;
        }
        state.login.prompt.reset();
        state.login.active = false;
        state.login.cancelRequested = false;
        state.login.lines.clear();
        if (success) {
          addNoticeLocked("Logged in to " + requestedProvider + ".", false);
        } else {
          addNoticeLocked(error.empty() ? "Login failed" : error, true);
        }
      }
      wake();
      if (success) {
        Json request = Json::object();
        request.set("id", "login_reload");
        request.set("type", "reload");
        sendRaw(request);
        sendSimpleRequest("login_state", "get_state");
      }
    });
  };

  auto applyStateDataLocked = [&](const Json& data) {
    const Json* model = data.find("model");
    if (model && model->isObject()) {
      state.model = model->stringOr("id");
      state.provider = model->stringOr("provider");
    } else if (model && model->isString()) {
      state.model = model->asString();
      state.provider = data.stringOr("provider");
    }
    if (const Json* thinking = data.find("thinkingLevel");
        thinking && thinking->isString()) {
      state.thinking = thinking->asString();
    }
    state.sessionId = data.stringOr("sessionId");
    state.sessionName = data.stringOr("sessionName");
    state.sessionFile = data.stringOr("sessionFile");
    state.streaming = data.boolOr("isStreaming", false);
    state.billingLabel = data.stringOr("billingLabel");
  };

  auto refreshSessionLocked = [&]() {
    state.activeTools.clear();
    state.assistantItemIndex = -1;
    sendSimpleRequest("sync_state", "get_state");
    sendSimpleRequest("sync_messages", "get_messages");
    sendSimpleRequest("sync_commands", "get_commands");
    sendSimpleRequest("sync_shortcuts", "get_shortcuts");
    sendSimpleRequest("sync_ui_settings", "get_ui_settings");
  };

  auto settingText = [](const Json* value) -> std::string {
    if (!value) return "";
    if (value->isString()) return value->asString();
    if (value->isBool()) return value->asBool() ? "true" : "false";
    if (value->isNumber()) {
      const double d = value->asDouble();
      if (d == static_cast<double>(static_cast<int64_t>(d))) {
        return std::to_string(static_cast<int64_t>(d));
      }
      return std::to_string(d);
    }
    if (value->isArray()) {
      std::string out;
      for (const auto& item : value->asArray()) {
        if (!out.empty()) out += ",";
        out += item.isString() ? item.asString() : item.dump();
      }
      return out;
    }
    if (value->isNull()) return "none";
    return value->dump();
  };
  auto buildSettingsSelector = [&](const Json& data) {
    Selector selector;
    selector.active = true;
    selector.kind = "settings";
    selector.title = "Effective Settings";
    auto addEditable = [&](const std::string& label, const std::string& action,
                           const std::string& hint) {
      SelectorItem item;
      item.label = label;
      item.value = action;
      item.secondary = hint;
      selector.items.push_back(std::move(item));
    };
    auto addReadOnly = [&](const std::string& label, const Json* value) {
      if (!value) return;
      SelectorItem item;
      item.label = label + ": " + settingText(value);
      item.disabled = true;
      item.secondary = "read-only";
      selector.items.push_back(std::move(item));
    };
    std::string modelText;
    if (const Json* model = data.find("model")) {
      if (model->isObject()) {
        const std::string provider = model->stringOr("provider");
        const std::string id = model->stringOr("id");
        modelText = provider.empty() ? id : provider + "/" + id;
      } else if (model->isString()) {
        modelText = model->asString();
      }
    }
    addEditable("Model: " + modelText, "open:model", "Enter to change");
    addEditable("Thinking level: " + data.stringOr("thinkingLevel", "off"), "open:thinking",
                "Enter to change");
    addEditable(std::string("Auto-compact: ") + (data.boolOr("autoCompaction", false) ? "true" : "false"),
                "edit:compaction.enabled", "Enter to toggle");
    addEditable(std::string("Auto-retry: ") + (data.boolOr("autoRetry", true) ? "true" : "false"),
                "edit:retry.enabled", "Enter to toggle");
    addEditable("Steering mode: " + data.stringOr("steeringMode", "one-at-a-time"),
                "cycle:steeringMode", "Enter to cycle");
    addEditable("Follow-up mode: " + data.stringOr("followUpMode", "one-at-a-time"),
                "cycle:followUpMode", "Enter to cycle");
    addEditable("Transport: " + data.stringOr("transport", "auto"), "cycle:transport",
                "Enter to cycle");
    addEditable(std::string("Show images: ") + (data.boolOr("showImages", true) ? "true" : "false"),
                "edit:terminal.showImages", "Enter to toggle");
    addEditable(std::string("Hide thinking block: ") +
                    (data.boolOr("hideThinkingBlock", false) ? "true" : "false"),
                "edit:hideThinkingBlock", "Enter to toggle");
    addEditable(std::string("Collapse changelog: ") +
                    (data.boolOr("collapseChangelog", false) ? "true" : "false"),
                "edit:collapseChangelog", "Enter to toggle");
    addEditable(std::string("Skill commands: ") +
                    (data.boolOr("enableSkillCommands", true) ? "true" : "false"),
                "edit:enableSkillCommands", "Enter to toggle");
    addEditable("Image width (cells): " + settingText(data.find("imageWidthCells")),
                "cycle:imageWidthCells", "Enter to cycle");
    addEditable("Double-escape action: " + data.stringOr("doubleEscapeAction", "tree"),
                "cycle:doubleEscapeAction", "Enter to cycle");
    addEditable("Tree filter mode: " + data.stringOr("treeFilterMode", "default"),
                "cycle:treeFilterMode", "Enter to cycle");
    addEditable("Session share destination: " + data.stringOr("sessionShareDestination", "auto"),
                "cycle:sessionShareDestination", "Enter to cycle");
    const Json* warningsData = data.find("warnings");
    auto warningRow = [&](const char* key, const std::string& label) {
      const bool enabled = warningsData && warningsData->isObject()
                               ? warningsData->boolOr(key, true)
                               : true;
      addEditable(label + (enabled ? ": true" : ": false"),
                  std::string("edit:warnings.") + key, "Enter to toggle");
    };
    warningRow("anthropicExtraUsage", "Warning: anthropic extra usage");
    warningRow("trust", "Warning: trust");
    warningRow("settings", "Warning: settings");
    warningRow("packages", "Warning: package");
    warningRow("extensions", "Warning: extension");
    warningRow("themes", "Warning: theme");
    warningRow("tui", "Warning: TUI");
    addEditable("Cache warming: " + data.stringOr("cacheWarming", "idle"),
                "cycle:cacheWarming", "Enter to cycle");
    const Json* noticesData = data.find("notices");
    auto noticeRow = [&](const char* key, const std::string& label) {
      const bool enabled = noticesData && noticesData->isObject()
                               ? noticesData->boolOr(key, false)
                               : false;
      addEditable(label + (enabled ? ": true" : ": false"),
                  std::string("edit:notices.") + key, "Enter to toggle");
    };
    noticeRow("cacheMisses", "Notice: cache misses");
    noticeRow("cacheWarming", "Notice: cache warming");
    noticeRow("compactionCosts", "Notice: compaction costs");
    noticeRow("reasoningDrops", "Notice: reasoning drops");
    auto sectionInt = [&](const char* section, const char* key, int64_t fallback) {
      const Json* value = data.find(section);
      return value && value->isObject() ? value->intOr(key, fallback) : fallback;
    };
    auto sectionBool = [&](const char* section, const char* key, bool fallback) {
      const Json* value = data.find(section);
      return value && value->isObject() ? value->boolOr(key, fallback) : fallback;
    };
    const Json* codemode = data.find("codemode");
    const std::string codemodeMode = codemode && codemode->isObject()
                                         ? codemode->stringOr("mode", "on") : "on";
    addEditable("Codemode mode: " + codemodeMode, "cycle:codemode.mode", "Enter to cycle");
    addEditable("Codemode inline budget: " + std::to_string(sectionInt("codemode", "inlineBudget", 0)),
                "cycle:codemode.inlineBudget", "Enter to cycle");
    addEditable("Codemode timeout (ms): " + std::to_string(sectionInt("codemode", "timeoutMs", 30000)),
                "cycle:codemode.timeoutMs", "Enter to cycle");
    addEditable("Codemode memory (MB): " + std::to_string(sectionInt("codemode", "memoryLimitMb", 256)),
                "cycle:codemode.memoryLimitMb", "Enter to cycle");
    addEditable("Compaction reserve tokens: " +
                    std::to_string(sectionInt("compaction", "reserveTokens", 0)),
                "cycle:compaction.reserveTokens", "Enter to cycle");
    addEditable("Compaction keep recent tokens: " +
                    std::to_string(sectionInt("compaction", "keepRecentTokens", 0)),
                "cycle:compaction.keepRecentTokens", "Enter to cycle");
    addEditable("Branch summary reserve tokens: " +
                    std::to_string(sectionInt("branchSummary", "reserveTokens", 16384)),
                "cycle:branchSummary.reserveTokens", "Enter to cycle");
    addEditable(std::string("Branch summary skip prompt: ") +
                    (sectionBool("branchSummary", "skipPrompt", false) ? "true" : "false"),
                "edit:branchSummary.skipPrompt", "Enter to toggle");
    addEditable("Retry max retries: " + std::to_string(sectionInt("retry", "maxRetries", 3)),
                "cycle:retry.maxRetries", "Enter to cycle");
    addEditable("Retry base delay (ms): " +
                    std::to_string(sectionInt("retry", "baseDelayMs", 1000)),
                "cycle:retry.baseDelayMs", "Enter to cycle");
    addEditable("Retry max agent delay (ms): " +
                    std::to_string(sectionInt("retry", "maxAgentDelayMs", 60000)),
                "cycle:retry.maxAgentDelayMs", "Enter to cycle");
    const Json* retry = data.find("retry");
    const Json* retryProvider = retry && retry->isObject() ? retry->find("provider") : nullptr;
    auto providerInt = [&](const char* key, int64_t fallback) {
      return retryProvider && retryProvider->isObject() ? retryProvider->intOr(key, fallback) : fallback;
    };
    addEditable("Provider retry timeout (ms): " + std::to_string(providerInt("timeoutMs", 60000)),
                "cycle:retry.provider.timeoutMs", "Enter to cycle");
    addEditable("Provider retry max retries: " + std::to_string(providerInt("maxRetries", 2)),
                "cycle:retry.provider.maxRetries", "Enter to cycle");
    addEditable("Provider retry max delay (ms): " +
                    std::to_string(providerInt("maxRetryDelayMs", 30000)),
                "cycle:retry.provider.maxRetryDelayMs", "Enter to cycle");
    addEditable(std::string("Auto resize images: ") +
                    (sectionBool("images", "autoResize", true) ? "true" : "false"),
                "edit:images.autoResize", "Enter to toggle");
    addEditable(std::string("Block images: ") +
                    (sectionBool("images", "blockImages", false) ? "true" : "false"),
                "edit:images.blockImages", "Enter to toggle");
    const int64_t httpIdle = data.intOr("httpIdleTimeoutMs", 300000);
    addEditable("HTTP idle timeout: " + (httpIdle == 0 ? std::string("disabled")
                                                       : std::to_string(httpIdle)),
                "cycle:httpIdleTimeoutMs", "Enter to cycle");
    addEditable("WebSocket connect timeout (ms): " +
                    std::to_string(data.intOr("websocketConnectTimeoutMs", 15000)),
                "cycle:websocketConnectTimeoutMs", "Enter to cycle");
    addReadOnly("cwd", data.find("cwd"));
    addReadOnly("agentDir", data.find("agentDir"));
    addReadOnly("sessionDir", data.find("sessionDir"));
    addReadOnly("httpProxy", data.find("httpProxy"));
    addReadOnly("shellPath", data.find("shellPath"));
    addReadOnly("shellCommandPrefix", data.find("shellCommandPrefix"));
    addReadOnly("projectTrusted", data.find("projectTrusted"));
    addReadOnly("enabledModels", data.find("enabledModels"));
    addReadOnly("disabledProviders", data.find("disabledProviders"));
    addReadOnly("extensions", data.find("extensionCount"));
    addReadOnly("skills", data.find("skillCount"));
    addReadOnly("promptTemplates", data.find("promptTemplateCount"));
    addReadOnly("packages", data.find("packages"));
    addReadOnly("themes", data.find("themes"));
    addReadOnly("themeExcludePaths", data.find("themeExcludePaths"));
    addReadOnly("themeExcludePatterns", data.find("themeExcludePatterns"));
    addReadOnly("keybindings", data.find("keybindingCount"));
    addReadOnly("keybindingDiagnostics", data.find("keybindingDiagnostics"));
    addReadOnly("keybindingConflicts", data.find("keybindingConflicts"));
    addReadOnly("mcpServers", data.find("mcpServerCount"));
    addReadOnly("mcpTools", data.find("mcpToolCount"));
    addReadOnly("trustDiagnostics", data.find("trustDiagnostics"));
    addReadOnly("settingsDiagnostics", data.find("settingsDiagnostics"));
    addReadOnly("fullscreenExitOutput", data.find("fullscreenExitOutput"));
    addReadOnly("fullscreenScrollbar", data.find("fullscreenScrollbar"));
    addReadOnly("fullscreenCopyOnSelect", data.find("fullscreenCopyOnSelect"));
    addReadOnly("fullscreenWheelScrollLines", data.find("fullscreenWheelScrollLines"));
    addReadOnly("editorPaddingX", data.find("editorPaddingX"));
    addReadOnly("outputPad", data.find("outputPad"));
    addReadOnly("autocompleteMaxVisible", data.find("autocompleteMaxVisible"));
    addReadOnly("showHardwareCursor", data.find("showHardwareCursor"));
    if (!state.settingsSearch.empty()) {
      const std::string query = lowerAscii(state.settingsSearch);
      std::vector<SelectorItem> filtered;
      for (auto& item : selector.items) {
        if (lowerAscii(item.label).find(query) != std::string::npos ||
            lowerAscii(item.value).find(query) != std::string::npos) {
          filtered.push_back(std::move(item));
        }
      }
      selector.items = std::move(filtered);
      selector.title = "Effective Settings /" + state.settingsSearch;
    }
    if (!selector.items.empty()) {
      const int maxIndex = static_cast<int>(selector.items.size()) - 1;
      selector.selected = std::max(0, std::min(state.settingsSelectedIndex, maxIndex));
    }
    ensureSelectorVisible(selector);
    return selector;
  };

  auto buildTreeSelectorLocked = [&]() -> Selector {
    Selector selector;
    selector.active = true;
    selector.kind = "tree";
    std::string title = "Session Tree";
    if (state.treeFilterMode == "no-tools") title += " [no-tools]";
    else if (state.treeFilterMode == "user-only") title += " [user]";
    else if (state.treeFilterMode == "labeled-only") title += " [labeled]";
    else if (state.treeFilterMode == "all") title += " [all]";
    if (!state.treeSearch.empty()) title += " /" + state.treeSearch;
    selector.title = title;
    const std::string leafId = state.treeLeafId;
    state.treeEntryKinds.clear();
    state.treeLabels.clear();
    auto isSettingsEntryType = [](const std::string& type) {
      return type == "label" || type == "context_edit" || type == "custom" ||
             type == "model_change" || type == "thinking_level_change" ||
             type == "session_info";
    };
    auto messageHasText = [](const Json& message) {
      const Json* content = message.find("content");
      if (!content) return false;
      if (content->isString()) return !content->asString().empty();
      if (!content->isArray()) return false;
      for (const auto& block : content->asArray()) {
        if (block.isString() && !block.asString().empty()) return true;
        if (!block.isObject()) continue;
        if (block.stringOr("type") != "text") continue;
        const Json* textValue = block.find("text");
        if (textValue && textValue->isString() && !textValue->asString().empty()) return true;
      }
      return false;
    };
    auto nodeHasLabel = [](const Json& node) {
      const Json* label = node.find("label");
      return label && label->isString() && !label->asString().empty();
    };
    auto entryKindOf = [](const Json& entry) {
      const std::string entryType = entry.stringOr("type");
      if (const Json* message = entry.find("message"); message && message->isObject()) {
        return std::string("message:") + message->stringOr("role");
      }
      return entryType;
    };
    std::function<void(const Json&)> collectMeta = [&](const Json& nodes) {
      if (!nodes.isArray()) return;
      for (const auto& node : nodes.asArray()) {
        if (!node.isObject()) continue;
        const Json* entry = node.find("entry");
        if (!entry || !entry->isObject()) continue;
        const std::string entryId = entry->stringOr("id");
        state.treeEntryKinds[entryId] = entryKindOf(*entry);
        if (nodeHasLabel(node)) state.treeLabels[entryId] = node.find("label")->asString();
        if (const Json* children = node.find("children"); children && children->isArray()) {
          collectMeta(*children);
        }
      }
    };
    if (state.treeData.isArray()) collectMeta(state.treeData);
    const std::string searchQuery = lowerAscii(state.treeSearch);
    std::function<bool(const Json&, int)> walk = [&](const Json& nodes, int depth) -> bool {
      if (!nodes.isArray()) return false;
      bool subtreeAny = false;
      for (const auto& node : nodes.asArray()) {
        if (!node.isObject()) continue;
        const Json* entry = node.find("entry");
        if (!entry || !entry->isObject()) continue;
        const std::string entryId = entry->stringOr("id");
        const std::string entryType = entry->stringOr("type");
        const bool isLeaf = !leafId.empty() && entryId == leafId;
        const Json* message = entry->find("message");
        const std::string role =
            message && message->isObject() ? message->stringOr("role") : std::string();
        const bool isSettingsEntry = isSettingsEntryType(entryType);
        const bool labeled = nodeHasLabel(node);
        bool passes = entryType != "usage";
        if (passes && message && message->isObject() && role == "assistant" && !isLeaf) {
          const std::string stopReason = message->stringOr("stopReason");
          const bool hasText = messageHasText(*message);
          const bool errorOrAborted = !stopReason.empty() && stopReason != "stop" &&
                                      stopReason != "toolUse";
          if (!hasText && !errorOrAborted) passes = false;
        }
        if (passes) {
          if (state.treeFilterMode == "user-only") {
            passes = entryType == "message" && role == "user";
          } else if (state.treeFilterMode == "no-tools") {
            passes = (!isSettingsEntry || isLeaf) &&
                     !(entryType == "message" && role == "toolResult");
          } else if (state.treeFilterMode == "labeled-only") {
            passes = labeled;
          } else if (state.treeFilterMode == "all") {
            passes = true;
          } else {
            // Keep the current leaf visible even when it is a metadata entry
            // (e.g. model_change/thinking_level_change) so selecting it is a no-op.
            passes = !isSettingsEntry || isLeaf;
          }
        }
        std::string summary;
        if (passes) {
          if (message && message->isObject()) {
            std::string textValue = trim(messageText(*message));
            for (char& c : textValue) {
              if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            }
            if (textValue.size() > 80) textValue = textValue.substr(0, 80) + "...";
            summary = (role.empty() ? std::string("message") : role) +
                      (textValue.empty() ? std::string() : ": " + textValue);
          } else if (labeled) {
            summary = entryType + " [" + node.find("label")->asString() + "]";
          } else if (const Json* summaryValue = entry->find("summary");
                     summaryValue && summaryValue->isString()) {
            summary = entryType + ": " + summaryValue->asString();
          } else {
            summary = entryType.empty() ? entryId : entryType;
          }
        }
        const Json* childrenNode = node.find("children");
        const bool hasChildren = childrenNode && childrenNode->isArray() &&
                                 !childrenNode->asArray().empty();
        const bool folded = hasChildren && searchQuery.empty() &&
                            state.treeFolded.count(entryId) != 0;
        const size_t insertIndex = selector.items.size();
        bool childAny = false;
        if (hasChildren && !folded) {
          childAny = walk(*childrenNode, depth + 1);
        }
        if (childAny) subtreeAny = true;
        bool matches = searchQuery.empty();
        if (passes && !matches) {
          std::string haystack = summary;
          if (labeled) haystack += " " + node.find("label")->asString();
          matches = lowerAscii(haystack).find(searchQuery) != std::string::npos;
        }
        if (passes && (matches || childAny)) {
          std::string indent(static_cast<size_t>(depth) * 2, ' ');
          SelectorItem item;
          const std::string foldMarker = hasChildren ? (folded ? "▸ " : "▾ ") : "";
          item.label = (isLeaf ? "* " : "  ") + indent + foldMarker + summary;
          item.value = entryId;
          selector.items.insert(selector.items.begin() + static_cast<std::ptrdiff_t>(insertIndex),
                                std::move(item));
          subtreeAny = true;
        }
      }
      return subtreeAny;
    };
    if (state.treeData.isArray()) walk(state.treeData, 0);
    if (!leafId.empty()) {
      for (size_t i = 0; i < selector.items.size(); ++i) {
        if (selector.items[i].value == leafId) {
          selector.selected = static_cast<int>(i);
          break;
        }
      }
    }
    return selector;
  };

  auto applyTrustStatusLocked = [&](const Json& data, bool startup) {
    state.trustOptions.clear();
    const Json* options = data.find("options");
    if (options && options->isArray()) {
      for (const auto& option : options->asArray()) {
        if (option.isObject()) state.trustOptions.push_back(option);
      }
    }
    if (state.trustOptions.empty()) {
      if (!startup) addNoticeLocked("No project trust options available.", true);
      return;
    }
    const bool projectTrusted = data.boolOr("projectTrusted", false);
    const bool hasResources = data.boolOr("hasTrustRequiringProjectResources", false);
    const Json* saved = data.find("savedDecision");
    const bool hasSaved = saved && !saved->isNull();
    if (startup) {
      if (projectTrusted || !hasResources) return;
      if (hasSaved) {
        if (state.warningsTrust) {
          addNoticeLocked("This project is not trusted. Project resources and packages are ignored. Use /trust to save a trust decision, then restart pi-cpp.",
                          false);
        }
        return;
      }
    }
    std::string savedPath;
    int savedDecision = -1;
    if (saved && saved->isObject()) {
      savedPath = saved->stringOr("path");
      if (const Json* decision = saved->find("decision"); decision && decision->isBool()) {
        savedDecision = decision->asBool() ? 1 : 0;
      }
    }
    Selector selector;
    selector.active = true;
    selector.kind = "trust";
    selector.title = "Project Trust";
    int selectedIndex = 0;
    for (size_t i = 0; i < state.trustOptions.size(); ++i) {
      const Json& option = state.trustOptions[i];
      SelectorItem item;
      item.label = option.stringOr("label");
      item.value = std::to_string(i);
      const bool savedMatch = !savedPath.empty() && option.stringOr("savedPath") == savedPath &&
                              savedDecision >= 0 &&
                              option.boolOr("trusted", false) == (savedDecision == 1);
      if (savedMatch) {
        item.secondary = "saved";
        selectedIndex = static_cast<int>(i);
      }
      selector.items.push_back(std::move(item));
    }
    selector.selected = selectedIndex;
    ensureSelectorVisible(selector);
    state.selector = std::move(selector);
    std::string summary = "Project: " + data.stringOr("cwd") + "\nCurrent session: " +
                          (data.boolOr("projectTrusted", false) ? "trusted" : "untrusted") +
                          "; Saved decision: ";
    if (savedPath.empty()) summary += "none";
    else {
      summary += std::string(savedDecision == 1 ? "trusted" : "untrusted") + " (" + savedPath +
                 ")";
    }
    if (startup && !state.notice.empty()) summary = state.notice + "\n" + summary;
    state.notice = summary;
    state.noticeError = startup ? state.noticeError : false;
  };

  auto applyUiSettingsLocked = [&](const Json& data) {
    if (const Json* dir = data.find("sessionDir"); dir && dir->isString()) {
      state.sessionDir = dir->asString();
    }
    state.showImages = data.boolOr("showImages", state.showImages);
    state.imageWidthCells = data.intOr("imageWidthCells", state.imageWidthCells);
    if (state.imageWidthCells < 1) state.imageWidthCells = 1;
    state.hideThinkingBlock = data.boolOr("hideThinkingBlock", state.hideThinkingBlock);
    if (data.find("externalEditor") && data.find("externalEditor")->isString()) {
      state.externalEditor = data.find("externalEditor")->asString();
    }
    state.collapseChangelog = data.boolOr("collapseChangelog", state.collapseChangelog);
    if (const Json* last = data.find("lastChangelogVersion"); last && last->isString()) {
      state.lastChangelogVersion = last->asString();
    }
    state.radiusIntroShown = data.boolOr("radiusIntroShown", state.radiusIntroShown);
    if (const Json* versions = data.find("extensionChangelogVersions");
        versions && versions->isObject()) {
      state.extensionChangelogVersions.clear();
      for (const auto& kv : versions->asObject()) {
        if (kv.second.isString()) {
          state.extensionChangelogVersions[kv.first] = kv.second.asString();
        }
      }
    }
    if (const Json* changelogs = data.find("extensionChangelogs");
        changelogs && changelogs->isArray()) {
      state.extensionChangelogs.clear();
      for (const auto& item : changelogs->asArray()) {
        if (!item.isObject()) continue;
        PackageChangelogEntry entry;
        entry.key = item.stringOr("key");
        entry.name = item.stringOr("name");
        entry.version = item.stringOr("version");
        entry.changelogPath = item.stringOr("changelogPath");
        if (entry.key.empty()) entry.key = entry.name;
        state.extensionChangelogs.push_back(std::move(entry));
      }
    }
    if (const Json* doubleEscape = data.find("doubleEscapeAction");
        doubleEscape && doubleEscape->isString()) {
      state.doubleEscapeAction = doubleEscape->asString();
    }
    if (const Json* treeFilter = data.find("treeFilterMode");
        treeFilter && treeFilter->isString()) {
      state.treeFilterModeSetting = treeFilter->asString();
      if (!state.selector.active || state.selector.kind != "tree") {
        state.treeFilterMode = state.treeFilterModeSetting;
      }
    }
    if (const Json* warnings = data.find("warnings"); warnings && warnings->isObject()) {
      state.warningsTrust = warnings->boolOr("trust", true);
      state.warningsSettings = warnings->boolOr("settings", true);
      state.warningsAnthropicExtraUsage = warnings->boolOr("anthropicExtraUsage", true);
    }
    if (const Json* enabled = data.find("enabledModels"); enabled && enabled->isArray()) {
      state.enabledModels.clear();
      for (const auto& item : enabled->asArray()) {
        if (item.isString() && !item.asString().empty()) {
          state.enabledModels.push_back(item.asString());
        }
      }
    }
    if (const Json* quiet = data.find("quietStartup")) {
      if (quiet->isBool()) state.quietStartup = quiet->asBool() ? "all" : "off";
      else if (quiet->isString() && quiet->asString() == "header") state.quietStartup = "header";
      else state.quietStartup = "off";
    }
    if (const Json* keybindings = data.find("keybindings");
        keybindings && keybindings->isObject()) {
      state.keybindings.setUserBindings(*keybindings);
    }
    if (const Json* diagnostics = data.find("keybindingDiagnostics");
        diagnostics && diagnostics->isArray()) {
      state.keybindingDiagnostics.clear();
      for (const auto& item : diagnostics->asArray()) {
        if (item.isString()) state.keybindingDiagnostics.push_back(item.asString());
      }
    } else if (const Json* diagnosticText = data.find("keybindingDiagnostics");
               diagnosticText && diagnosticText->isString()) {
      state.keybindingDiagnostics = {diagnosticText->asString()};
    }
  };

  // Keybindings loaded from the RPC settings response should be active even if
  // the initial get_ui_settings response precedes the first render.
  state.keybindings.setUserBindings(Json::object());

  // Opens the final `/bug` step: the delivery choice. The upstream upload
  // service is not implemented, so the archive is always exported locally.
  auto openBugDeliverySelectorLocked = [&]() {
    Selector selector;
    selector.active = true;
    selector.kind = "bug_delivery";
    selector.title = "Bug report";
    selector.items = {
        {"Export as Zip", "zip", "Writes a zip archive to the current directory"},
        {"Cancel", "cancel", ""},
    };
    ensureSelectorVisible(selector);
    state.selector = std::move(selector);
    state.notice.clear();
    addNoticeLocked(
        "Bug reports are exported locally; the upstream upload service is not available in "
        "pi-cpp.",
        false);
  };

  // Builds the /scoped-models selector from the current draft selection.
  // Must be called with `stateMutex` held.
  auto buildScopedModelsSelectorLocked = [&]() {
    const auto enabledNow = [&](const std::string& key) {
      return state.scopedModelsAll || scopedListContains(state.scopedModelsEnabled, key);
    };
    // Upstream `getSortedIds`: enabled models first, then the remaining ones.
    std::vector<std::pair<std::string, std::string>> ordered;
    for (const auto& entry : state.scopedModelsCatalog) {
      if (!state.scopedModelsAll && scopedListContains(state.scopedModelsEnabled, entry.first)) {
        ordered.push_back(entry);
      }
    }
    for (const auto& entry : state.scopedModelsCatalog) {
      if (state.scopedModelsAll || !scopedListContains(state.scopedModelsEnabled, entry.first)) {
        ordered.push_back(entry);
      }
    }
    Selector rebuilt;
    rebuilt.active = true;
    rebuilt.kind = "scoped_models";
    rebuilt.title = "Enable Models for Cycling";
    for (const auto& entry : ordered) {
      if (!state.scopedModelsSearch.empty() &&
          !scopedSearchMatches(state.scopedModelsSearch, entry.first) &&
          !scopedSearchMatches(state.scopedModelsSearch, entry.second)) {
        continue;
      }
      SelectorItem item;
      item.label = (enabledNow(entry.first) ? "[x] " : "[ ] ") + entry.first;
      item.value = entry.first;
      item.secondary = entry.second;
      rebuilt.items.push_back(std::move(item));
    }
    return rebuilt;
  };

  // Rebuilds the /scoped-models selector, keeping the selected entry selected.
  // Must be called with `stateMutex` held.
  auto rebuildScopedModelsLocked = [&]() {
    if (!state.selector.active || state.selector.kind != "scoped_models") return;
    std::string selectedKey;
    if (state.selector.selected >= 0 &&
        state.selector.selected < static_cast<int>(state.selector.items.size())) {
      selectedKey = state.selector.items[static_cast<size_t>(state.selector.selected)].value;
    }
    Selector rebuilt = buildScopedModelsSelectorLocked();
    rebuilt.selected = 0;
    for (size_t i = 0; i < rebuilt.items.size(); ++i) {
      if (rebuilt.items[i].value == selectedKey) {
        rebuilt.selected = static_cast<int>(i);
        break;
      }
    }
    ensureSelectorVisible(rebuilt);
    state.selector = std::move(rebuilt);
  };

  // The keys currently visible in the /scoped-models selector.
  auto scopedModelsVisibleKeys = [&]() {
    std::vector<std::string> keys;
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    for (const auto& item : state.selector.items) keys.push_back(item.value);
    return keys;
  };

  // Upstream `toggle`: flip one model in the enabled set.
  auto scopedModelsToggle = [&](const std::string& key) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (state.scopedModelsAll) {
      state.scopedModelsAll = false;
      state.scopedModelsEnabled.clear();
      for (const auto& entry : state.scopedModelsCatalog) {
        if (entry.first != key) state.scopedModelsEnabled.push_back(entry.first);
      }
    } else {
      auto it = std::find(state.scopedModelsEnabled.begin(), state.scopedModelsEnabled.end(), key);
      if (it != state.scopedModelsEnabled.end()) {
        state.scopedModelsEnabled.erase(it);
      } else {
        state.scopedModelsEnabled.push_back(key);
      }
    }
    if (!state.scopedModelsAll &&
        scopedListCoversAll(state.scopedModelsEnabled, state.scopedModelsAllKeys)) {
      state.scopedModelsAll = true;
      state.scopedModelsEnabled.clear();
    }
    rebuildScopedModelsLocked();
  };

  // Upstream `enableAll`: enable every model (or only the filtered ones).
  auto scopedModelsEnableAll = [&](const std::vector<std::string>& targets) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (state.scopedModelsAll) return;  // Already all enabled.
    for (const auto& key : targets) {
      if (!scopedListContains(state.scopedModelsEnabled, key)) {
        state.scopedModelsEnabled.push_back(key);
      }
    }
    if (scopedListCoversAll(state.scopedModelsEnabled, state.scopedModelsAllKeys)) {
      state.scopedModelsAll = true;
      state.scopedModelsEnabled.clear();
    }
    rebuildScopedModelsLocked();
  };

  // Upstream `clearAll`: disable every model (or only the filtered ones).
  auto scopedModelsClearAll = [&](const std::vector<std::string>& targets) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (state.scopedModelsAll) {
      state.scopedModelsAll = false;
      state.scopedModelsEnabled.clear();
      for (const auto& entry : state.scopedModelsCatalog) {
        if (std::find(targets.begin(), targets.end(), entry.first) == targets.end()) {
          state.scopedModelsEnabled.push_back(entry.first);
        }
      }
      rebuildScopedModelsLocked();
      return;
    }
    state.scopedModelsEnabled.erase(
        std::remove_if(state.scopedModelsEnabled.begin(), state.scopedModelsEnabled.end(),
                       [&](const std::string& key) {
                         return std::find(targets.begin(), targets.end(), key) != targets.end();
                       }),
        state.scopedModelsEnabled.end());
    rebuildScopedModelsLocked();
  };

  // Upstream `app.models.toggleProvider`: flip every model of one provider.
  auto scopedModelsToggleProvider = [&](const std::string& provider) {
    std::vector<std::string> providerKeys;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      for (const auto& entry : state.scopedModelsCatalog) {
        if (scopedModelProvider(entry.first) == provider) providerKeys.push_back(entry.first);
      }
    }
    if (providerKeys.empty()) return;
    bool allEnabled = true;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      for (const auto& key : providerKeys) {
        if (!state.scopedModelsAll && !scopedListContains(state.scopedModelsEnabled, key)) {
          allEnabled = false;
          break;
        }
      }
    }
    if (allEnabled) scopedModelsClearAll(providerKeys);
    else scopedModelsEnableAll(providerKeys);
  };

  // Upstream `app.models.reorderUp` / `reorderDown`: move a model in the order.
  auto scopedModelsReorder = [&](const std::string& key, int delta) {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (state.scopedModelsAll) return;
    auto it = std::find(state.scopedModelsEnabled.begin(), state.scopedModelsEnabled.end(), key);
    if (it == state.scopedModelsEnabled.end()) return;
    const long index = static_cast<long>(it - state.scopedModelsEnabled.begin());
    const long target = index + delta;
    if (target < 0 || target >= static_cast<long>(state.scopedModelsEnabled.size())) return;
    std::swap(state.scopedModelsEnabled[static_cast<size_t>(index)],
              state.scopedModelsEnabled[static_cast<size_t>(target)]);
    // Keep the cursor on the moved entry.
    if (state.selector.selected >= 0 &&
        state.selector.selected < static_cast<int>(state.selector.items.size())) {
      state.selector.selected += delta;
      if (state.selector.selected < 0) state.selector.selected = 0;
    }
    rebuildScopedModelsLocked();
  };

  // Persists the /scoped-models draft selection to the settings file.
  auto persistScopedModels = [&](const std::string& noticeText) {
    bool all = true;
    std::vector<std::string> enabled;
    std::vector<std::string> unmatched;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      all = state.scopedModelsAll;
      enabled = state.scopedModelsEnabled;
      unmatched = state.scopedModelsUnmatched;
    }
    Json array = Json::array();
    if (!all) {
      for (const auto& key : enabled) array.push(key);
      // Keep scope patterns that matched no available model.
      for (const auto& pattern : unmatched) array.push(pattern);
    }
    Json patch = Json::object();
    patch.set("enabledModels", std::move(array));
    Json request = Json::object();
    request.set("id", "sync_ui_settings_scoped");
    request.set("type", "update_settings");
    request.set("patch", std::move(patch));
    sendRaw(request);
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked(noticeText, false);
    }
  };

  std::function<void(const Json&)> handleRecord = nullptr;
  handleRecord = [&](const Json& record) {
    if (!record.isObject()) return;
    const std::string type = record.stringOr("type");
    if (type == "response") {
      const std::string rid = record.stringOr("id");
      if (rid.rfind("tuisync_", 0) == 0) {
        std::lock_guard<std::mutex> lock(syncMutex);
        auto it = syncPending.find(rid);
        if (it != syncPending.end()) {
          it->second->response = record;
          it->second->done = true;
          syncCv.notify_all();
        }
        return;
      }
    }
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    if (type == "response") {
      const std::string id = record.stringOr("id");
      const bool success = record.boolOr("success", false);
      const Json* data = record.find("data");
      if (!success) {
        std::string error = record.stringOr("error", "RPC command failed");
        addNoticeLocked(error, true);
        return;
      }
      if (id.rfind("bug_report", 0) == 0) {
        if (data && data->isObject()) {
          const std::string path = data->stringOr("path");
          if (!path.empty()) addNoticeLocked("Bug report written to: " + path, false);
        }
        return;
      }
      if ((id.rfind("init_state", 0) == 0 || id.rfind("sync_state", 0) == 0 ||
           id.rfind("state_refresh", 0) == 0) &&
          data && data->isObject()) {
        applyStateDataLocked(*data);
      } else if ((id.rfind("init_messages", 0) == 0 ||
                  id.rfind("sync_messages", 0) == 0) &&
                 data && data->isObject()) {
        state.items.clear();
        state.cost = 0.0;
        state.costKnown = false;
        if (const Json* messages = data->find("messages"); messages && messages->isArray()) {
          for (const auto& message : messages->asArray()) {
            if (!message.isObject()) continue;
            const std::string role = message.stringOr("role");
            if (role == "system") continue;
            if (role == "assistant" || role == "toolResult") {
              if (const Json* usage = message.find("usage"); usage && usage->isObject()) {
                if (const Json* cost = usage->find("cost"); cost && cost->isObject()) {
                  state.cost += cost->doubleOr("total", 0.0);
                  state.costKnown = true;
                }
              }
            }
            TranscriptItem item;
            item.role = role == "user" ? "user"
                                        : (role == "toolResult" ? "tool"
                                           : (role == "custom" ? "custom" : "assistant"));
            item.text = messageText(message);
            item.raw = message;
            if (role == "toolResult") {
              item.toolName = message.stringOr("toolName");
              item.toolHasResult = true;
              std::vector<Json> images;
              item.text = toolResultDisplayText(message, item.toolName, &images);
              item.images = std::move(images);
            } else {
              extractImageBlocks(message.find("content"), &item.images);
            }
            if (role == "custom") item.customType = message.stringOr("customType");
            if (role == "assistant") {
              if (const Json* content = message.find("content"); content && content->isArray()) {
                for (const auto& block : content->asArray()) {
                  if (!block.isObject()) continue;
                  if (block.stringOr("type") == "toolCall") {
                    item.text += std::string("\n→ ") + block.stringOr("name") + " " +
                                 (block.find("arguments") ? block.find("arguments")->dump() : "{}");
                  }
                }
              }
            }
            if (!item.text.empty()) addItemLocked(std::move(item));
          }
        }
      } else if ((id.rfind("init_ui_settings", 0) == 0 ||
                  id.rfind("sync_ui_settings", 0) == 0) &&
                 data && data->isObject()) {
        applyUiSettingsLocked(*data);
      } else if ((id.rfind("init_commands", 0) == 0 ||
                  id.rfind("sync_commands", 0) == 0) &&
                 data && data->isObject()) {
        state.commands.clear();
        if (const Json* commands = data->find("commands"); commands && commands->isArray()) {
          for (const auto& command : commands->asArray()) {
            if (!command.isObject()) continue;
            state.commands.push_back({command.stringOr("name"),
                                      command.stringOr("description")});
          }
        }
      } else if (id == "sel_models" && data && data->isObject()) {
        Selector selector;
        selector.active = true;
        selector.kind = "model";
        selector.title = "Select Model";
        if (const Json* models = data->find("models"); models && models->isArray()) {
          for (const auto& model : models->asArray()) {
            if (!model.isObject()) continue;
            const std::string provider = model.stringOr("provider");
            const std::string modelId = model.stringOr("id");
            if (modelId.empty()) continue;
            SelectorItem item;
            item.label = (provider.empty() ? std::string() : provider + "/") + modelId;
            const std::string name = model.stringOr("name");
            if (!name.empty() && name != modelId) item.secondary = name;
            item.value = provider + "\x1f" + modelId;
            const bool current = provider == state.provider && modelId == state.model;
            if (current) selector.selected = static_cast<int>(selector.items.size());
            selector.items.push_back(std::move(item));
          }
        }
        if (selector.items.empty()) {
          addNoticeLocked("No models available", true);
        } else {
          ensureSelectorVisible(selector);
          state.selector = std::move(selector);
          state.notice.clear();
        }
      } else if (id == "sel_scoped_models" && data && data->isObject()) {
        state.scopedModelsSearch.clear();
        state.scopedModelsAll = true;
        state.scopedModelsEnabled.clear();
        state.scopedModelsAllKeys.clear();
        state.scopedModelsCatalog.clear();
        state.scopedModelsUnmatched.clear();
        if (const Json* models = data->find("models"); models && models->isArray()) {
          for (const auto& model : models->asArray()) {
            if (!model.isObject()) continue;
            const std::string provider = model.stringOr("provider");
            const std::string modelId = model.stringOr("id");
            if (modelId.empty()) continue;
            const std::string key = (provider.empty() ? std::string() : provider + "/") + modelId;
            state.scopedModelsCatalog.push_back({key, model.stringOr("name")});
            state.scopedModelsAllKeys.push_back(key);
          }
        }
        // Resolve the configured scope patterns into an ordered enabled list.
        std::vector<std::string> patterns;
        if (const Json* enabled = data->find("enabledModels"); enabled && enabled->isArray()) {
          for (const auto& pattern : enabled->asArray()) {
            if (pattern.isString()) patterns.push_back(pattern.asString());
          }
        }
        if (!patterns.empty()) {
          state.scopedModelsAll = false;
          for (const auto& pattern : patterns) {
            bool matched = false;
            for (const auto& entry : state.scopedModelsCatalog) {
              if (scopedModelPatternMatches(pattern, entry.first) &&
                  !scopedListContains(state.scopedModelsEnabled, entry.first)) {
                state.scopedModelsEnabled.push_back(entry.first);
                matched = true;
              }
            }
            if (!matched) state.scopedModelsUnmatched.push_back(pattern);
          }
        }
        Selector selector = buildScopedModelsSelectorLocked();
        if (selector.items.empty()) {
          addNoticeLocked("No models available", true);
          state.selector = Selector{};
        } else {
          ensureSelectorVisible(selector);
          state.selector = std::move(selector);
          state.notice.clear();
        }
      } else if (id == "sel_thinking_levels" && data && data->isObject()) {
        Selector selector;
        selector.active = true;
        selector.kind = "thinking";
        selector.title = "Thinking Level";
        if (const Json* levels = data->find("levels"); levels && levels->isArray()) {
          for (const auto& level : levels->asArray()) {
            if (!level.isString()) continue;
            SelectorItem item;
            item.label = level.asString();
            item.value = level.asString();
            if (level.asString() == state.thinking) {
              selector.selected = static_cast<int>(selector.items.size());
            }
            selector.items.push_back(std::move(item));
          }
        }
        if (selector.items.empty()) {
          addNoticeLocked("No thinking levels available", true);
        } else {
          ensureSelectorVisible(selector);
          state.selector = std::move(selector);
          state.notice.clear();
        }
      } else if (id == "sel_session_stats" && data && data->isObject()) {
        Selector selector;
        selector.active = true;
        selector.readOnly = true;
        selector.kind = "session";
        selector.title = "Session Info";
        auto add = [&](const std::string& label, const std::string& value) {
          selector.items.push_back({label + ": " + value, "", ""});
        };
        add("Session ID", data->stringOr("sessionId"));
        if (!state.sessionName.empty()) add("Session Name", state.sessionName);
        const std::string file = data->stringOr("sessionFile");
        add("Session File", file.empty() ? "(not persisted)" : file);
        add("Total Messages", std::to_string(data->intOr("totalMessages", 0)));
        add("User Messages", std::to_string(data->intOr("userMessages", 0)));
        add("Assistant Messages", std::to_string(data->intOr("assistantMessages", 0)));
        add("Tool Calls", std::to_string(data->intOr("toolCalls", 0)));
        add("Tool Results", std::to_string(data->intOr("toolResults", 0)));
        if (const Json* tokens = data->find("tokens"); tokens && tokens->isObject()) {
          add("Tokens", "input " + std::to_string(tokens->intOr("input", 0)) + ", output " +
                             std::to_string(tokens->intOr("output", 0)) + ", cacheRead " +
                             std::to_string(tokens->intOr("cacheRead", 0)) + ", cacheWrite " +
                             std::to_string(tokens->intOr("cacheWrite", 0)) + ", total " +
                             std::to_string(tokens->intOr("total", 0)));
        }
        std::ostringstream cost;
        cost << "$" << data->doubleOr("cost", 0.0);
        add("Cost", cost.str());
        const std::string billingLabel = data->stringOr("billingLabel");
        if (!billingLabel.empty()) add("Billing", billingLabel);
        if (state.cacheWarmingStatusData.isObject()) {
          add("Cache Warming Mode", state.cacheWarmingStatusData.stringOr("mode", "idle"));
          const Json* warmStatus = state.cacheWarmingStatusData.find("cacheWarming");
          if (warmStatus && warmStatus->isObject()) {
            std::string status = warmStatus->stringOr("state", "inactive");
            const std::string reason = warmStatus->stringOr("reason");
            if (!reason.empty()) status += " (" + reason + ")";
            add("Cache Warming Status", status);
          }
        }
        // Cost/token totals per provider/model actually used.
        if (const Json* breakdown = data->find("costBreakdown"); breakdown && breakdown->isArray()) {
          for (const auto& row : breakdown->asArray()) {
            if (!row.isObject()) continue;
            std::ostringstream line;
            line << row.stringOr("key") << ": $" << row.doubleOr("cost", 0.0) << " ("
                 << row.intOr("tokens", 0) << " tokens)";
            add("Usage", line.str());
          }
        }
        ensureSelectorVisible(selector);
        state.selector = std::move(selector);
        state.notice.clear();
      } else if ((id.rfind("init_shortcuts", 0) == 0 ||
                  id.rfind("sync_shortcuts", 0) == 0) && data && data->isObject()) {
        state.shortcuts.clear();
        if (const Json* shortcuts = data->find("shortcuts"); shortcuts && shortcuts->isArray()) {
          for (const auto& item : shortcuts->asArray()) {
            if (!item.isObject()) continue;
            std::string key = item.stringOr("shortcut");
            for (char& c : key) {
              c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (!key.empty()) state.shortcuts[key] = item.stringOr("description");
          }
        }
      } else if (id == "sel_tree" && data && data->isObject()) {
        const std::string leafId = data->stringOr("leafId");
        const bool reopening = !state.treeReturnSelection.empty();
        state.treeLeafId = leafId;
        state.branchSummarySkipPrompt = data->boolOr("branchSummarySkipPrompt", false);
        if (const Json* tree = data->find("tree"); tree && tree->isArray()) {
          state.treeData = *tree;
        } else {
          state.treeData = Json::array();
        }
        if (!reopening) {
          state.treeFilterMode = state.treeFilterModeSetting;
          state.treeSearch.clear();
          state.treeSearchEditing = false;
        }
        Selector selector = buildTreeSelectorLocked();
        if (selector.selected >= static_cast<int>(selector.items.size())) selector.selected = 0;
        if (!state.treeReturnSelection.empty()) {
          for (size_t i = 0; i < selector.items.size(); ++i) {
            if (selector.items[i].value == state.treeReturnSelection) {
              selector.selected = static_cast<int>(i);
              break;
            }
          }
          state.treeReturnSelection.clear();
        }
        if (selector.items.empty()) {
          state.selector = Selector{};
          addNoticeLocked("No entries found", false);
        } else {
          ensureSelectorVisible(selector);
          state.selector = std::move(selector);
          state.notice.clear();
        }
      } else if (id == "sel_set_model" && data && data->isObject()) {
        const Json* model = data->find("model");
        if (model && model->isObject()) {
          state.provider = model->stringOr("provider");
          state.model = model->stringOr("id");
        } else {
          state.provider = data->stringOr("provider");
          state.model = data->stringOr("id");
        }
        addNoticeLocked("Model: " + state.provider + "/" + state.model, false);
      } else if (id == "sel_set_thinking") {
        addNoticeLocked("Thinking level: " + state.thinking, false);
      } else if (id == "sel_mcp" && data && data->isObject()) {
        Selector selector;
        selector.active = true;
        selector.readOnly = true;
        selector.kind = "mcp";
        selector.title = "MCP Servers";
        const Json* servers = data->find("servers");
        if (servers && servers->isArray()) {
          for (const auto& server : servers->asArray()) {
            if (!server.isObject()) continue;
            const std::string name = server.stringOr("name");
            const std::string transport = server.stringOr("transport");
            const std::string endpoint = server.stringOr("endpoint");
            selector.items.push_back(
                {(name.empty() ? std::string("server") : name) + "  [" + transport + "]" +
                     (endpoint.empty() ? std::string() : " " + endpoint),
                 "", ""});
            if (const Json* tools = server.find("tools"); tools && tools->isArray()) {
              for (const auto& tool : tools->asArray()) {
                if (tool.isString()) selector.items.push_back({"  tool: " + tool.asString(), "", ""});
              }
            }
          }
        }
        if (selector.items.empty()) {
          addNoticeLocked("No MCP servers connected.", false);
        } else {
          ensureSelectorVisible(selector);
          state.selector = std::move(selector);
          state.notice.clear();
        }
      } else if (id == "sel_fork" && data && data->isObject()) {
        Selector selector;
        selector.active = true;
        selector.kind = "fork";
        selector.title = "Fork from User Message";
        if (const Json* messages = data->find("messages"); messages && messages->isArray()) {
          for (const auto& message : messages->asArray()) {
            if (!message.isObject()) continue;
            const std::string text = message.stringOr("text");
            const std::string entryId = message.stringOr("entryId");
            if (entryId.empty()) continue;
            selector.items.push_back({oneLinePreview(text, 100), entryId, ""});
          }
        }
        if (selector.items.empty()) {
          addNoticeLocked("No user messages to fork from.", true);
        } else {
          ensureSelectorVisible(selector);
          state.selector = std::move(selector);
          state.notice.clear();
        }
      } else if (id == "sel_copy" && data && data->isObject()) {
        const std::string text = data->stringOr("text");
        if (text.empty()) {
          addNoticeLocked("No assistant message to copy.", true);
        } else {
          // OSC 52 clipboard escape; supported by most modern terminals.
          const std::string sequence = "\x1b]52;c;" + base64Encode(text) + "\x07";
          std::cout << sequence << std::flush;
          addNoticeLocked("Copied last assistant message to clipboard.", false);
        }
      } else if (id == "sel_fork_apply") {
        refreshSessionLocked();
        addNoticeLocked("Session forked.", false);
      } else if (id == "sel_clone") {
        refreshSessionLocked();
        addNoticeLocked("Session cloned.", false);
      } else if ((id == "sel_trust_status" || id == "init_trust_status") && data &&
                 data->isObject()) {
        applyTrustStatusLocked(*data, id == "init_trust_status");
      } else if (id == "sel_setting_update" && data && data->isObject()) {
        state.settingsData = *data;
        applyUiSettingsLocked(*data);
        state.selector = buildSettingsSelector(*data);
        // `enableSkillCommands` changes command discovery: refresh help/autocomplete.
        sendSimpleRequest("sync_commands", "get_commands");
        addNoticeLocked("Settings updated.", false);
      } else if (id == "sel_set_trust" && data && data->isObject()) {
        const bool trusted = data->boolOr("trusted", false);
        addNoticeLocked("Saved trust decision: " + std::string(trusted ? "trusted" : "untrusted") +
                            ". Restart pi-cpp for this to take effect.",
                        false);
      } else if (id == "sel_share_session" && data && data->isObject()) {
        const std::string url = data->stringOr("url");
        const std::string path = data->stringOr("path");
        const std::string destination = data->stringOr("destination");
        const bool localFallback = data->stringOr("fallback") == "local";
        if (!url.empty()) {
          addNoticeLocked("Share URL: " + url +
                              (destination == "radius" ? " (Radius)" : " (GitHub gist)"),
                          false);
        } else if (localFallback) {
          addNoticeLocked("GitHub CLI unavailable; exported the session to " + path, false);
        } else {
          addNoticeLocked("Session HTML exported: " + path, false);
        }
      } else if (id == "sel_switch_leaf") {
        const bool cancelled = data && data->isObject() && data->boolOr("cancelled", false);
        const bool aborted = data && data->isObject() && data->boolOr("aborted", false);
        if (cancelled) {
          addNoticeLocked(aborted ? "Branch summarization cancelled."
                                  : "Navigation cancelled.",
                          false);
        } else {
          const std::string editorText =
              data && data->isObject() ? data->stringOr("editorText") : std::string();
          const bool hadSummary =
              data && data->isObject() && data->find("summaryEntry") != nullptr;
          if (!editorText.empty()) state.editorTextToApply = editorText;
          refreshSessionLocked();
          addNoticeLocked(hadSummary ? "Navigated with branch summary." : "Switched branch.",
                          false);
        }
      } else if (id == "sel_set_label") {
        sendSimpleRequest("sel_tree", "get_tree");
        addNoticeLocked("Session label updated.", false);
      } else if (id == "sel_switch_session") {
        refreshSessionLocked();
        addNoticeLocked("Session resumed.", false);
      } else if (id == "sel_import" && data && data->isObject()) {
        addNoticeLocked("Imported " + data->stringOr("id") + ".", false);
        Json request = Json::object();
        request.set("id", "sel_import_switch");
        request.set("type", "switch_session");
        request.set("sessionPath", data->stringOr("path"));
        sendRaw(request);
      } else if (id == "sel_import_switch") {
        refreshSessionLocked();
        addNoticeLocked("Session imported.", false);
      } else if (id.rfind("prompt_", 0) == 0 && data && data->isObject()) {
        const std::string disposition = data->stringOr("disposition");
        if (disposition == "handled") {
          if (const Json* commands = data->find("commands"); commands && commands->isArray()) {
            std::string lines;
            for (const auto& command : commands->asArray()) {
              std::string name;
              std::string desc;
              if (command.isString()) {
                name = command.asString();
              } else if (command.isObject()) {
                name = command.stringOr("name");
                desc = command.stringOr("description");
              } else {
                continue;
              }
              if (name.empty()) continue;
              if (!lines.empty()) lines += "\n";
              lines += "/" + name + (desc.empty() ? "" : "  " + desc);
            }
            addNoticeLocked(lines.empty() ? "OK" : lines, false);
          } else if (data->stringOr("path").size() && data->stringOr("format").size()) {
            addNoticeLocked("Exported " + data->stringOr("format") + ": " +
                                data->stringOr("path"),
                            false);
          } else if (data->has("cwd") && data->has("autoCompaction")) {
            state.settingsData = *data;
            applyUiSettingsLocked(*data);
            state.settingsSelectedIndex = 0;
            state.settingsSearch.clear();
            state.settingsSearchEditing = false;
            state.selector = buildSettingsSelector(*data);
            state.notice = "Enter edits; changes are saved to settings.json.";
            state.noticeError = false;
          } else if (data->stringOr("message").size()) {
            addNoticeLocked(data->stringOr("message"), false);
          } else if (data->stringOr("model").size()) {
            addNoticeLocked("Model: " + data->stringOr("provider") + "/" + data->stringOr("model"),
                            false);
          } else if (data->stringOr("thinkingLevel").size()) {
            addNoticeLocked("Thinking level: " + data->stringOr("thinkingLevel"), false);
          } else if (data->stringOr("name").size()) {
            addNoticeLocked("Session name: " + data->stringOr("name"), false);
          } else if (data->stringOr("summary").size()) {
            addNoticeLocked("Compacted conversation.", false);
          }
        } else if (disposition == "queued") {
          addNoticeLocked("Queued.", false);
        }
      } else if (id.rfind("ui_", 0) == 0) {
        // fire-and-forget extension UI response ignored
      }
      return;
    }
    if (type == "billing_label") {
      state.billingLabel = record.stringOr("label");
      return;
    }
    if (type == "session_notice") {
      const std::string kind = record.stringOr("kind");
      const std::string text = record.stringOr("text");
      if (text.empty()) return;
      if (kind == "cache_warming") {
        const std::string note = record.stringOr("note");
        const double amount = record.doubleOr("amount", 0.0);
        if (!state.items.empty()) {
          TranscriptItem& last = state.items.back();
          if (last.role == "notice" && last.customType == "cache_warming" &&
              last.raw.isObject() && last.raw.stringOr("note") == note) {
            const double total = last.raw.doubleOr("total", 0.0) + amount;
            last.raw.set("total", total);
            char buffer[96];
            std::snprintf(buffer, sizeof(buffer), "%.6f", total);
            std::string cost = buffer;
            const size_t dot = cost.find('.');
            if (dot != std::string::npos) {
              size_t end = cost.size();
              while (end > dot + 4 && cost[end - 1] == '0') --end;
              cost.resize(end);
            }
            last.text = "Cache warmed" + (note.empty() ? std::string() : " (" + note + ")") +
                        ": $" + cost;
            return;
          }
        }
        TranscriptItem item;
        item.role = "notice";
        item.customType = "cache_warming";
        item.text = text;
        item.raw = Json::object();
        item.raw.set("note", note);
        item.raw.set("total", amount);
        addItemLocked(std::move(item));
        return;
      }
      TranscriptItem item;
      item.role = "notice";
      item.customType = kind;
      item.text = text;
      item.raw = record;
      addItemLocked(std::move(item));
      return;
    }
    if (type == "thinking_level_changed") {
      state.thinking = record.stringOr("level");
      return;
    }
    if (type == "session_start") {
      const std::string reason = record.stringOr("reason");
      if (reason != "startup") {
        refreshSessionLocked();
      }
      return;
    }
    if (type == "message_start") {
      const Json* message = record.find("message");
      if (!message || !message->isObject()) return;
      const std::string role = message->stringOr("role");
      if (role == "system") return;
      TranscriptItem item;
      item.role = role == "user" ? "user" : (role == "custom" ? "custom" : "assistant");
      item.text = messageText(*message);
      item.raw = *message;
      item.customType = message->stringOr("customType");
      item.streaming = role == "assistant";
      const int index = addItemLocked(std::move(item));
      if (role == "assistant") state.assistantItemIndex = index;
      return;
    }
    if (type == "message_update") {
      const Json* inner = record.find("assistantMessageEvent");
      if (!inner || !inner->isObject() || state.assistantItemIndex < 0 ||
          state.assistantItemIndex >= static_cast<int>(state.items.size())) {
        return;
      }
      TranscriptItem& item = state.items[static_cast<size_t>(state.assistantItemIndex)];
      const std::string innerType = inner->stringOr("type");
      if (innerType == "text_delta") {
        item.text += inner->stringOr("delta");
      } else if (innerType == "thinking_delta") {
        item.thinking += inner->stringOr("delta");
      }
      return;
    }
    if (type == "message_end") {
      const Json* message = record.find("message");
      if (!message || !message->isObject()) return;
      const std::string role = message->stringOr("role");
      if (role != "assistant") return;
      if (state.assistantItemIndex < 0 ||
          state.assistantItemIndex >= static_cast<int>(state.items.size())) {
        return;
      }
      TranscriptItem& item = state.items[static_cast<size_t>(state.assistantItemIndex)];
      item.streaming = false;
      item.text = messageText(*message);
      item.images.clear();
      extractImageBlocks(message->find("content"), &item.images);
      if (const Json* content = message->find("content"); content && content->isArray()) {
        for (const auto& block : content->asArray()) {
          if (!block.isObject()) continue;
          if (block.stringOr("type") == "toolCall") {
            const Json* args = block.find("arguments");
            item.text += "\n→ " + block.stringOr("name") + " " + (args ? args->dump() : "{}");
          }
        }
      }
      const std::string stopReason = message->stringOr("stopReason");
      if (stopReason == "error" || stopReason == "aborted") {
        const std::string error = message->stringOr("errorMessage");
        item.isError = true;
        if (!error.empty()) item.text = error;
        else if (item.text.empty()) item.text = "Request " + stopReason;
      }
      if (const Json* usage = message->find("usage"); usage && usage->isObject()) {
        const Json* cost = usage->find("cost");
        if (cost && cost->isObject()) {
          state.cost += cost->doubleOr("total", 0.0);
          state.costKnown = true;
        }
      }
      state.assistantItemIndex = -1;
      return;
    }
    if (type == "tool_execution_start") {
      TranscriptItem item;
      item.role = "tool";
      item.toolName = record.stringOr("toolName");
      item.toolCallId = record.stringOr("toolCallId");
      item.parentToolCallId = record.stringOr("parentToolCallId");
      if (const Json* args = record.find("args"); args) item.text = args->dump();
      item.raw = record;
      const int index = addItemLocked(std::move(item));
      state.activeTools[record.stringOr("toolCallId")] = static_cast<size_t>(index);
      return;
    }
    if (type == "tool_execution_end") {
      const std::string callId = record.stringOr("toolCallId");
      auto it = state.activeTools.find(callId);
      if (it == state.activeTools.end() || it->second >= state.items.size()) return;
      TranscriptItem& item = state.items[it->second];
      std::string resultText;
      std::vector<Json> images;
      if (const Json* result = record.find("result"); result) {
        resultText = toolResultDisplayText(*result, item.toolName, &images);
      } else {
        resultText = record.stringOr("result");
      }
      item.text = truncateText(resultText, 4000);
      item.images = std::move(images);
      item.raw = record;
      item.isError = record.boolOr("isError", false);
      item.toolHasResult = true;
      state.activeTools.erase(it);
      return;
    }
    if (type == "agent_start") {
      state.streaming = true;
      state.notice.clear();
      return;
    }
    if (type == "agent_end") {
      const std::string error = record.stringOr("errorMessage");
      if (!error.empty()) {
        addNoticeLocked(error, true);
        TranscriptItem item;
        item.role = "error";
        item.isError = true;
        item.text = error;
        addItemLocked(std::move(item));
      }
      return;
    }
    if (type == "agent_settled") {
      state.streaming = false;
      state.compacting = false;
      state.assistantItemIndex = -1;
      return;
    }
    if (type == "compaction_start") {
      state.compacting = true;
      addNoticeLocked("Compacting conversation...", false);
      return;
    }
    if (type == "compaction_end") {
      state.compacting = false;
      const std::string error = record.stringOr("errorMessage");
      if (record.boolOr("aborted", false)) addNoticeLocked("Compaction aborted.", false);
      else if (!error.empty()) addNoticeLocked(error, true);
      else addNoticeLocked("Compaction complete.", false);
      return;
    }
    if (type == "auto_retry_start") {
      addNoticeLocked("Retrying request (attempt " +
                          std::to_string(record.intOr("attempt", 0)) + ")...",
                      false);
      return;
    }
    if (type == "auto_retry_end") {
      if (record.boolOr("success", false)) addNoticeLocked("Retry succeeded.", false);
      return;
    }
    if (type == "session_info_changed") {
      state.sessionName = record.stringOr("name");
      return;
    }
    if (type == "extension_error") {
      addNoticeLocked(record.stringOr("error", "Extension error"), true);
      return;
    }
    if (type == "extension_ui_request") {
      const std::string method = record.stringOr("method");
      const std::string requestId = record.stringOr("id");
      if (method == "notify") {
        addNoticeLocked(record.stringOr("message", record.stringOr("notifyType", "notification")),
                        record.stringOr("notifyType") == "error");
      } else if (method == "setStatus") {
        state.extensionStatus = record.stringOr("statusText");
      } else if (method == "setWidget") {
        state.widgetLines.clear();
        if (const Json* lines = record.find("widgetLines"); lines && lines->isArray()) {
          for (const auto& line : lines->asArray()) {
            if (line.isString()) state.widgetLines.push_back(line.asString());
          }
        }
      } else if (method == "setTitle") {
        state.title = record.stringOr("title");
      } else if (method == "setEditorText") {
        // Handled by the UI thread through the shared draft variable below.
        state.pendingUi.savedDraft = record.stringOr("text");
        state.pendingUi.method = "__set_editor_text";
      } else if (method == "confirm" || method == "select" || method == "input" ||
                 method == "editor") {
        PendingUi pending;
        pending.active = true;
        pending.id = requestId;
        pending.method = method;
        pending.title = record.stringOr("title");
        pending.message = record.stringOr("message");
        if (const Json* opt = record.find("options"); opt && opt->isArray()) {
          for (const auto& value : opt->asArray()) {
            if (value.isString()) pending.options.push_back(value.asString());
          }
        }
        pending.allOptions = pending.options;
        state.pendingUi = std::move(pending);
      } else if (method == "custom") {
        state.customActive = true;
        state.customId = record.intOr("customId", 0);
        state.customOverlay = record.boolOr("overlay", false);
        state.customLines.clear();
        if (const Json* lines = record.find("lines"); lines && lines->isArray()) {
          for (const auto& line : lines->asArray()) {
            if (line.isString()) state.customLines.push_back(line.asString());
          }
        }
      } else if (method == "customClose") {
        if (!state.customActive || record.intOr("customId", 0) == state.customId) {
          state.customActive = false;
          state.customLines.clear();
        }
      } else if (method == "setWorkingMessage") {
        if (const Json* message = record.find("message"); message && message->isString()) {
          state.workingMessage = message->asString();
        } else state.workingMessage.clear();
      } else if (method == "setWorkingVisible") {
        state.workingVisible = record.boolOr("visible", true);
      } else if (method == "setWorkingIndicator") {
        state.workingFrames.clear();
        if (const Json* options = record.find("options"); options && options->isObject()) {
          if (const Json* frames = options->find("frames"); frames && frames->isArray()) {
            for (const auto& frame : frames->asArray()) {
              if (frame.isString()) state.workingFrames.push_back(frame.asString());
            }
          }
          state.workingIntervalMs = static_cast<int>(options->intOr("intervalMs", 0));
        }
      } else if (method == "setHiddenThinkingLabel") {
        if (const Json* label = record.find("label"); label && label->isString()) {
          state.hiddenThinkingLabel = label->asString();
        } else state.hiddenThinkingLabel.clear();
      } else if (method == "setFooter" || method == "setHeader") {
        std::vector<std::string> lines;
        if (const Json* arr = record.find("lines"); arr && arr->isArray()) {
          for (const auto& line : arr->asArray()) {
            if (line.isString()) lines.push_back(line.asString());
          }
        }
        if (method == "setFooter") state.footerLines = std::move(lines);
        else state.headerLines = std::move(lines);
      } else if (method == "terminalInput") {
        state.terminalInputEnabled = record.boolOr("enabled", true);
      } else if (method == "setEditorComponent") {
        state.customEditorEnabled = record.boolOr("enabled", false);
        state.editorDirty = true;
        state.editorLines.clear();
      } else if (method == "setToolsExpanded") {
        state.toolsExpanded = record.boolOr("expanded", false);
      } else if (method == "pasteToEditor") {
        if (const Json* text = record.find("text"); text && text->isString()) {
          state.pendingUi.savedDraft = text->asString();
          state.pendingUi.method = "__append_editor_text";
        }
      } else if (method == "editorRender") {
        // The editor component paints itself in the input area when enabled.
      } else if (method == "editorEvent") {
        const std::string kind = record.stringOr("kind");
        state.pendingUi.savedDraft = record.stringOr("value");
        if (kind == "submit") state.pendingUi.method = "__editor_submit";
        else if (kind == "change") state.pendingUi.method = "__editor_change";
        else if (kind == "escape") state.pendingUi.method = "__editor_escape";
      }
      return;
    }
  };

  std::string input;
  int inputCursor = 0;
  int transcriptScroll = 0;
  int shortcutRequestSeq = 0;
  bool inputModal = false;
  std::string modalDraft;
  std::string modalPrefill;

  auto setInput = [&](const std::string& value) {
    input = value;
    inputCursor = static_cast<int>(input.size());
  };

  auto insertNewline = [&]() {
    const int position = std::max(0, std::min(inputCursor, static_cast<int>(input.size())));
    input.insert(input.begin() + position, '\n');
    inputCursor = position + 1;
  };

  auto sendPrompt = [&](const std::string& text) {
    if (text.empty()) return;
    transcriptScroll = 0;
    Json command = Json::object();
    command.set("id", "prompt_" + std::to_string(++nextRequestId));
    command.set("type", "prompt");
    command.set("message", text);
    bool isStreaming = false;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      isStreaming = state.streaming;
    }
    if (isStreaming && text[0] != '/') command.set("streamingBehavior", "steer");
    sendRaw(command);
  };

  auto sendUi = [&](const std::string& id, const Json& responseFields) {
    Json response = responseFields;
    response.set("type", "extension_ui_response");
    response.set("id", id);
    sendRaw(response);
  };

  auto navigateHistory = [&](bool older) {
    if (older) history.previous(input);
    else history.next(input);
    inputCursor = static_cast<int>(input.size());
  };

  auto openResumeSelector = [&]() {
    std::error_code ec;
    const fs::path cwdPath = fs::current_path(ec);
    const std::string cwd = ec ? std::string(".") : cwdPath.string();
    std::string sessionDir;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      sessionDir = state.sessionDir;
    }
    if (sessionDir.empty()) sessionDir = options.sessionDir;
    const auto sessions = detail::listSessions(cwd, sessionDir, configDir.string());
    if (sessions.empty()) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("No sessions found for " + cwd, true);
      return;
    }
    Selector selector;
    selector.active = true;
    selector.kind = "resume";
    selector.title = "Resume Session";
    std::string currentFile;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      currentFile = state.sessionFile;
    }
    std::error_code normEc;
    const std::string normalizedCurrent = currentFile.empty()
                                              ? std::string()
                                              : fs::weakly_canonical(fs::path(currentFile), normEc)
                                                    .string();
    for (size_t index = 0; index < sessions.size(); ++index) {
      const auto& session = sessions[index];
      std::string label = session.id;
      if (!session.timestamp.empty()) label += "  " + session.timestamp;
      std::error_code pathEc;
      const std::string normalized =
          fs::weakly_canonical(session.path, pathEc).string();
      const bool current = !normalizedCurrent.empty() && normalized == normalizedCurrent;
      if (current) label += "  (current)";
      SelectorItem item;
      item.label = label;
      item.value = session.path.string();
      item.secondary = session.cwd;
      if (current) selector.selected = static_cast<int>(index);
      selector.items.push_back(std::move(item));
    }
    ensureSelectorVisible(selector);
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    state.selector = std::move(selector);
    state.notice.clear();
  };

  auto openBranchSummaryChoice = [&](const std::string& entryId) {
    Selector choice;
    choice.active = true;
    choice.kind = "branch_summary_choice";
    choice.title = "Summarize branch?";
    choice.items = {
        {"No summary", "none", "Switch without summarizing"},
        {"Summarize", "summarize", "Summarize the abandoned branch"},
        {"Summarize with custom prompt", "custom", "Add custom focus instructions"},
    };
    ensureSelectorVisible(choice);
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    state.pendingTreeEntryId = entryId;
    state.selector = std::move(choice);
    state.notice.clear();
  };

  auto sendSwitchLeaf = [&](const std::string& entryId, bool summarize,
                            const std::string& customInstructions) {
    Json request = Json::object();
    request.set("id", "sel_switch_leaf");
    request.set("type", "switch_leaf");
    request.set("entryId", entryId);
    request.set("summarize", summarize);
    if (!customInstructions.empty()) request.set("customInstructions", customInstructions);
    sendRaw(request);
  };

  auto activateSelector = [&](const Selector& selector) {
    if (selector.items.empty()) return;
    const int index = std::max(0, std::min(selector.selected,
                                           static_cast<int>(selector.items.size()) - 1));
    const SelectorItem item = selector.items[static_cast<size_t>(index)];
    if (selector.readOnly) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      state.selector = Selector{};
      return;
    }
    if (selector.kind == "login") {
      const std::string provider = item.value;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
      }
      if (startLogin) startLogin(provider, false, false);
      return;
    }
    if (selector.kind == "history") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
      }
      setInput(item.value);
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Prompt history: selected.", false);
      }
      return;
    }
    if (selector.kind == "fork") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
        addNoticeLocked("Forking session...", false);
      }
      Json request = Json::object();
      request.set("id", "sel_fork_apply");
      request.set("type", "fork");
      request.set("entryId", item.value);
      sendRaw(request);
      return;
    }
    if (selector.kind == "tree") {
      const std::string entryId = item.value;
      bool noOp = false;
      bool skipPrompt = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
        const auto kindIt = state.treeEntryKinds.find(entryId);
        const std::string entryKind =
            kindIt == state.treeEntryKinds.end() ? std::string() : kindIt->second;
        if (!state.treeLeafId.empty() && entryId == state.treeLeafId &&
            entryKind != "message:user" && entryKind != "custom_message") {
          noOp = true;
        }
        skipPrompt = state.branchSummarySkipPrompt;
        state.pendingTreeEntryId = entryId;
        state.notice.clear();
        if (noOp) {
          addNoticeLocked("Already at this point.", false);
        } else if (skipPrompt) {
          addNoticeLocked("Switching branch...", false);
        }
      }
      if (noOp) return;
      if (skipPrompt) sendSwitchLeaf(entryId, false, "");
      else openBranchSummaryChoice(entryId);
      return;
    }
    if (selector.kind == "branch_summary_choice") {
      std::string entryId;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        entryId = state.pendingTreeEntryId;
        state.selector = Selector{};
        state.notice.clear();
        if (item.value == "none") addNoticeLocked("Switching branch...", false);
        else if (item.value == "summarize") addNoticeLocked("Summarizing branch...", false);
        else if (item.value == "custom") {
          state.summaryCustomActive = true;
          state.summaryCustomEntryId = entryId;
        }
      }
      if (item.value == "none") {
        sendSwitchLeaf(entryId, false, "");
      } else if (item.value == "summarize") {
        sendSwitchLeaf(entryId, true, "");
      } else if (item.value == "custom") {
        setInput("");
      }
      return;
    }
    if (selector.kind == "bug_consent") {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      if (item.value != "yes") {
        state.selector = Selector{};
        addNoticeLocked("Bug report cancelled", false);
        return;
      }
      Selector next;
      next.active = true;
      next.kind = "bug_transcript";
      next.title = "Include the session transcript?";
      next.items = {
          {"Yes, include the transcript", "yes",
           "Messages, model output, tool calls and their results"},
          {"No", "no", ""},
      };
      ensureSelectorVisible(next);
      state.selector = std::move(next);
      state.notice.clear();
      return;
    }
    if (selector.kind == "bug_transcript") {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      state.bugIncludeTranscript = item.value == "yes";
      if (!state.bugIncludeTranscript) {
        Selector next;
        next.active = true;
        next.kind = "bug_summary";
        next.title = "Attach a summary written by the current model?";
        next.items = {
            {"Yes, generate a summary", "yes",
             "The transcript stays on this machine; only the summary is attached"},
            {"No", "no", ""},
        };
        ensureSelectorVisible(next);
        state.selector = std::move(next);
        state.notice.clear();
        return;
      }
      openBugDeliverySelectorLocked();
      return;
    }
    if (selector.kind == "bug_summary") {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      state.bugIncludeSummary = item.value == "yes";
      openBugDeliverySelectorLocked();
      return;
    }
    if (selector.kind == "bug_delivery") {
      std::string hint;
      bool includeTranscript = false;
      bool includeSummary = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (item.value != "zip") {
          state.selector = Selector{};
          addNoticeLocked("Bug report cancelled", false);
          return;
        }
        hint = state.bugHint;
        includeTranscript = state.bugIncludeTranscript;
        includeSummary = state.bugIncludeSummary;
        state.selector = Selector{};
        addNoticeLocked("Creating bug report...", false);
      }
      Json request = Json::object();
      request.set("id", "bug_report");
      request.set("type", "create_bug_report");
      request.set("hint", hint);
      request.set("includeTranscript", includeTranscript);
      request.set("includeSummary", includeSummary);
      sendRaw(request);
      return;
    }
    if (selector.kind == "scoped_models") {
      // Upstream `tui.select.confirm` toggles the selected model.
      scopedModelsToggle(item.value);
      return;
    }
    if (selector.kind == "import_confirm") {
      if (item.value != "import") {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.pendingImportPath.clear();
        state.selector = Selector{};
        return;
      }
      std::string path;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        path = state.pendingImportPath;
        state.pendingImportPath.clear();
        state.selector = Selector{};
        addNoticeLocked("Importing session...", false);
      }
      Json request = Json::object();
      request.set("id", "sel_import");
      request.set("type", "import_session");
      request.set("path", path);
      sendRaw(request);
      return;
    }
    if (selector.kind == "settings") {
      if (item.disabled || item.value.empty()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Read-only setting.", false);
        return;
      }
      if (item.value == "open:model" || item.value == "open:thinking") {
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.settingsSelectedIndex = index;
          state.selector = Selector{};
          addNoticeLocked(item.value == "open:model" ? "Loading models..." : "Loading thinking levels...", false);
        }
        if (item.value == "open:model") {
          sendSimpleRequest("sel_models", "get_available_models");
        } else {
          sendSimpleRequest("sel_thinking_levels", "get_available_thinking_levels");
        }
        return;
      }
      Json patch = Json::object();
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.settingsSelectedIndex = index;
        const Json& data = state.settingsData;
        auto nestedInt = [&](const char* outer, const char* inner, int64_t fallback) {
          const Json* section = data.find(outer);
          return section && section->isObject() ? section->intOr(inner, fallback) : fallback;
        };
        auto nestedBool = [&](const char* outer, const char* inner, bool fallback) {
          const Json* section = data.find(outer);
          return section && section->isObject() ? section->boolOr(inner, fallback) : fallback;
        };
        auto cycleInt = [](int64_t current, const std::vector<int64_t>& values) {
          for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] == current) return values[(i + 1) % values.size()];
          }
          return values.front();
        };
        auto setSectionNumber = [&](const char* sectionName, const char* key, int64_t value) {
          Json section = Json::object();
          section.set(key, value);
          patch.set(sectionName, std::move(section));
        };
        auto setSectionBool = [&](const char* sectionName, const char* key, bool value) {
          Json section = Json::object();
          section.set(key, value);
          patch.set(sectionName, std::move(section));
        };
        if (item.value == "edit:compaction.enabled") {
          Json section = Json::object();
          section.set("enabled", !data.boolOr("autoCompaction", false));
          patch.set("compaction", std::move(section));
        } else if (item.value == "edit:retry.enabled") {
          Json section = Json::object();
          section.set("enabled", !data.boolOr("autoRetry", true));
          patch.set("retry", std::move(section));
        } else if (item.value == "edit:terminal.showImages") {
          Json section = Json::object();
          section.set("showImages", !data.boolOr("showImages", true));
          patch.set("terminal", std::move(section));
        } else if (item.value == "edit:hideThinkingBlock") {
          patch.set("hideThinkingBlock", !data.boolOr("hideThinkingBlock", false));
        } else if (item.value == "edit:collapseChangelog") {
          patch.set("collapseChangelog", !data.boolOr("collapseChangelog", false));
        } else if (item.value == "edit:enableSkillCommands") {
          patch.set("enableSkillCommands", !data.boolOr("enableSkillCommands", true));
        } else if (item.value == "cycle:doubleEscapeAction") {
          const std::string current = data.stringOr("doubleEscapeAction", "tree");
          std::vector<std::string> values = {"tree", "fork", "none"};
          size_t next = 0;
          for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] == current) {
              next = (i + 1) % values.size();
              break;
            }
          }
          patch.set("doubleEscapeAction", values[next]);
        } else if (item.value == "cycle:treeFilterMode") {
          const std::string current = data.stringOr("treeFilterMode", "default");
          std::vector<std::string> values = {"default", "no-tools", "user-only",
                                             "labeled-only", "all"};
          size_t next = 0;
          for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] == current) {
              next = (i + 1) % values.size();
              break;
            }
          }
          patch.set("treeFilterMode", values[next]);
        } else if (item.value == "cycle:sessionShareDestination") {
          const std::string current = data.stringOr("sessionShareDestination", "auto");
          const std::vector<std::string> values = {"auto", "gist", "radius"};
          size_t next = 0;
          for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] == current) {
              next = (i + 1) % values.size();
              break;
            }
          }
          patch.set("sessionShareDestination", values[next]);
        } else if (item.value == "cycle:cacheWarming") {
          const std::string current = data.stringOr("cacheWarming", "idle");
          const std::vector<std::string> values = {"off", "streaming", "idle"};
          size_t next = 0;
          for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] == current) {
              next = (i + 1) % values.size();
              break;
            }
          }
          patch.set("cacheWarming", values[next]);
        } else if (item.value.rfind("edit:notices.", 0) == 0) {
          const std::string key = item.value.substr(std::string("edit:notices.").size());
          const Json* notices = data.find("notices");
          const bool current = notices && notices->isObject()
                                   ? notices->boolOr(key, false)
                                   : false;
          Json patched = Json::object();
          patched.set(key, !current);
          patch.set("notices", std::move(patched));
        } else if (item.value.rfind("edit:warnings.", 0) == 0) {
          const std::string key = item.value.substr(std::string("edit:warnings.").size());
          const Json* warnings = data.find("warnings");
          const bool current = warnings && warnings->isObject()
                                   ? warnings->boolOr(key, true)
                                   : true;
          Json patchedWarnings = Json::object();
          patchedWarnings.set(key, !current);
          patch.set("warnings", std::move(patchedWarnings));
        } else if (item.value == "cycle:steeringMode") {
          const std::string current = data.stringOr("steeringMode", "one-at-a-time");
          patch.set("steeringMode", current == "all" ? "one-at-a-time" : "all");
        } else if (item.value == "cycle:followUpMode") {
          const std::string current = data.stringOr("followUpMode", "one-at-a-time");
          patch.set("followUpMode", current == "all" ? "one-at-a-time" : "all");
        } else if (item.value == "cycle:transport") {
          const std::string current = data.stringOr("transport", "auto");
          const std::vector<std::string> values = {"sse", "websocket", "websocket-cached", "auto"};
          size_t next = 0;
          for (size_t i = 0; i < values.size(); ++i) {
            if (values[i] == current) {
              next = (i + 1) % values.size();
              break;
            }
          }
          patch.set("transport", values[next]);
        } else if (item.value == "cycle:imageWidthCells") {
          const int64_t current = data.intOr("imageWidthCells", 60);
          const int64_t values[] = {40, 60, 80, 100, 120};
          int64_t next = values[0];
          for (size_t i = 0; i < 5; ++i) {
            if (values[i] == current) {
              next = values[(i + 1) % 5];
              break;
            }
          }
          Json section = Json::object();
          section.set("imageWidthCells", next);
          patch.set("terminal", std::move(section));
        } else if (item.value == "cycle:codemode.mode") {
          const Json* section = data.find("codemode");
          const std::string current = section && section->isObject()
                                          ? section->stringOr("mode", "on") : "on";
          Json codemode = Json::object();
          codemode.set("mode", current == "only" ? "on" : "only");
          patch.set("codemode", std::move(codemode));
        } else if (item.value == "cycle:codemode.inlineBudget") {
          setSectionNumber("codemode", "inlineBudget",
                           cycleInt(nestedInt("codemode", "inlineBudget", 0),
                                    {0, 4096, 8192, 16384}));
        } else if (item.value == "cycle:codemode.timeoutMs") {
          setSectionNumber("codemode", "timeoutMs",
                           cycleInt(nestedInt("codemode", "timeoutMs", 30000),
                                    {10000, 30000, 60000, 120000}));
        } else if (item.value == "cycle:codemode.memoryLimitMb") {
          setSectionNumber("codemode", "memoryLimitMb",
                           cycleInt(nestedInt("codemode", "memoryLimitMb", 256),
                                    {128, 256, 512, 1024}));
        } else if (item.value == "cycle:compaction.reserveTokens") {
          setSectionNumber("compaction", "reserveTokens",
                           cycleInt(nestedInt("compaction", "reserveTokens", 0),
                                    {8192, 16384, 32768, 65536}));
        } else if (item.value == "cycle:compaction.keepRecentTokens") {
          setSectionNumber("compaction", "keepRecentTokens",
                           cycleInt(nestedInt("compaction", "keepRecentTokens", 0),
                                    {1000, 2000, 4000, 8000, 12000}));
        } else if (item.value == "cycle:branchSummary.reserveTokens") {
          setSectionNumber("branchSummary", "reserveTokens",
                           cycleInt(nestedInt("branchSummary", "reserveTokens", 16384),
                                    {8192, 16384, 32768}));
        } else if (item.value == "edit:branchSummary.skipPrompt") {
          setSectionBool("branchSummary", "skipPrompt",
                         !nestedBool("branchSummary", "skipPrompt", false));
        } else if (item.value == "cycle:retry.maxRetries") {
          setSectionNumber("retry", "maxRetries",
                           cycleInt(nestedInt("retry", "maxRetries", 3),
                                    {0, 1, 2, 3, 5}));
        } else if (item.value == "cycle:retry.baseDelayMs") {
          setSectionNumber("retry", "baseDelayMs",
                           cycleInt(nestedInt("retry", "baseDelayMs", 1000),
                                    {500, 1000, 2000, 5000}));
        } else if (item.value == "cycle:retry.maxAgentDelayMs") {
          setSectionNumber("retry", "maxAgentDelayMs",
                           cycleInt(nestedInt("retry", "maxAgentDelayMs", 60000),
                                    {30000, 60000, 120000, 300000}));
        } else if (item.value.rfind("cycle:retry.provider.", 0) == 0) {
          const std::string key = item.value.substr(std::string("cycle:retry.provider.").size());
          const Json* retry = data.find("retry");
          const Json* provider = retry && retry->isObject() ? retry->find("provider") : nullptr;
          const int64_t current = provider && provider->isObject()
                                      ? provider->intOr(key, key == "maxRetries" ? 2 : 30000)
                                      : (key == "maxRetries" ? 2 : 30000);
          std::vector<int64_t> values = key == "maxRetries"
                                            ? std::vector<int64_t>{0, 1, 2, 3}
                                            : (key == "timeoutMs"
                                                   ? std::vector<int64_t>{10000, 30000, 60000, 120000}
                                                   : std::vector<int64_t>{10000, 30000, 60000, 120000});
          Json inner = Json::object();
          inner.set(key, cycleInt(current, values));
          Json outer = Json::object();
          outer.set("provider", std::move(inner));
          patch.set("retry", std::move(outer));
        } else if (item.value == "edit:images.autoResize") {
          setSectionBool("images", "autoResize", !nestedBool("images", "autoResize", true));
        } else if (item.value == "edit:images.blockImages") {
          setSectionBool("images", "blockImages", !nestedBool("images", "blockImages", false));
        } else if (item.value == "cycle:httpIdleTimeoutMs") {
          const int64_t current = data.intOr("httpIdleTimeoutMs", 300000);
          patch.set("httpIdleTimeoutMs", cycleInt(current, {0, 30000, 60000, 300000, 600000}));
        } else if (item.value == "cycle:websocketConnectTimeoutMs") {
          const int64_t current = data.intOr("websocketConnectTimeoutMs", 15000);
          patch.set("websocketConnectTimeoutMs",
                    cycleInt(current, {5000, 15000, 30000, 60000}));
        } else {
          addNoticeLocked("Unsupported setting.", true);
          return;
        }
        addNoticeLocked("Saving setting...", false);
      }
      // Synchronous update so the selector keeps consistent data and Esc/next
      // input cannot race a late `update_settings` response reopening it.
      Json request = Json::object();
      request.set("patch", std::move(patch));
      Json response = requestSync("update_settings", request, 2000);
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      const Json* data = response.isObject() ? response.find("data") : nullptr;
      if (response.isObject() && response.boolOr("success", false) && data && data->isObject()) {
        state.settingsData = *data;
        applyUiSettingsLocked(*data);
        if (state.selector.active && state.selector.kind == "settings") {
          state.selector = buildSettingsSelector(*data);
        }
        // `enableSkillCommands` changes command discovery: refresh help/autocomplete.
        sendSimpleRequest("sync_commands", "get_commands");
        addNoticeLocked("Settings updated.", false);
      } else {
        const std::string error = response.isObject()
                                      ? response.stringOr("error", "Failed to update settings")
                                      : std::string("Timed out updating settings");
        if (state.selector.active && state.selector.kind == "settings") {
          state.selector = buildSettingsSelector(state.settingsData);
        }
        addNoticeLocked(error, true);
      }
      return;
    }
    if (selector.kind == "trust") {
      bool trusted = false;
      Json updates = Json::array();
      bool found = false;
      try {
        const size_t optionIndex = static_cast<size_t>(std::stoul(item.value));
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (optionIndex < state.trustOptions.size()) {
          const Json& option = state.trustOptions[optionIndex];
          trusted = option.boolOr("trusted", false);
          if (const Json* value = option.find("updates"); value && value->isArray()) {
            updates = *value;
          } else {
            updates = Json::array();
          }
          found = true;
        }
        state.selector = Selector{};
        state.notice.clear();
        if (found) addNoticeLocked("Saving trust decision...", false);
        else addNoticeLocked("Invalid trust selection.", true);
      } catch (const std::exception&) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
        addNoticeLocked("Invalid trust selection.", true);
        return;
      }
      if (!found) return;
      Json request = Json::object();
      request.set("id", "sel_set_trust");
      request.set("type", "set_project_trust");
      request.set("trusted", trusted);
      request.set("updates", std::move(updates));
      sendRaw(request);
      return;
    }
    if (selector.kind == "model") {
      const size_t separator = item.value.find('\x1f');
      const std::string provider =
          separator == std::string::npos ? std::string() : item.value.substr(0, separator);
      const std::string modelId = separator == std::string::npos
                                      ? item.value
                                      : item.value.substr(separator + 1);
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
        state.provider = provider;
        state.model = modelId;
        addNoticeLocked("Model: " + provider + "/" + modelId, false);
      }
      Json request = Json::object();
      request.set("id", "sel_set_model");
      request.set("type", "set_model");
      request.set("provider", provider);
      request.set("modelId", modelId);
      sendRaw(request);
      return;
    }
    if (selector.kind == "thinking") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = Selector{};
        state.thinking = item.value;
        addNoticeLocked("Thinking level: " + item.value, false);
      }
      Json request = Json::object();
      request.set("id", "sel_set_thinking");
      request.set("type", "set_thinking_level");
      request.set("level", item.value);
      sendRaw(request);
      return;
    }
    if (selector.kind == "resume") {
      std::string currentFile;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        currentFile = state.sessionFile;
        state.selector = Selector{};
      }
      std::error_code normEc;
      const std::string target = fs::weakly_canonical(fs::path(item.value), normEc).string();
      const std::string current =
          currentFile.empty() ? std::string()
                              : fs::weakly_canonical(fs::path(currentFile), normEc).string();
      if (!current.empty() && target == current) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Already in this session.", false);
        return;
      }
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Switching session...", false);
      }
      Json request = Json::object();
      request.set("id", "sel_switch_session");
      request.set("type", "switch_session");
      request.set("sessionPath", item.value);
      sendRaw(request);
      return;
    }
  };

  auto submitInput = [&]() {
    PendingUi pending;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      pending = state.pendingUi;
    }
    if (pending.active && (pending.method == "input" || pending.method == "editor")) {
      Json response = Json::object();
      response.set("value", input);
      response.set("cancelled", false);
      sendUi(pending.id, response);
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.pendingUi = PendingUi{};
      }
      setInput(modalDraft);
      inputModal = false;
      return;
    }
    const std::string text = trim(input);
    if (text.empty()) return;
    if (text == "/quit" || text == "/exit") {
      screen.Exit();
      return;
    }
    setInput("");
    history.add(text);
    if (text == "/help") {
      std::string lines;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        for (const auto& command : builtinSlashCommands()) {
          if (!lines.empty()) lines += "\n";
          lines += "/" + command.name + (command.description.empty() ? "" : "  " + command.description);
        }
        for (const auto& command : state.commands) {
          if (command.name.empty()) continue;
          if (!lines.empty()) lines += "\n";
          lines += "/" + command.name + (command.description.empty() ? "" : "  " + command.description);
        }
        addNoticeLocked(lines.empty() ? "OK" : lines, false);
      }
      return;
    }
    if (text == "/model") {
      sendSimpleRequest("sel_models", "get_available_models");
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Loading models...", false);
      return;
    }
    if (text == "/thinking") {
      sendSimpleRequest("sel_thinking_levels", "get_available_thinking_levels");
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Loading thinking levels...", false);
      return;
    }
    if (text == "/scoped-models") {
      sendSimpleRequest("sel_scoped_models", "get_available_models");
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Loading models...", false);
      return;
    }
    if (text == "/hotkeys") {
      std::string lines = "Keyboard Shortcuts";
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        for (const auto& [action, definition] : keybindingDefinitions()) {
          const std::vector<std::string> keys = state.keybindings.keys(action);
          if (keys.empty()) continue;
          std::string joined;
          for (const auto& key : keys) {
            if (!joined.empty()) joined += ", ";
            joined += key;
          }
          lines += "\n" + joined + "  " + definition.description;
        }
        for (const auto& [name, keys] : state.shortcuts) {
          if (keys.empty()) continue;
          lines += "\n" + keys + "  " + name + " (extension)";
        }
        addNoticeLocked(lines, false);
      }
      return;
    }
    if (text == "/changelog") {
      const std::string lines = renderAllChangelog(kEmbeddedChangelog);
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked(lines, false);
      return;
    }
    if (text == "/import" || text.rfind("/import ", 0) == 0) {
      std::string path = text.size() > 7 ? trim(text.substr(7)) : std::string();
      if (path.size() >= 2 &&
          ((path.front() == '"' && path.back() == '"') ||
           (path.front() == '\'' && path.back() == '\''))) {
        path = path.substr(1, path.size() - 2);
      }
      if (path.empty()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Usage: /import <session.jsonl>", true);
        return;
      }
      Selector selector;
      selector.active = true;
      selector.kind = "import_confirm";
      selector.title = "Import Session";
      selector.items.push_back({"Import " + path, "import", ""});
      selector.items.push_back({"Cancel", "cancel", ""});
      ensureSelectorVisible(selector);
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      state.pendingImportPath = path;
      state.selector = std::move(selector);
      state.notice.clear();
      return;
    }
    if (text == "/resume" || text == "/sessions") {
      openResumeSelector();
      return;
    }
    if (text == "/session") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Loading session info...", false);
      }
      {
        Json response = requestSync("get_cache_warming_status", Json::object(), 500);
        const Json* data = response.isObject() ? response.find("data") : nullptr;
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.cacheWarmingStatusData = data && data->isObject() ? *data : Json::object();
      }
      sendSimpleRequest("sel_session_stats", "get_session_stats");
      return;
    }
    if (text == "/tree") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Loading session tree...", false);
      }
      sendSimpleRequest("sel_tree", "get_tree");
      return;
    }
    if (text == "/settings") {
      sendPrompt("/settings");
      return;
    }
    if (text == "/mcp") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Loading MCP status...", false);
      }
      sendSimpleRequest("sel_mcp", "get_mcp_status");
      return;
    }
    if (text == "/copy") {
      sendSimpleRequest("sel_copy", "get_last_assistant_text");
      return;
    }
    if (text == "/fork") {
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Loading user messages...", false);
      }
      sendSimpleRequest("sel_fork", "get_fork_messages");
      return;
    }
    if (text == "/clone") {
      Json request = Json::object();
      request.set("id", "sel_clone");
      request.set("type", "clone");
      sendRaw(request);
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Cloning session...", false);
      return;
    }
    if (text == "/login" || text.rfind("/login ", 0) == 0) {
      std::istringstream tokens(text);
      std::string commandToken;
      tokens >> commandToken;
      std::string provider;
      bool apiKey = false;
      bool noBrowser = false;
      bool badUsage = false;
      std::string token;
      while (tokens >> token) {
        if (token == "--api-key") {
          apiKey = true;
        } else if (token == "--no-browser") {
          noBrowser = true;
        } else if (!token.empty() && token[0] == '-') {
          badUsage = true;
        } else if (provider.empty()) {
          provider = token;
        } else {
          badUsage = true;
        }
      }
      if (badUsage || (apiKey && noBrowser)) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Usage: /login [provider] [--api-key] [--no-browser]", true);
        return;
      }
      if (provider.empty()) {
        std::string listError;
        const std::vector<std::string> providers =
            authLoginProviders(configDir.string(), &listError);
        if (!listError.empty() || providers.empty()) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          addNoticeLocked(listError.empty() ? "No login providers available." : listError, true);
          return;
        }
        Selector selector;
        selector.active = true;
        selector.kind = "login";
        selector.title = "Select Provider to Log In";
        for (const auto& id : providers) {
          selector.items.push_back({id, id, ""});
        }
        ensureSelectorVisible(selector);
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = std::move(selector);
        state.notice.clear();
        return;
      }
      startLogin(provider, apiKey, noBrowser);
      return;
    }
    if (text == "/trust") {
      sendSimpleRequest("sel_trust_status", "get_trust_status");
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Loading project trust status...", false);
      return;
    }
    if (text.rfind("/trust ", 0) == 0) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Usage: /trust", true);
      return;
    }
    if (text == "/share" || text.rfind("/share ", 0) == 0) {
      const auto words = splitCommandWords(text);
      bool gist = false;
      std::string outputPath;
      bool badUsage = false;
      for (size_t i = 1; i < words.size(); ++i) {
        const std::string& token = words[i];
        if (token == "--gist") {
          gist = true;
        } else if (token == "--output" || token == "-o") {
          if (i + 1 >= words.size() || words[i + 1].empty()) {
            badUsage = true;
            break;
          }
          outputPath = words[++i];
        } else if (!token.empty() && token[0] == '-') {
          badUsage = true;
        } else {
          badUsage = true;
        }
      }
      if (badUsage) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Usage: /share [--gist] [--output <file>]", true);
        return;
      }
      Json request = Json::object();
      request.set("id", "sel_share_session");
      request.set("type", "share_session");
      request.set("gist", gist);
      if (!outputPath.empty()) request.set("output", outputPath);
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Sharing session...", false);
      }
      sendRaw(request);
      return;
    }
    if (text == "/bug" || text.rfind("/bug ", 0) == 0) {
      const auto words = splitCommandWords(text);
      bool jsonOutput = false;
      std::string outputPath;
      std::string hint;
      bool badUsage = false;
      for (size_t i = 1; i < words.size(); ++i) {
        const std::string& token = words[i];
        if (token == "--json") {
          jsonOutput = true;
        } else if (token == "--output" || token == "-o") {
          if (i + 1 >= words.size() || words[i + 1].empty()) {
            badUsage = true;
            break;
          }
          outputPath = words[++i];
        } else if (!token.empty() && token[0] == '-') {
          badUsage = true;
        } else {
          if (!hint.empty()) hint += " ";
          hint += token;
        }
      }
      if (badUsage) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Usage: /bug [message] [--json] [--output <file>]", true);
        return;
      }
      if (!jsonOutput) {
        // Interactive flow: consent, transcript, optional summary, local zip.
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.bugHint = hint;
          state.bugIncludeTranscript = false;
          state.bugIncludeSummary = false;
        }
        Selector selector;
        selector.active = true;
        selector.kind = "bug_consent";
        selector.title = "Report a bug";
        selector.items = {
            {"Yes, create a bug report", "yes", "Exported locally as a zip archive"},
            {"No, cancel", "no", ""},
        };
        ensureSelectorVisible(selector);
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.selector = std::move(selector);
          state.notice.clear();
          addNoticeLocked(
              "This report includes your pi-cpp version, operating system, the current model and "
              "provider configuration (without API keys), loaded extensions, settings and "
              "provider error diagnostics. It is written to this machine and is not uploaded.",
              false);
        }
        return;
      }
      std::error_code cwdEc;
      const fs::path cwdPath = fs::current_path(cwdEc);
      const std::string cwd = cwdEc ? std::string(".") : cwdPath.string();
      if (outputPath.empty()) {
        const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        outputPath = (cwdPath / ("pi-cpp-bug-report-" + std::to_string(stamp) +
                                 (jsonOutput ? ".json" : ".md")))
                         .string();
      }
      BugReportResult result =
          buildBugReport(hint, cwd, configDir.string(), outputPath, jsonOutput);
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      if (result.ok) {
        addNoticeLocked("Bug report written to: " + result.path, false);
      } else {
        addNoticeLocked(result.error.empty() ? "Failed to create bug report" : result.error,
                        true);
      }
      return;
    }
    if (text == "/logout" || text.rfind("/logout ", 0) == 0) {
      sendPrompt(text);
      return;
    }
    if (text == "/export" || text.rfind("/export ", 0) == 0) {
      sendPrompt(text);
      return;
    }
    sendPrompt(text);
  };

  // Inserts text at the editor cursor.
  auto insertIntoEditor = [&](const std::string& text) {
    if (text.empty()) return;
    const int position = std::max(0, std::min(inputCursor, static_cast<int>(input.size())));
    input.insert(static_cast<size_t>(position), text);
    inputCursor = position + static_cast<int>(text.size());
  };

  // Writes pasted image bytes to a temporary file and returns its path.
  auto writeClipboardImage = [&](const std::string& bytes,
                                 const std::string& extension) -> std::string {
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec);
    if (ec) return std::string();
    const std::string name = "pi-clipboard-" +
                             std::to_string(std::chrono::steady_clock::now()
                                               .time_since_epoch()
                                               .count()) +
                             "." + extension;
    const fs::path path = dir / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return std::string();
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) return std::string();
    return path.string();
  };

  // Terminal image paste: iTerm2 sends inline images as an OSC 1337
  // `File=` payload. The image is stored in a temporary file and its path is
  // inserted into the editor.
  auto handleTerminalImagePaste = [&](const std::string& data) -> bool {
    const std::string prefix = "\x1b]1337;File=";
    if (data.rfind(prefix, 0) != 0) return false;
    std::string body = data.substr(prefix.size());
    while (!body.empty() && (body.back() == '\x07' || body.back() == '\x1b')) body.pop_back();
    const size_t colon = body.find(':');
    if (colon == std::string::npos) return false;
    const std::string args = body.substr(0, colon);
    const std::string payload = body.substr(colon + 1);
    if (payload.empty()) return false;
    std::string bytes;
    if (!pi::ai::imageBase64Decode(payload, &bytes) || bytes.empty()) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Failed to paste terminal image: invalid image data", true);
      return true;
    }
    std::string extension;
    const size_t namePos = args.find("name=");
    if (namePos != std::string::npos) {
      const size_t end = args.find(';', namePos);
      const std::string encodedName =
          args.substr(namePos + 5, end == std::string::npos ? std::string::npos : end - namePos - 5);
      std::string decodedName;
      if (pi::ai::imageBase64Decode(encodedName, &decodedName)) {
        const size_t dot = decodedName.rfind('.');
        if (dot != std::string::npos) extension = decodedName.substr(dot + 1);
      }
    }
    if (extension.empty() || extension.size() > 5) {
      extension = pi::runtime::extensionForImageMimeType(pi::ai::detectImageMimeType(bytes));
      if (extension.empty()) extension = "png";
    }
    const std::string path = writeClipboardImage(bytes, extension);
    if (path.empty()) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Failed to paste terminal image: could not write the temporary file", true);
      return true;
    }
    insertIntoEditor(path);
    return true;
  };

  // Upstream `app.clipboard.pasteImage`: paste files, an image or plain text
  // from the system clipboard. Images go through the shared image pipeline
  // (`images.fit`) so unsupported formats are normalized before they are
  // written to disk.
  auto pasteFromClipboard = [&]() {
    const std::vector<std::string> paths =
        pi::runtime::readClipboardFilePaths().value_or(std::vector<std::string>());
    if (!paths.empty()) {
      std::string text;
      for (const auto& path : paths) {
        if (!text.empty()) text += "\n";
        text += path;
      }
      insertIntoEditor(text);
      return;
    }
    const auto image = pi::runtime::readClipboardImage();
    if (image) {
      std::string mimeType = image->mimeType;
      if (mimeType.empty()) mimeType = pi::ai::detectImageMimeType(image->bytes);
      const pi::ai::ImageSize size = pi::ai::probeImageSize(image->bytes, mimeType);
      if (!size.valid()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Failed to paste image: unsupported image type", true);
        return;
      }
      std::string bytes = image->bytes;
      std::string extension = pi::runtime::extensionForImageMimeType(mimeType);
      if (extension.empty()) {
        std::string error;
        if (!pi::ai::convertImageToPng(image->bytes, mimeType, &bytes, &error)) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          addNoticeLocked("Failed to paste image: " + error, true);
          return;
        }
        extension = "png";
      }
      const std::string path = writeClipboardImage(bytes, extension);
      if (path.empty()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Failed to paste image: could not write the temporary file", true);
        return;
      }
      insertIntoEditor(path);
      return;
    }
    const auto text = pi::runtime::readClipboardText();
    if (text && !text->empty()) {
      insertIntoEditor(*text);
      return;
    }
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    addNoticeLocked("Clipboard is empty", false);
  };

  auto matchesKey = [&](const Event& event, const std::string& action) -> bool {
    const std::string key = keyIdFromEvent(event);
    if (key.empty()) return false;
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    return state.keybindings.matches(key, action);
  };

  // Upstream `app.thinking.toggle`: flips `hideThinkingBlock` and persists it.
  auto toggleThinkingVisibility = [&]() {
    bool hidden = false;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      state.hideThinkingBlock = !state.hideThinkingBlock;
      hidden = state.hideThinkingBlock;
      addNoticeLocked(std::string("Thinking blocks: ") + (hidden ? "hidden" : "visible"), false);
    }
    Json patch = Json::object();
    patch.set("hideThinkingBlock", hidden);
    Json request = Json::object();
    request.set("id", "sync_ui_settings_thinking");
    request.set("type", "update_settings");
    request.set("patch", std::move(patch));
    sendRaw(request);
  };
  auto toggleToolsExpanded = [&]() {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    state.toolsExpanded = !state.toolsExpanded;
  };
  // Upstream `app.editor.external`: settings `externalEditor` > $VISUAL > $EDITOR,
  // falling back to nano/notepad. The prompt is edited in a temp file.
  auto openExternalEditor = [&]() {
    std::string command;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      command = state.externalEditor;
    }
    if (command.empty()) {
      const char* visual = std::getenv("VISUAL");
      const char* editor = std::getenv("EDITOR");
      if (visual && *visual) {
        command = visual;
      } else if (editor && *editor) {
        command = editor;
      }
    }
#ifdef _WIN32
    if (command.empty()) command = "notepad";
#else
    if (command.empty()) command = "nano";
#endif
    std::vector<std::string> argv;
    {
      std::istringstream tokens(command);
      std::string token;
      while (tokens >> token) argv.push_back(token);
    }
    if (argv.empty()) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Failed to launch external editor: " + command, true);
      return;
    }
    std::error_code ec;
    const fs::path tempDir = fs::temp_directory_path(ec);
    const fs::path file =
        (ec ? fs::path(".") : tempDir) /
        ("pi-editor-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".md");
    {
      std::ofstream stream(file, std::ios::binary | std::ios::trunc);
      if (!stream) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked("Failed to write editor buffer: " + file.string(), true);
        return;
      }
      stream << input;
    }
    bool launched = false;
    int status = -1;
    std::string failure;
    screen.WithRestoredIO([&]() {
      std::cout << "Launching external editor: " << command << "\n"
                << "Pi will resume when the editor exits." << std::endl;
      reproc::process process;
      reproc::options options;
      options.redirect.in.type = reproc::redirect::parent;
      options.redirect.out.type = reproc::redirect::parent;
      options.redirect.err.type = reproc::redirect::parent;
      std::vector<std::string> args = argv;
      args.push_back(file.string());
      std::error_code startEc = process.start(reproc::arguments(args), options);
      if (startEc) {
        failure = startEc.message();
        return;
      }
      launched = true;
      auto [code, waitEc] = process.wait(reproc::infinite);
      if (waitEc) {
        failure = waitEc.message();
        return;
      }
      status = code;
    })();
    std::string content = input;
    if (launched && status == 0) {
      std::ifstream stream(file, std::ios::binary);
      std::ostringstream buffer;
      if (stream) {
        buffer << stream.rdbuf();
        content = buffer.str();
        if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
            static_cast<unsigned char>(content[1]) == 0xBB &&
            static_cast<unsigned char>(content[2]) == 0xBF) {
          content = content.substr(3);
        }
        if (!content.empty() && content.back() == '\n') content.pop_back();
      }
    }
    std::error_code removeEc;
    fs::remove(file, removeEc);
    if (!launched) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Failed to launch external editor: " + command +
                          (failure.empty() ? "" : " (" + failure + ")"),
                      true);
    } else if (status != 0) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("External editor exited with code " + std::to_string(status) +
                          "; prompt unchanged",
                      true);
    } else if (content == input) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Prompt unchanged.", false);
    } else {
      setInput(content);
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      addNoticeLocked("Prompt updated from external editor.", false);
    }
    wake();
  };
  auto sendSyntheticRequest = [&](const std::string& id, const std::string& type) {
    Json request = Json::object();
    request.set("id", id);
    request.set("type", type);
    sendRaw(request);
  };

  std::function<bool(const Event&)> onEvent = nullptr;
  onEvent = [&](const Event& event) -> bool {
    if (event.is_mouse()) {
      Event mouseEvent = event;
      const Mouse mouse = mouseEvent.mouse();
      if (mouse.button == Mouse::WheelUp || mouse.button == Mouse::WheelDown) {
        const int delta = mouse.button == Mouse::WheelUp ? 3 : -3;
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (state.selector.active) {
          const int maxIndex = state.selector.items.empty()
                                   ? 0
                                   : static_cast<int>(state.selector.items.size()) - 1;
          state.selector.selected =
              std::max(0, std::min(maxIndex, state.selector.selected + (delta > 0 ? -1 : 1)));
          ensureSelectorVisible(state.selector);
        } else if (!state.pendingUi.active && !state.login.active) {
          transcriptScroll = std::max(0, transcriptScroll + delta);
        }
        return true;
      }
    }
    if (event == Event::PageUp) {
      bool modal = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        modal = state.selector.active || state.pendingUi.active || state.login.active;
      }
      if (!modal) {
        transcriptScroll += 8;
        return true;
      }
    }
    if (event == Event::PageDown) {
      bool modal = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        modal = state.selector.active || state.pendingUi.active || state.login.active;
      }
      if (!modal) {
        transcriptScroll = std::max(0, transcriptScroll - 8);
        return true;
      }
    }
    bool customActive = false;
    int64_t customId = 0;
    bool terminalEnabled = false;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      customActive = state.customActive;
      customId = state.customId;
      terminalEnabled = state.terminalInputEnabled;
    }
    if (customActive) {
      if (event == Event::Escape) {
        Json request = Json::object();
        request.set("id", "custom_cancel");
        request.set("type", "custom_ui_cancel");
        request.set("customId", customId);
        sendRaw(request);
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.customActive = false;
        state.customLines.clear();
        return true;
      }
      const std::string data = keyDataFromEvent(event);
      if (!data.empty()) {
        Json request = Json::object();
        request.set("id", "custom_input");
        request.set("type", "custom_ui_input");
        request.set("customId", customId);
        request.set("data", data);
        sendRaw(request);
      }
      return true;
    }
    if (terminalEnabled) {
      const std::string data = keyDataFromEvent(event);
      if (!data.empty()) {
        Json request = Json::object();
        request.set("data", data);
        Json response = requestSync("terminal_input", request, 150);
        if (response.isObject()) {
          const Json* respData = response.find("data");
          if (respData && respData->isObject()) {
            const Json* verdict = respData->find("data");
            if (verdict && verdict->isObject() && verdict->boolOr("consume", false)) return true;
            if (verdict && verdict->isObject()) {
              const std::string transformed = verdict->stringOr("data");
              if (!transformed.empty() && transformed != data) {
                if (transformed == "\r") { submitInput(); return true; }
                if (transformed == "\x7f") {
                  if (!input.empty()) { input.pop_back(); inputCursor = static_cast<int>(input.size()); }
                  return true;
                }
                if (transformed[0] >= 32 && transformed[0] < 127) {
                  input += transformed;
                  inputCursor = static_cast<int>(input.size());
                  return true;
                }
              }
            }
          }
        }
      }
    }
    // Handle pending extension UI modal first.
    PendingUi pendingCopy;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      pendingCopy = state.pendingUi;
    }
    if (pendingCopy.active) {
      if (pendingCopy.method == "confirm") {
        if (event == Event::Character('y') || event == Event::Character('Y')) {
          Json response = Json::object();
          response.set("confirmed", true);
          response.set("cancelled", false);
          sendUi(pendingCopy.id, response);
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.pendingUi = PendingUi{};
          return true;
        }
        if (event == Event::Character('n') || event == Event::Character('N')) {
          Json response = Json::object();
          response.set("confirmed", false);
          response.set("cancelled", false);
          sendUi(pendingCopy.id, response);
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.pendingUi = PendingUi{};
          return true;
        }
        if (matchesKey(event, "tui.select.cancel")) {
          Json response = Json::object();
          response.set("confirmed", false);
          response.set("cancelled", true);
          sendUi(pendingCopy.id, response);
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.pendingUi = PendingUi{};
          return true;
        }
        return true;
      }
      if (pendingCopy.method == "select") {
        if (keyIdFromEvent(event) == "backspace") {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.pendingUi.active && !state.pendingUi.search.empty()) {
            state.pendingUi.search.pop_back();
            rebuildPendingSelectOptions(state.pendingUi);
          }
          return true;
        }
        const std::string typed = keyDataFromEvent(event);
        if (typed.size() == 1 && typed[0] >= 32 && typed[0] < 127) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.pendingUi.active) {
            state.pendingUi.search += typed;
            rebuildPendingSelectOptions(state.pendingUi);
          }
          return true;
        }
        if (matchesKey(event, "tui.select.cancel") && !pendingCopy.search.empty()) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.pendingUi.active) {
            state.pendingUi.search.clear();
            rebuildPendingSelectOptions(state.pendingUi);
          }
          return true;
        }
        if (matchesKey(event, "tui.select.up")) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.pendingUi.active && state.pendingUi.selected > 0) {
            --state.pendingUi.selected;
            ensurePendingVisible(state.pendingUi);
          }
          return true;
        }
        if (matchesKey(event, "tui.select.down")) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.pendingUi.active &&
              state.pendingUi.selected + 1 < static_cast<int>(state.pendingUi.options.size())) {
            ++state.pendingUi.selected;
            ensurePendingVisible(state.pendingUi);
          }
          return true;
        }
        if (matchesKey(event, "tui.select.confirm")) {
          int selected = pendingCopy.selected;
          std::string value = selected >= 0 &&
                                      selected < static_cast<int>(pendingCopy.options.size())
                                  ? pendingCopy.options[static_cast<size_t>(selected)]
                                  : std::string();
          Json response = Json::object();
          response.set("value", value);
          response.set("cancelled", false);
          sendUi(pendingCopy.id, response);
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.pendingUi = PendingUi{};
          return true;
        }
        if (matchesKey(event, "tui.select.cancel")) {
          Json response = Json::object();
          response.set("value", nullptr);
          response.set("cancelled", true);
          sendUi(pendingCopy.id, response);
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.pendingUi = PendingUi{};
          return true;
        }
        return true;
      }
      if (pendingCopy.method == "input" || pendingCopy.method == "editor") {
        if (matchesKey(event, "tui.select.cancel")) {
          Json response = Json::object();
          response.set("value", nullptr);
          response.set("cancelled", true);
          sendUi(pendingCopy.id, response);
          {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            state.pendingUi = PendingUi{};
          }
          setInput(modalDraft);
          inputModal = false;
          return true;
        }
        if (matchesKey(event, "tui.input.submit")) {
          submitInput();
          return true;
        }
        if (matchesKey(event, "tui.input.newLine")) {
          insertNewline();
          return true;
        }
        // Let the Input component edit the modal text.
        return false;
      }
    }

    // Inline label editing inside the session tree selector.
    {
      bool labelEditActive = false;
      std::string labelEntryId;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        labelEditActive = state.labelEditActive;
        labelEntryId = state.labelEditEntryId;
      }
      if (labelEditActive) {
        if (event == Event::Escape) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.labelEditActive = false;
          state.labelEditEntryId.clear();
          setInput("");
          return true;
        }
        if (isEnterEvent(event)) {
          {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            state.labelEditActive = false;
            state.labelEditEntryId.clear();
            state.treeReturnSelection = labelEntryId;
          }
          Json request = Json::object();
          request.set("id", "sel_set_label");
          request.set("type", "set_label");
          request.set("entryId", labelEntryId);
          request.set("label", input);
          sendRaw(request);
          setInput("");
          return true;
        }
        return false;
      }
    }

    // Local selector overlay.
    Selector selectorCopy;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      selectorCopy = state.selector;
    }
    if (selectorCopy.active) {
      if (matchesKey(event, "tui.select.cancel")) {
        bool reopenTree = false;
        bool saveScoped = false;
        bool clearTreeSearch = false;
        bool clearSettingsSearch = false;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.selector.kind == "settings" &&
              (!state.settingsSearch.empty() || state.settingsSearchEditing)) {
            state.settingsSearch.clear();
            state.settingsSearchEditing = false;
            state.settingsSelectedIndex = 0;
            Selector rebuilt = buildSettingsSelector(state.settingsData);
            if (!rebuilt.items.empty()) {
              rebuilt.selected = 0;
              ensureSelectorVisible(rebuilt);
              state.selector = std::move(rebuilt);
              state.notice.clear();
            }
            clearSettingsSearch = true;
          }
          if (clearSettingsSearch) {
            // handled below without closing the selector
          } else
          if (state.selector.kind == "tree" &&
              (!state.treeSearch.empty() || state.treeSearchEditing)) {
            state.treeSearch.clear();
            state.treeSearchEditing = false;
            Selector rebuilt = buildTreeSelectorLocked();
            if (!rebuilt.items.empty()) {
              rebuilt.selected = 0;
              ensureSelectorVisible(rebuilt);
              state.selector = std::move(rebuilt);
              state.notice.clear();
            } else {
              state.selector = Selector{};
            }
            clearTreeSearch = true;
          }
          if (clearTreeSearch || clearSettingsSearch) {
            // handled below without closing the selector
          } else {
          if (state.selector.kind == "branch_summary_choice") {
            reopenTree = true;
            state.treeReturnSelection = state.pendingTreeEntryId;
          }
          if (state.selector.kind == "scoped_models") {
            saveScoped = true;
          }
          state.selector = Selector{};
          }
        }
        if (reopenTree) sendSimpleRequest("sel_tree", "get_tree");
        if (saveScoped) persistScopedModels("Scoped models updated.");
        return true;
      }
      if (matchesKey(event, "tui.select.up")) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (state.selector.active && state.selector.selected > 0) {
          --state.selector.selected;
          ensureSelectorVisible(state.selector);
        }
        return true;
      }
      if (matchesKey(event, "tui.select.down")) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (state.selector.active &&
            state.selector.selected + 1 < static_cast<int>(state.selector.items.size())) {
          ++state.selector.selected;
          ensureSelectorVisible(state.selector);
        }
        return true;
      }
      if (matchesKey(event, "tui.select.pageUp")) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (state.selector.active) {
          state.selector.selected = std::max(0, state.selector.selected - kSelectorPageSize);
          ensureSelectorVisible(state.selector);
        }
        return true;
      }
      if (matchesKey(event, "tui.select.pageDown")) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        if (state.selector.active && !state.selector.items.empty()) {
          state.selector.selected = std::min(
              static_cast<int>(state.selector.items.size()) - 1,
              state.selector.selected + kSelectorPageSize);
          ensureSelectorVisible(state.selector);
        }
        return true;
      }
      if (matchesKey(event, "tui.select.confirm")) {
        Selector current;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          current = state.selector;
        }
        activateSelector(current);
        return true;
      }
      if (selectorCopy.kind == "settings") {
        bool editing = false;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          editing = state.settingsSearchEditing;
        }
        if (!editing && event == Event::Character('/')) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.settingsSearchEditing = true;
          return true;
        }
        if (editing) {
          if (keyIdFromEvent(event) == "backspace") {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            if (!state.settingsSearch.empty()) {
              state.settingsSearch.pop_back();
              state.settingsSelectedIndex = 0;
              state.selector = buildSettingsSelector(state.settingsData);
              state.selector.selected = 0;
              ensureSelectorVisible(state.selector);
            }
            return true;
          }
          const std::string typed = keyDataFromEvent(event);
          if (typed.size() == 1 && typed[0] >= 32 && typed[0] < 127) {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            state.settingsSearch += typed;
            state.settingsSelectedIndex = 0;
            state.selector = buildSettingsSelector(state.settingsData);
            state.selector.selected = 0;
            ensureSelectorVisible(state.selector);
            return true;
          }
        }
      }
      if (selectorCopy.kind == "scoped_models") {
        // Upstream `app.models.*` actions of the /scoped-models selector.
        const auto selectedScopedKey = [&]() {
          std::string key;
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (state.selector.selected >= 0 &&
              state.selector.selected < static_cast<int>(state.selector.items.size())) {
            key = state.selector.items[static_cast<size_t>(state.selector.selected)].value;
          }
          return key;
        };
        if (matchesKey(event, "app.models.enableAll")) {
          scopedModelsEnableAll(scopedModelsVisibleKeys());
          return true;
        }
        if (matchesKey(event, "app.models.clearAll")) {
          scopedModelsClearAll(scopedModelsVisibleKeys());
          return true;
        }
        if (matchesKey(event, "app.models.toggleProvider")) {
          scopedModelsToggleProvider(scopedModelProvider(selectedScopedKey()));
          return true;
        }
        if (matchesKey(event, "app.models.reorderUp") || matchesKey(event, "app.models.reorderDown")) {
          const int delta = matchesKey(event, "app.models.reorderUp") ? -1 : 1;
          scopedModelsReorder(selectedScopedKey(), delta);
          return true;
        }
        if (matchesKey(event, "app.models.save")) {
          persistScopedModels("Model selection saved to settings");
          return true;
        }
        // Search input: printable characters filter the model list.
        if (keyIdFromEvent(event) == "backspace") {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (!state.scopedModelsSearch.empty()) {
            state.scopedModelsSearch.pop_back();
            rebuildScopedModelsLocked();
            state.selector.selected = 0;
            ensureSelectorVisible(state.selector);
          }
          return true;
        }
        const std::string typed = keyDataFromEvent(event);
        if (typed.size() == 1 && typed[0] >= 32 && typed[0] < 127) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.scopedModelsSearch += typed;
          rebuildScopedModelsLocked();
          state.selector.selected = 0;
          ensureSelectorVisible(state.selector);
          return true;
        }
        if (event == Event::CtrlC) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (!state.scopedModelsSearch.empty()) {
            state.scopedModelsSearch.clear();
            rebuildScopedModelsLocked();
            state.selector.selected = 0;
            ensureSelectorVisible(state.selector);
            return true;
          }
        }
      }
      if (selectorCopy.kind == "tree" && !selectorCopy.readOnly) {
        // `/` begins a search over session tree entries; during search all
        // printable keys (including `r`) filter instead of triggering label edit.
        {
          bool editing = false;
          {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            editing = state.treeSearchEditing;
          }
          if (!editing && event == Event::Character('/')) {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            state.treeSearchEditing = true;
            return true;
          }
          if (editing) {
            if (keyIdFromEvent(event) == "backspace") {
              std::lock_guard<std::recursive_mutex> lock(stateMutex);
              if (!state.treeSearch.empty()) {
                state.treeSearch.pop_back();
                Selector rebuilt = buildTreeSelectorLocked();
                if (!rebuilt.items.empty()) {
                  rebuilt.selected = 0;
                  ensureSelectorVisible(rebuilt);
                  state.selector = std::move(rebuilt);
                  state.notice.clear();
                } else {
                  state.selector = Selector{};
                }
              }
              return true;
            }
            const std::string typed = keyDataFromEvent(event);
            if (typed.size() == 1 && typed[0] >= 32 && typed[0] < 127) {
              std::lock_guard<std::recursive_mutex> lock(stateMutex);
              state.treeSearch += typed;
              Selector rebuilt = buildTreeSelectorLocked();
              if (!rebuilt.items.empty()) {
                rebuilt.selected = 0;
                ensureSelectorVisible(rebuilt);
                state.selector = std::move(rebuilt);
                state.notice.clear();
              } else {
                state.selector = Selector{};
              }
              return true;
            }
          }
        }
        if (event == Event::ArrowLeft || event == Event::ArrowRight) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (!state.treeSearchEditing && state.selector.selected >= 0 &&
              state.selector.selected < static_cast<int>(state.selector.items.size())) {
            const std::string entryId =
                state.selector.items[static_cast<size_t>(state.selector.selected)].value;
            if (!entryId.empty()) {
              if (event == Event::ArrowLeft) state.treeFolded.insert(entryId);
              else state.treeFolded.erase(entryId);
              Selector rebuilt = buildTreeSelectorLocked();
              if (!rebuilt.items.empty()) {
                for (size_t i = 0; i < rebuilt.items.size(); ++i) {
                  if (rebuilt.items[i].value == entryId) {
                    rebuilt.selected = static_cast<int>(i);
                    break;
                  }
                }
                ensureSelectorVisible(rebuilt);
                state.selector = std::move(rebuilt);
                state.notice.clear();
              }
            }
          }
          return true;
        }
        std::string requestedMode;
        bool isFilterKey = false;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          const std::string& current = state.treeFilterMode;
          if (matchesKey(event, "app.tree.filter.default")) {
            requestedMode = "default";
            isFilterKey = true;
          } else if (matchesKey(event, "app.tree.filter.noTools")) {
            requestedMode = current == "no-tools" ? "default" : "no-tools";
            isFilterKey = true;
          } else if (matchesKey(event, "app.tree.filter.userOnly")) {
            requestedMode = current == "user-only" ? "default" : "user-only";
            isFilterKey = true;
          } else if (matchesKey(event, "app.tree.filter.labeledOnly")) {
            requestedMode = current == "labeled-only" ? "default" : "labeled-only";
            isFilterKey = true;
          } else if (matchesKey(event, "app.tree.filter.all")) {
            requestedMode = current == "all" ? "default" : "all";
            isFilterKey = true;
          } else if (matchesKey(event, "app.tree.filter.cycleForward") ||
                     matchesKey(event, "app.tree.filter.cycleBackward")) {
            static const std::vector<std::string> modes = {
                "default", "no-tools", "user-only", "labeled-only", "all"};
            size_t index = 0;
            for (size_t i = 0; i < modes.size(); ++i) {
              if (modes[i] == current) {
                index = i;
                break;
              }
            }
            if (matchesKey(event, "app.tree.filter.cycleForward")) {
              requestedMode = modes[(index + 1) % modes.size()];
            } else {
              requestedMode = modes[(index + modes.size() - 1) % modes.size()];
            }
            isFilterKey = true;
          }
        }
        if (isFilterKey) {
          std::string selectedId;
          {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            const Selector& current = state.selector;
            if (current.selected >= 0 &&
                current.selected < static_cast<int>(current.items.size())) {
              selectedId = current.items[static_cast<size_t>(current.selected)].value;
            }
            state.treeFilterMode = requestedMode;
            Selector rebuilt = buildTreeSelectorLocked();
            if (!selectedId.empty()) {
              for (size_t i = 0; i < rebuilt.items.size(); ++i) {
                if (rebuilt.items[i].value == selectedId) {
                  rebuilt.selected = static_cast<int>(i);
                  break;
                }
              }
            }
            if (rebuilt.items.empty()) {
              state.selector = Selector{};
              addNoticeLocked("No entries found", false);
            } else {
              if (rebuilt.selected >= static_cast<int>(rebuilt.items.size())) {
                rebuilt.selected = 0;
              }
              ensureSelectorVisible(rebuilt);
              state.selector = std::move(rebuilt);
              state.notice.clear();
            }
          }
          return true;
        }
      }
      if (selectorCopy.kind == "tree" && !selectorCopy.readOnly &&
          event == Event::Character('r')) {
        const int selected = selectorCopy.selected;
        if (selected >= 0 && selected < static_cast<int>(selectorCopy.items.size())) {
          const std::string entryId = selectorCopy.items[static_cast<size_t>(selected)].value;
          if (!entryId.empty()) {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            state.labelEditActive = true;
            state.labelEditEntryId = entryId;
            auto it = state.treeLabels.find(entryId);
            setInput(it == state.treeLabels.end() ? std::string() : it->second);
          }
        }
        return true;
      }
      if (event == Event::CtrlC) return false;
      return true;
    }

    bool customEditor = false;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      customEditor = state.customEditorEnabled;
    }
    if (customEditor) {
      const std::string data = keyDataFromEvent(event);
      if (!data.empty()) {
        Json request = Json::object();
        request.set("data", data);
        requestSync("editor_input", request, 150);
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.editorDirty = true;
      }
      return true;
    }

    std::shared_ptr<LoginPrompt> loginPrompt;
    bool loginActive = false;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      loginActive = state.login.active;
      loginPrompt = state.login.prompt;
    }
    if (loginPrompt && loginPrompt->active) {
      if (loginPrompt->select) {
        if (event == Event::ArrowUp) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (loginPrompt->active && loginPrompt->selected > 0) --loginPrompt->selected;
          return true;
        }
        if (event == Event::ArrowDown) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          if (loginPrompt->active &&
              loginPrompt->selected + 1 < static_cast<int>(loginPrompt->options.size())) {
            ++loginPrompt->selected;
          }
          return true;
        }
        if (isEnterEvent(event) || event == Event::Return) {
          std::string value;
          {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            const int index = std::max(
                0, std::min(loginPrompt->selected,
                            static_cast<int>(loginPrompt->options.size()) - 1));
            if (!loginPrompt->options.empty()) {
              value = loginPrompt->options[static_cast<size_t>(index)].id;
            }
            loginPrompt->value = value;
            loginPrompt->done = true;
            loginPrompt->cancelled = false;
            loginPrompt->active = false;
          }
          loginCv.notify_all();
          return true;
        }
        if (event == Event::Escape || event == Event::CtrlC) {
          {
            std::lock_guard<std::recursive_mutex> lock(stateMutex);
            loginPrompt->cancelled = true;
            loginPrompt->done = true;
            loginPrompt->active = false;
            state.login.cancelRequested = true;
          }
          loginCv.notify_all();
          return true;
        }
        return true;
      }
      if (event == Event::Escape || event == Event::CtrlC) {
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          loginPrompt->value.clear();
          loginPrompt->cancelled = true;
          loginPrompt->done = true;
          loginPrompt->active = false;
          state.login.cancelRequested = true;
        }
        setInput("");
        loginCv.notify_all();
        return true;
      }
      if (isEnterEvent(event)) {
        const std::string value = loginPrompt->secret ? trim(input) : input;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          loginPrompt->value = value;
          loginPrompt->done = true;
          loginPrompt->cancelled = false;
          loginPrompt->active = false;
        }
        setInput("");
        loginCv.notify_all();
        return true;
      }
      return false;
    }
    if (loginActive) {
      if (event == Event::Escape || event == Event::CtrlC) {
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.login.cancelRequested = true;
          if (state.login.prompt) {
            state.login.prompt->done = true;
            state.login.prompt->cancelled = true;
            state.login.prompt->active = false;
          }
          addNoticeLocked("Cancelling login...", false);
        }
        loginCv.notify_all();
        return true;
      }
      return true;
    }

    bool summaryCustomActive = false;
    {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      summaryCustomActive = state.summaryCustomActive;
    }
    if (summaryCustomActive) {
      if (event == Event::Escape || event == Event::CtrlC) {
        std::string entryId;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.summaryCustomActive = false;
          entryId = state.summaryCustomEntryId;
          state.summaryCustomEntryId.clear();
        }
        setInput("");
        openBranchSummaryChoice(entryId);
        return true;
      }
      if (isEnterEvent(event)) {
        const std::string instructions = input;
        std::string entryId;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.summaryCustomActive = false;
          entryId = state.summaryCustomEntryId;
          state.summaryCustomEntryId.clear();
          addNoticeLocked("Summarizing branch...", false);
        }
        setInput("");
        sendSwitchLeaf(entryId, true, instructions);
        return true;
      }
      return false;
    }

    {
      const std::string shortcutKey =
          extensionShortcutKey(keyDataFromEvent(event));
      bool matched = false;
      if (!shortcutKey.empty()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        matched = state.shortcuts.find(shortcutKey) != state.shortcuts.end();
      }
      if (matched) {
        Json request = Json::object();
        request.set("id", "shortcut_invoke_" + std::to_string(++shortcutRequestSeq));
        request.set("type", "invoke_shortcut");
        request.set("shortcut", shortcutKey);
        sendRaw(request);
        return true;
      }
    }

    if (event == Event::CtrlR) {
      Selector selector;
      selector.active = true;
      selector.kind = "history";
      const std::string prefix = input;
      selector.title = prefix.empty()
                           ? "Prompt History (Enter select, Esc cancel)"
                           : ("Prompt History [" + oneLinePreview(prefix, 32) + "] (Enter select, Esc cancel)");
      const auto& entries = history.entries();
      for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (it->text.empty()) continue;
        if (!prefix.empty() && it->text.rfind(prefix, 0) != 0) continue;
        selector.items.push_back({oneLinePreview(it->text, 100), it->text, ""});
      }
      if (selector.items.empty()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        addNoticeLocked(prefix.empty() ? "Prompt history is empty."
                                       : "No prompt history matches prefix.", false);
      } else {
        ensureSelectorVisible(selector);
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.selector = std::move(selector);
        state.notice.clear();
      }
      return true;
    }

    if (matchesKey(event, "tui.input.submit")) {
      submitInput();
      return true;
    }
    if (matchesKey(event, "tui.input.newLine")) {
      insertNewline();
      return true;
    }
    if (matchesKey(event, "app.thinking.cycle")) {
      sendSyntheticRequest("ui_cycle_thinking", "cycle_thinking_level");
      return true;
    }
    if (matchesKey(event, "app.model.cycleForward")) {
      sendSyntheticRequest("ui_cycle_model", "cycle_model");
      return true;
    }
    if (matchesKey(event, "app.model.cycleBackward")) {
      Json request = Json::object();
      request.set("id", "ui_cycle_model_backward");
      request.set("type", "cycle_model");
      request.set("direction", "backward");
      sendRaw(request);
      return true;
    }
    if (matchesKey(event, "app.model.select")) {
      sendSimpleRequest("sel_models", "get_available_models");
      return true;
    }
    if (matchesKey(event, "app.thinking.toggle")) {
      toggleThinkingVisibility();
      return true;
    }
    if (matchesKey(event, "app.editor.external")) {
      openExternalEditor();
      return true;
    }
    if (matchesKey(event, "app.tools.expand")) {
      toggleToolsExpanded();
      return true;
    }
    if (matchesKey(event, "app.message.copy")) {
      sendSimpleRequest("sel_copy", "get_last_assistant_text");
      return true;
    }
    if (matchesKey(event, "app.session.new")) {
      sendSyntheticRequest("ui_new_session", "new_session");
      return true;
    }
    if (matchesKey(event, "app.session.tree")) {
      sendSimpleRequest("sel_tree", "get_tree");
      return true;
    }
    if (matchesKey(event, "app.session.fork")) {
      sendSimpleRequest("sel_fork", "get_fork_messages");
      return true;
    }
    if (matchesKey(event, "app.message.followUp")) {
      bool streaming = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        streaming = state.streaming || state.compacting;
      }
      if (streaming && !input.empty()) {
        Json request = Json::object();
        request.set("id", "ui_follow_up");
        request.set("type", "prompt");
        request.set("message", input);
        request.set("streamingBehavior", "followUp");
        sendRaw(request);
        setInput("");
        inputCursor = 0;
      } else if (!streaming && !input.empty()) {
        submitInput();
      }
      return true;
    }
    if (matchesKey(event, "app.interrupt")) {
      bool streaming = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        streaming = state.streaming || state.compacting;
      }
      if (streaming) {
        state.lastEscapeTime = {};
        Json abort = Json::object();
        abort.set("id", "ui_abort");
        abort.set("type", "abort");
        sendRaw(abort);
      } else if (!input.empty()) {
        state.lastEscapeTime = {};
        setInput("");
      } else {
        std::string action;
        {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          action = state.doubleEscapeAction;
        }
        if (action == "tree" || action == "fork") {
          const auto now = std::chrono::steady_clock::now();
          const bool doubleEscape =
              state.lastEscapeTime.time_since_epoch().count() != 0 &&
              now - state.lastEscapeTime < std::chrono::milliseconds(500);
          if (doubleEscape) {
            state.lastEscapeTime = {};
            {
              std::lock_guard<std::recursive_mutex> lock(stateMutex);
              if (action == "tree") addNoticeLocked("Loading session tree...", false);
              else state.notice.clear();
            }
            if (action == "tree") {
              sendSimpleRequest("sel_tree", "get_tree");
            } else {
              sendSimpleRequest("sel_fork", "get_fork_messages");
            }
          } else {
            state.lastEscapeTime = now;
          }
        } else {
          state.lastEscapeTime = {};
        }
      }
      return true;
    }
    if (matchesKey(event, "app.clear")) {
      bool streaming = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        streaming = state.streaming || state.compacting;
      }
      if (streaming) {
        Json abort = Json::object();
        abort.set("id", "ui_abort");
        abort.set("type", "abort");
        sendRaw(abort);
      } else if (!input.empty()) {
        setInput("");
      } else {
        screen.Exit();
      }
      return true;
    }
    if (matchesKey(event, "app.exit")) {
      bool busy = false;
      {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        busy = state.streaming || state.compacting;
      }
      if (!busy && input.empty()) screen.Exit();
      return true;
    }
    if (matchesKey(event, "app.clipboard.pasteImage")) {
      pasteFromClipboard();
      return true;
    }
    {
      // Terminal inline image paste (iTerm2 OSC 1337).
      const std::string eventData = event.input();
      if (!eventData.empty() && eventData.rfind("\x1b]1337;", 0) == 0) {
        handleTerminalImagePaste(eventData);
        return true;
      }
    }
    if (matchesKey(event, "app.editor.external") || matchesKey(event, "app.suspend")) {
      return true;
    }
    if (event == Event::ArrowUp) {
      if (input.find('\n') == std::string::npos) {
        navigateHistory(true);
        return true;
      }
      return false;
    }
    if (event == Event::ArrowDown) {
      if (input.find('\n') == std::string::npos) {
        navigateHistory(false);
        return true;
      }
      return false;
    }
    if (matchesKey(event, "tui.input.tab")) {
      std::string current = trim(input);
      if (current.size() > 1 && current[0] == '/' &&
          current.find(' ') == std::string::npos) {
        const std::string prefix = current.substr(1);
        std::vector<SlashEntry> candidates;
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        for (const auto& builtin : builtinSlashCommands()) {
          if (builtin.name.rfind(prefix, 0) == 0) candidates.push_back(builtin);
        }
        for (const auto& command : state.commands) {
          if (command.name.rfind(prefix, 0) == 0) candidates.push_back(command);
        }
        if (!candidates.empty()) {
          setInput("/" + candidates.front().name);
          return true;
        }
      }
      return false;
    }
    return false;
  };

  InputOption inputOption;
  inputOption.multiline = true;
  inputOption.cursor_position = &inputCursor;
  inputOption.placeholder =
      "Message or /command (Enter send, Ctrl+J newline, Esc/Ctrl-C abort/exit)";
  inputOption.on_enter = []() {};
  Component inputComponent = Input(&input, inputOption);
  Component rootComponent = CatchEvent(inputComponent, onEvent);

  struct ThumbnailCacheEntry {
    bool attempted = false;
    bool ok = false;
    pi::ai::RasterImage image;
  };
  std::map<std::string, ThumbnailCacheEntry> thumbnailCache;

  auto renderer = Renderer(rootComponent, [&]() {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    Screen::ClearRawEscapeSlots();
    int nextRawImageSlot = 0;
    if (state.login.prompt && state.login.prompt->fresh) {
      state.login.prompt->fresh = false;
      setInput("");
    }
    if (!state.editorTextToApply.empty()) {
      setInput(state.editorTextToApply);
      state.editorTextToApply.clear();
    }
    // Apply editor text requests from extension UI outside modal flow.
    if (state.pendingUi.method == "__set_editor_text") {
      setInput(state.pendingUi.savedDraft);
      state.pendingUi = PendingUi{};
    } else if (state.pendingUi.method == "__append_editor_text") {
      input += state.pendingUi.savedDraft;
      inputCursor = static_cast<int>(input.size());
      state.pendingUi = PendingUi{};
    } else if (state.pendingUi.method == "__editor_change") {
      setInput(state.pendingUi.savedDraft);
      state.pendingUi = PendingUi{};
    } else if (state.pendingUi.method == "__editor_escape") {
      setInput("");
      state.pendingUi = PendingUi{};
    } else if (state.pendingUi.method == "__editor_submit") {
      const std::string text = state.pendingUi.savedDraft;
      setInput("");
      state.pendingUi = PendingUi{};
      if (!text.empty()) sendPrompt(text);
    }
    if (state.pendingUi.active && state.pendingUi.method == "editor" && !inputModal) {
      modalDraft = input;
      setInput(state.pendingUi.savedDraft);
      inputModal = true;
    }
    auto transformText = [&](const std::string& text, const std::string& messageType) -> std::string {
      if (text.empty()) return text;
      const std::string key = messageType + "|" + std::to_string(std::hash<std::string>{}(text)) +
                              "|" + std::to_string(text.size());
      auto cached = state.markdownCache.find(key);
      if (cached != state.markdownCache.end()) return cached->second;
      Json request = Json::object();
      request.set("text", text);
      Json context = Json::object();
      context.set("messageType", messageType);
      context.set("isStreaming", false);
      context.set("availableWidth", 80);
      request.set("context", std::move(context));
      std::string result = text;
      Json response = requestSync("transform_markdown", request, 200);
      if (response.isObject() && response.boolOr("success", false)) {
        if (const Json* data = response.find("data"); data && data->isObject()) {
          result = data->stringOr("text", text);
        }
      }
      if (state.markdownCache.size() > 500) state.markdownCache.clear();
      state.markdownCache[key] = result;
      return result;
    };
    auto hasExtRenderer = [&](const std::string& type, const Json& params,
                              const std::string& cacheKey) -> bool {
      auto cached = state.renderCache.find(cacheKey);
      Json response = Json();
      if (cached != state.renderCache.end()) response = cached->second;
      else {
        response = requestSync(type, params, 250);
        if (state.renderCache.size() > 200) state.renderCache.clear();
        state.renderCache[cacheKey] = response;
      }
      if (response.isObject() && response.boolOr("success", false)) {
        if (const Json* data = response.find("data"); data && data->isObject()) {
          return data->boolOr("found", false);
        }
      }
      return false;
    };
    auto extensionLinesFromCache = [&](const std::string& cacheKey) -> std::vector<std::string> {
      std::vector<std::string> lines;
      auto cached = state.renderCache.find(cacheKey);
      if (cached == state.renderCache.end()) return lines;
      const Json& response = cached->second;
      if (response.isObject() && response.boolOr("success", false)) {
        if (const Json* data = response.find("data"); data && data->isObject()) {
          if (data->boolOr("found", false)) {
            if (const Json* arr = data->find("lines"); arr && arr->isArray()) {
              for (const auto& line : arr->asArray()) {
                if (line.isString()) lines.push_back(line.asString());
              }
            }
          }
        }
      }
      return lines;
    };
    auto appendImageThumbnails = [&](Elements& body, const std::vector<Json>& images) {
      if (!state.showImages || images.empty()) return;
      for (const auto& block : images) {
        if (!block.isObject()) continue;
        const std::string data = block.stringOr("data");
        const std::string mime = block.stringOr("mimeType");
        if (data.empty()) continue;
        const int cellWidth = static_cast<int>(
            std::max<int64_t>(1, std::min<int64_t>(state.imageWidthCells, 80)));
        const std::string sample = data.substr(0, 96);
        const std::string key = mime + "|" + std::to_string(data.size()) + "|" +
                                std::to_string(std::hash<std::string>{}(sample)) + "|" +
                                std::to_string(cellWidth);
        auto& entry = thumbnailCache[key];
        if (!entry.attempted) {
          entry.attempted = true;
          std::string bytes;
          if (pi::ai::imageBase64Decode(data, &bytes) && !bytes.empty()) {
            pi::ai::RasterImage decoded;
            std::string error;
            if (pi::ai::decodeImageRgba(bytes, mime, &decoded, &error) && decoded.valid()) {
              int targetWidth = cellWidth;
              if (decoded.width < targetWidth) targetWidth = std::max(1, decoded.width);
              int targetHeight = static_cast<int>(std::max<long>(
                  2L, std::lround(static_cast<double>(decoded.height) * targetWidth /
                                   static_cast<double>(decoded.width))));
              if (targetHeight % 2 != 0) ++targetHeight;
              entry.image = pi::ai::resizeImageRgba(decoded, targetWidth, targetHeight);
              entry.ok = entry.image.valid();
            }
          }
          if (thumbnailCache.size() > 32) thumbnailCache.clear();
        }
        if (!entry.ok || !entry.image.valid()) continue;
        const pi::ai::RasterImage& image = entry.image;
        if (nativeImageProtocol != NativeImageProtocol::HalfBlock && nextRawImageSlot < 64) {
          const int rows = (image.height + 1) / 2;
          std::string sequence;
          if (nativeImageProtocol == NativeImageProtocol::Kitty) {
            const size_t byteCount = image.pixels.size();
            const std::string rawPixels(reinterpret_cast<const char*>(image.pixels.data()), byteCount);
            const std::string encoded = base64Encode(rawPixels);
            constexpr size_t kChunkBytes = 4096;
            for (size_t offset = 0; offset < encoded.size(); offset += kChunkBytes) {
              const bool last = offset + kChunkBytes >= encoded.size();
              sequence += "\x1b_G";
              if (offset == 0) {
                sequence += "f=32,t=d,a=T,s=" + std::to_string(image.width) +
                            ",v=" + std::to_string(image.height) +
                            ",c=" + std::to_string(image.width) +
                            ",r=" + std::to_string(rows) + ",C=1,q=2,";
              }
              sequence += std::string("m=") + (last ? "0" : "1") + ";" +
                          encoded.substr(offset, std::min(kChunkBytes, encoded.size() - offset)) +
                          "\x1b\\";
            }
          } else {
            sequence = "\x1b" "7\x1b]1337;File=inline=1;preserveAspectRatio=1;width=" +
                       std::to_string(image.width) + ";" + data + "\x07\x1b" "8";
          }
          const int slot = nextRawImageSlot++;
          Screen::SetRawEscapeSlot(slot, std::move(sequence));
          body.push_back(text(Screen::RawEscapeSlotText(slot)));
          for (int row = 1; row < rows; ++row) {
            body.push_back(text(std::string(static_cast<size_t>(std::max(1, std::min(image.width, 200))), ' ')));
          }
          continue;
        }
        auto pixelColor = [&](int x, int y) -> Color {
          if (y < 0 || y >= image.height || x < 0 || x >= image.width) {
            return Color::RGB(0, 0, 0);
          }
          const uint8_t* pixel =
              &image.pixels[(static_cast<size_t>(y) * image.width + x) * 4];
          const int alpha = pixel[3];
          const uint8_t red = static_cast<uint8_t>((pixel[0] * alpha) / 255);
          const uint8_t green = static_cast<uint8_t>((pixel[1] * alpha) / 255);
          const uint8_t blue = static_cast<uint8_t>((pixel[2] * alpha) / 255);
          return Color::RGB(red, green, blue);
        };
        const int rows = (image.height + 1) / 2;
        for (int row = 0; row < rows; ++row) {
          Elements line;
          for (int x = 0; x < image.width; ++x) {
            const Color top = pixelColor(x, row * 2);
            const Color bottom = pixelColor(x, row * 2 + 1);
            line.push_back(text("\u2580") | color(top) | bgcolor(bottom));
          }
          body.push_back(hbox(std::move(line)));
        }
      }
    };
    Elements transcriptElements;
    for (const auto& item : state.startupItems) {
      if (item.role != "notice") continue;
      transcriptElements.push_back(vbox({paragraph(truncateText(item.text, 4000)) |
                                         color(Color::Yellow)}));
      transcriptElements.push_back(separatorEmpty());
    }
    for (const auto& item : state.items) {
      if (item.role == "custom") {
        const std::string cacheKey = "msg|" + item.customType + "|" +
                                     std::to_string(std::hash<std::string>{}(item.raw.dump()));
        Json params = Json::object();
        params.set("customType", item.customType);
        params.set("message", item.raw.isObject() ? item.raw : Json::object());
        Json renderOptions = Json::object();
        renderOptions.set("expanded", false);
        params.set("options", renderOptions);
        params.set("width", 80);
        hasExtRenderer("render_message", params, cacheKey);
        std::vector<std::string> lines = extensionLinesFromCache(cacheKey);
        Elements body;
        if (!lines.empty()) {
          for (const auto& line : lines) body.push_back(text(line));
        } else {
          body.push_back(paragraph(truncateText(item.text, 4000)));
        }
        transcriptElements.push_back(vbox(std::move(body)));
      } else if (item.role == "user") {
        const std::string md = transformText(truncateText(item.text, 4000), "user");
        Elements body;
        body.push_back(text("You") | bold | color(Color::Cyan));
        body.push_back(paragraph(md));
        appendImageThumbnails(body, item.images);
        transcriptElements.push_back(vbox(std::move(body)));
      } else if (item.role == "assistant") {
        Elements body;
        body.push_back(text(item.streaming ? "Assistant (streaming...)" : "Assistant") | bold |
                       color(item.isError ? Color::Red : Color::Green));
        if (!state.hideThinkingBlock && !item.thinking.empty()) {
          const std::string label = state.hiddenThinkingLabel.empty() ? "[thinking] "
                                                                      : state.hiddenThinkingLabel + " ";
          body.push_back(paragraph(label + truncateText(item.thinking, 300)) |
                         color(Color::GrayDark) | dim);
        }
        const std::string md = transformText(truncateText(item.text, 8000), "assistant");
        for (auto& element : markdownElements(md)) {
          body.push_back(std::move(element));
        }
        appendImageThumbnails(body, item.images);
        transcriptElements.push_back(vbox(std::move(body)));
      } else if (item.role == "tool") {
        std::string header = "Tool: " + (item.toolName.empty() ? std::string("tool")
                                                               : item.toolName);
        // Nested calls (made by another tool, e.g. a codemode script) are shown
        // indented under their parent with the parent id, matching the
        // `parentToolCallId` carried on the events.
        const bool nested = !item.parentToolCallId.empty();
        if (nested) header = "  ↳ " + header + "  (from " + item.parentToolCallId + ")";
        const std::string phase = item.toolHasResult ? "result" : "call";
        const std::string cacheKey = "tool|" + item.toolName + "|" + phase + "|" +
                                     std::to_string(std::hash<std::string>{}(item.text));
        Json payload = Json::object();
        if (phase == "call") {
          payload.set("args", Json::object({{"raw", Json(item.text)}}));
        } else {
          Json result = Json::object();
          Json content = Json::array();
          content.push(Json::object({{"type", Json("text")}, {"text", Json(item.text)}}));
          result.set("content", std::move(content));
          result.set("isError", item.isError);
          result.set("details", Json::object());
          if (item.raw.isObject()) {
            if (const Json* details = item.raw.find("details"); details) result.set("details", *details);
          }
          payload.set("result", std::move(result));
        }
        Json renderOptions = Json::object();
        renderOptions.set("expanded", state.toolsExpanded);
        renderOptions.set("isPartial", false);
        Json context = Json::object();
        context.set("toolCallId", item.toolCallId);
        context.set("expanded", state.toolsExpanded);
        if (nested) context.set("parentToolCallId", item.parentToolCallId);
        Json params = Json::object();
        params.set("toolName", item.toolName);
        params.set("phase", phase);
        params.set("payload", payload);
        params.set("options", renderOptions);
        params.set("context", context);
        params.set("width", 80);
        hasExtRenderer("render_tool", params, cacheKey);
        std::vector<std::string> lines = extensionLinesFromCache(cacheKey);
        Elements toolBody;
        toolBody.push_back(text(header) | bold | color(item.isError ? Color::Red : Color::Yellow));
        if (!lines.empty()) {
          for (const auto& line : lines) toolBody.push_back(text(line));
        } else {
          toolBody.push_back(paragraph(truncateText(item.text, 4000)) | dim);
        }
        appendImageThumbnails(toolBody, item.images);
        transcriptElements.push_back(vbox(std::move(toolBody)));
      } else if (item.role == "notice") {
        if (item.customType == "cache_warming") {
          transcriptElements.push_back(vbox({paragraph(truncateText(item.text, 4000)) | dim}));
        } else {
          transcriptElements.push_back(
              vbox({paragraph(truncateText(item.text, 4000)) | color(Color::Yellow)}));
        }
      } else {
        transcriptElements.push_back(vbox({text(item.role == "error" ? "Error" : "System") |
                                               bold | color(Color::Red),
                                           paragraph(truncateText(item.text, 4000))}));
        }
      transcriptElements.push_back(separatorEmpty());
    }
    Element transcript = vbox(std::move(transcriptElements));
    // `quietStartup` follows upstream: `true` hides the start-up header and
    // details, `"header"` keeps only the header; `--verbose` forces both.
    const bool showStartupHeader = options.verbose || state.quietStartup != "all";
    const bool showStartupDetails = options.verbose || state.quietStartup == "off";
    if (state.items.empty() && state.startupItems.empty()) {
      transcript = vbox({showStartupHeader
                             ? text("Welcome to pi-cpp. Type a message or /help; /reload reloads resources.") |
                                   dim
                             : text("")});
    }
    std::string status = state.streaming ? "streaming" : (state.compacting ? "compacting" : "idle");
    if (state.streaming && !state.workingMessage.empty()) status = state.workingMessage;
    else if (state.streaming && state.workingVisible && !state.workingFrames.empty()) {
      static const auto started = std::chrono::steady_clock::now();
      const int idx = state.workingIntervalMs > 0
                          ? static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - started).count() /
                                             std::max(1, state.workingIntervalMs)) %
                                static_cast<int>(state.workingFrames.size())
                          : 0;
      status = state.workingFrames[static_cast<size_t>(idx)];
    }
    if (state.childExited) status = "rpc-exited";
    std::string modelLine = state.provider.empty() && state.model.empty()
                                ? "(no model)"
                                : state.provider + "/" + state.model;
    std::string sessionLabel = state.sessionName.empty() ? state.sessionId : state.sessionName;
    auto header = hbox({
        showStartupHeader ? text(" pi-cpp ") | bold | bgcolor(Color::Blue) : text(""),
        showStartupDetails ? text(" " + modelLine + " ") : text(""),
        showStartupDetails ? text(" thinking:" + state.thinking + " ") | dim : text(""),
        showStartupDetails && !sessionLabel.empty()
            ? text(" session:" + sessionLabel) | dim
            : text(""),
        filler(),
        text(status + " ") | color(state.streaming ? Color::Yellow : Color::Green),
    });

    Elements inputArea;
    if (state.customActive) {
      inputArea.push_back(text(state.customOverlay ? "Extension Overlay (Esc cancel)" : "Extension Panel (Esc cancel)") |
                           bold | color(Color::Yellow));
      for (const auto& line : state.customLines) inputArea.push_back(text(line));
    } else if (state.pendingUi.active) {
      const PendingUi& pending = state.pendingUi;
      if (pending.method == "confirm") {
        inputArea.push_back(text("Confirm: " + pending.title) | bold | color(Color::Yellow));
        if (!pending.message.empty()) inputArea.push_back(paragraph(pending.message));
        inputArea.push_back(text("Press y to confirm, n/Esc to cancel") | dim);
      } else if (pending.method == "select") {
        inputArea.push_back(text("Select: " + pending.title) | bold | color(Color::Yellow));
        if (!pending.search.empty()) {
          inputArea.push_back(text("Filter: " + pending.search) | dim);
        }
        const int total = static_cast<int>(pending.options.size());
        const int start = std::max(0, std::min(pending.scrollOffset,
                                               std::max(0, total - kSelectPageSize)));
        const int end = std::min(total, start + kSelectPageSize);
        if (start > 0) {
          inputArea.push_back(text("   ↑ " + std::to_string(start) + " more") | dim);
        }
        for (int i = start; i < end; ++i) {
          bool selected = i == pending.selected;
          inputArea.push_back(text((selected ? " > " : "   ") +
                                   pending.options[static_cast<size_t>(i)]) |
                              (selected ? bold | color(Color::Yellow) : dim));
        }
        if (end < total) {
          inputArea.push_back(text("   ↓ " + std::to_string(total - end) + " more") | dim);
        }
        if (total == 0) {
          inputArea.push_back(text("   No matching options") | dim);
        }
        inputArea.push_back(text("Arrow keys to choose, type to filter, Enter confirm, Esc cancel") | dim);
      } else if (pending.method == "input" || pending.method == "editor") {
        inputArea.push_back(text((pending.method == "editor" ? "Editor: " : "Input: ") +
                                 pending.title) | bold | color(Color::Yellow));
        if (!pending.message.empty()) inputArea.push_back(paragraph(pending.message));
        inputArea.push_back(text("Enter submit, Esc cancel") | dim);
      }
    }
    if (state.login.active) {
      inputArea.push_back(text("Login: " + state.login.provider) | bold | color(Color::Yellow));
      if (!state.login.status.empty()) inputArea.push_back(paragraph(state.login.status));
      for (const auto& line : state.login.lines) inputArea.push_back(paragraph(line) | dim);
      const auto& loginPrompt = state.login.prompt;
      if (loginPrompt && loginPrompt->active && !loginPrompt->done) {
        if (loginPrompt->select) {
          inputArea.push_back(text(loginPrompt->title) | bold | color(Color::Yellow));
          if (!loginPrompt->message.empty()) inputArea.push_back(paragraph(loginPrompt->message));
          const int total = static_cast<int>(loginPrompt->options.size());
          const int start = std::max(
              0, std::min(loginPrompt->selected - kSelectPageSize / 2,
                          std::max(0, total - kSelectPageSize)));
          const int end = std::min(total, start + kSelectPageSize);
          if (start > 0) {
            inputArea.push_back(text("   ↑ " + std::to_string(start) + " more") | dim);
          }
          for (int i = start; i < end; ++i) {
            const bool selected = i == loginPrompt->selected;
            std::string label = loginPrompt->options[static_cast<size_t>(i)].label;
            if (label.empty()) label = loginPrompt->options[static_cast<size_t>(i)].id;
            const std::string description =
                loginPrompt->options[static_cast<size_t>(i)].description;
            inputArea.push_back(
                text((selected ? " > " : "   ") + label +
                     (description.empty() ? std::string() : " - " + description)) |
                (selected ? bold | color(Color::Yellow) : dim));
          }
          if (end < total) {
            inputArea.push_back(text("   ↓ " + std::to_string(total - end) + " more") | dim);
          }
          inputArea.push_back(text("Arrow keys to choose, Enter confirm, Esc cancel") | dim);
        } else {
          inputArea.push_back(text(loginPrompt->title) | bold | color(Color::Yellow));
          if (!loginPrompt->message.empty()) inputArea.push_back(paragraph(loginPrompt->message));
          const std::string visible =
              loginPrompt->secret ? std::string(input.size(), '*') : input;
          inputArea.push_back(hbox({text(" > ") | bold, text(visible) | flex}));
          inputArea.push_back(text("Enter submit, Esc cancel") | dim);
        }
      } else {
        inputArea.push_back(text("Working... Esc/Ctrl-C cancel") | dim);
      }
    }
    if (state.summaryCustomActive) {
      inputArea.push_back(text("Custom summarization instructions") | bold | color(Color::Yellow));
      inputArea.push_back(hbox({text(" > ") | bold, text(input) | flex}));
      inputArea.push_back(text("Enter submit, Esc cancel") | dim);
    }
    if (inputModal && !state.pendingUi.active) inputModal = false;

    if (state.selector.active) {
      const Selector& selector = state.selector;
      inputArea.push_back(text(" " + selector.title + " ") | bold | color(Color::Cyan));
      const int total = static_cast<int>(selector.items.size());
      const int start = std::max(0, std::min(selector.scrollOffset,
                                             std::max(0, total - kSelectorPageSize)));
      const int end = std::min(total, start + kSelectorPageSize);
      if (start > 0) {
        inputArea.push_back(text("   ↑ " + std::to_string(start) + " more") | dim);
      }
      for (int i = start; i < end; ++i) {
        const SelectorItem& item = selector.items[static_cast<size_t>(i)];
        const bool selected = i == selector.selected;
        Elements line;
        line.push_back(text(selected ? " > " : "   ") | bold);
        line.push_back(text(item.label) |
                       (item.disabled ? dim
                                      : (selected ? bold | color(Color::Yellow)
                                                  : color(Color::White))));
        if (!item.secondary.empty()) {
          line.push_back(text("  " + item.secondary) | dim);
        }
        inputArea.push_back(hbox(std::move(line)));
      }
      if (end < total) {
        inputArea.push_back(text("   ↓ " + std::to_string(total - end) + " more") | dim);
      }
      if (selector.kind == "scoped_models") {
        // Search field, action hints and the enabled counter.
        const std::string search = state.scopedModelsSearch;
        inputArea.push_back(
            text(" Search: " + (search.empty() ? std::string("(type to filter)") : search) +
                 " · showing " + std::to_string(selector.items.size()) + "/" +
                 std::to_string(state.scopedModelsAllKeys.size())) |
            dim);
        size_t enabledCount = 0;
        if (state.scopedModelsAll) {
          enabledCount = state.scopedModelsAllKeys.size();
        } else {
          enabledCount = state.scopedModelsEnabled.size();
        }
        inputArea.push_back(text("Enter toggle, Ctrl+A all, Ctrl+X clear, Ctrl+P provider, "
                                 "Alt+Up/Down reorder, Ctrl+S save, Esc close") | dim);
        inputArea.push_back(text(" " + std::to_string(enabledCount) + "/" +
                                 std::to_string(state.scopedModelsAllKeys.size()) + " enabled") | dim);
      } else if (state.labelEditActive) {
        inputArea.push_back(text("Edit label (Enter save, Esc cancel):") | bold |
                            color(Color::Cyan));
        inputArea.push_back(hbox({text(" > ") | bold, inputComponent->Render() | flex}));
      } else {
        inputArea.push_back(
            text(selector.readOnly
                     ? "Up/Down scroll, Enter/Esc close"
                     : (selector.kind == "settings"
                            ? "Up/Down select, Enter edit, Esc close"
                            : (selector.kind == "tree"
                                   ? "Up/Down select, Enter confirm, r rename, Esc cancel"
                                   : "Up/Down select, Enter confirm, Esc cancel"))) |
            dim);
      }
    }

    // Slash command suggestions.
    std::string trimmedInput = trim(input);
    if (!state.pendingUi.active && !state.selector.active && !state.login.active &&
        !state.summaryCustomActive && trimmedInput.size() >= 1 && trimmedInput[0] == '/' &&
        trimmedInput.find(' ') == std::string::npos) {
      const std::string prefix = trimmedInput.substr(1);
      Elements suggestions;
      int shown = 0;
      for (const auto& builtin : builtinSlashCommands()) {
        if (builtin.name.rfind(prefix, 0) == 0 && shown < 8) {
          suggestions.push_back(hbox({text(" /" + builtin.name) | bold | color(Color::Cyan),
                                      text("  " + builtin.description) | dim}));
          ++shown;
        }
      }
      for (const auto& command : state.commands) {
        if (command.name.rfind(prefix, 0) == 0 && shown < 8) {
          suggestions.push_back(hbox({text(" /" + command.name) | bold | color(Color::Cyan),
                                      text("  " + command.description) | dim}));
          ++shown;
        }
      }
      if (!suggestions.empty()) {
        inputArea.push_back(vbox(std::move(suggestions)) | border);
      }
    }

    if (!state.extensionStatus.empty()) {
      inputArea.push_back(text(state.extensionStatus) | dim);
    }
    for (const auto& line : state.widgetLines) {
      inputArea.push_back(text(line) | dim);
    }
    if (!state.notice.empty()) {
      inputArea.push_back(paragraph(state.notice) |
                          (state.noticeError ? color(Color::Red) : color(Color::Yellow)));
    }
    inputArea.push_back(separator());
    if (!state.customActive && !state.login.active && !state.summaryCustomActive &&
        !state.labelEditActive) {
      if (state.customEditorEnabled) {
        if (state.editorDirty) {
          Json request = Json::object();
          request.set("width", 80);
          Json context = Json::object();
          context.set("text", input);
          request.set("context", std::move(context));
          Json response = requestSync("render_editor", request, 200);
          state.editorLines.clear();
          if (response.isObject() && response.boolOr("success", false)) {
            if (const Json* data = response.find("data"); data && data->isObject()) {
              if (const Json* lines = data->find("lines"); lines && lines->isArray()) {
                for (const auto& line : lines->asArray()) {
                  if (line.isString()) state.editorLines.push_back(line.asString());
                }
              }
            }
          }
          state.editorDirty = false;
        }
        Elements editorView;
        if (state.editorLines.empty()) {
          editorView.push_back(text(" > " + input) | dim);
        } else {
          for (const auto& line : state.editorLines) editorView.push_back(text(line));
        }
        inputArea.push_back(vbox(std::move(editorView)));
      } else {
        inputArea.push_back(hbox({text(" > ") | bold, inputComponent->Render() | flex}));
      }
    }
    Elements footerElements;
    std::string footerCost;
    if (state.costKnown) {
      footerCost = " $" + std::to_string(state.cost).substr(0, 6);
      if (!state.billingLabel.empty()) footerCost += " " + state.billingLabel;
      footerCost += " ";
    } else if (!state.billingLabel.empty()) {
      footerCost = " $0.000 " + state.billingLabel + " ";
    }
    footerElements.push_back(hbox({
        text(" Enter send | Ctrl+J newline | Ctrl+R history | Esc/Ctrl-C abort/exit | Tab complete | /help") |
            dim,
        filler(),
        text(footerCost),
    }));
    for (const auto& line : state.footerLines) footerElements.push_back(text(line) | dim);
    auto footer = vbox(std::move(footerElements));

    int transcriptHeight = 1;
    {
      transcript->ComputeRequirement();
      transcriptHeight = std::max(1, transcript->requirement().min_y);
    }
    const int maxTranscriptScroll = std::max(0, transcriptHeight - 1);
    if (transcriptScroll > maxTranscriptScroll) transcriptScroll = maxTranscriptScroll;
    Elements layout;
    for (const auto& line : state.headerLines) layout.push_back(text(line));
    layout.push_back(header);
    layout.push_back(separator());
    if (transcriptScroll <= 0) {
      layout.push_back(transcript | focusPositionRelative(0, 1) | vscroll_indicator |
                       yframe | flex);
    } else {
      layout.push_back(transcript |
                       focusPosition(0, std::max(0, transcriptHeight - 1 - transcriptScroll)) |
                       vscroll_indicator | yframe | flex);
    }
    layout.push_back(separator());
    for (auto& element : inputArea) layout.push_back(std::move(element));
    layout.push_back(footer);
    return vbox(std::move(layout)) | border;
  });

  std::thread reader([&]() {
    auto drainStderr = [&]() {
      std::string errLine;
      try {
        while (child.readStderrLine(errLine)) {
          const std::string trimmed = trim(errLine);
          if (trimmed.empty()) continue;
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          const std::string lower = [&]() {
            std::string value = trimmed;
            for (char& c : value) {
              c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return value;
          }();
          addNoticeLocked("stderr: " + truncateText(trimmed, 500),
                          lower.find("error") != std::string::npos ||
                              lower.find("failed") != std::string::npos);
        }
      } catch (...) {
      }
    };
    while (!stopReader.load()) {
      std::string line;
      bool gotLine = false;
      try {
        gotLine = child.readLine(line,
                                 JsonlProcess::Clock::now() + std::chrono::milliseconds(200),
                                 nullptr);
      } catch (const std::exception& error) {
        drainStderr();
        if (!stopReader.load()) {
          std::lock_guard<std::recursive_mutex> lock(stateMutex);
          state.childExited = true;
          state.streaming = false;
          state.notice = std::string("RPC process ended: ") + error.what();
          state.noticeError = true;
        }
        wake();
        break;
      }
      drainStderr();
      if (!gotLine) {
        wake();
        continue;
      }
      std::string parseError;
      Json record = Json::parse(line, &parseError);
      if (!parseError.empty() || !record.isObject()) {
        std::lock_guard<std::recursive_mutex> lock(stateMutex);
        state.notice = "Invalid RPC record from child: " + parseError;
        state.noticeError = true;
        wake();
        continue;
      }
      handleRecord(record);
      wake();
    }
  });

  // Initial RPC requests.
  {
    Json request = Json::object();
    request.set("id", "init_state");
    request.set("type", "get_state");
    sendRaw(request);
    request = Json::object();
    request.set("id", "init_messages");
    request.set("type", "get_messages");
    sendRaw(request);
    request = Json::object();
    request.set("id", "init_commands");
    request.set("type", "get_commands");
    sendRaw(request);
    request = Json::object();
    request.set("id", "init_shortcuts");
    request.set("type", "get_shortcuts");
    sendRaw(request);
    request = Json::object();
    request.set("id", "init_ui_settings");
    request.set("type", "get_ui_settings");
    sendRaw(request);
    request = Json::object();
    request.set("id", "init_trust_status");
    request.set("type", "get_trust_status");
    sendRaw(request);
  }
  // Pull UI settings before the first frame so `quietStartup` never flashes the
  // header it is supposed to hide.
  {
    Json response = requestSync("get_ui_settings", Json::object(), 500);
    const Json* data = response.isObject() ? response.find("data") : nullptr;
    if (data && data->isObject()) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      applyUiSettingsLocked(*data);
    }
  }
  // Startup changelog and extension update notices. These only run for empty
  // sessions and persist the seen versions through update_settings.
  {
    Json patch = Json::object();
    Json stateResponse = requestSync("get_state", Json::object(), 500);
    const Json* stateData =
        stateResponse.isObject() ? stateResponse.find("data") : nullptr;
    const int64_t messageCount =
        stateData && stateData->isObject() ? stateData->intOr("messageCount", 0) : 0;
    if (messageCount == 0) {
      std::lock_guard<std::recursive_mutex> lock(stateMutex);
      std::vector<TranscriptItem> notices;
      bool updated = false;
      const std::string currentVersion = kPiCppVersion;
      const auto entries = parseChangelogEntries(kEmbeddedChangelog);
      if (state.lastChangelogVersion.empty()) {
        state.lastChangelogVersion = currentVersion;
        patch.set("lastChangelogVersion", currentVersion);
        updated = true;
      } else if (!parseChangelogVersion(state.lastChangelogVersion)) {
        state.lastChangelogVersion = currentVersion;
        patch.set("lastChangelogVersion", currentVersion);
        updated = true;
      } else {
        const auto newEntries =
            newerChangelogEntries(entries, state.lastChangelogVersion);
        if (!newEntries.empty()) {
          std::string text;
          if (state.collapseChangelog) {
            std::string latest = newEntries.front().version;
            for (const auto& entry : newEntries) {
              if (isVersionNewer(entry.version, latest)) latest = entry.version;
            }
            text = "Updated to v" + latest +
                   ". Use /changelog to view full changelog.";
          } else {
            text = "What's New\n\n" + renderChangelogMarkdown(newEntries, true);
          }
          TranscriptItem item;
          item.role = "notice";
          item.customType = "changelog";
          item.text = std::move(text);
          notices.push_back(std::move(item));
          state.lastChangelogVersion = currentVersion;
          patch.set("lastChangelogVersion", currentVersion);
          updated = true;
        }
      }

      std::vector<std::string> collapsedExtensionNotices;
      std::string expandedExtensionNotices;
      for (const auto& extension : state.extensionChangelogs) {
        if (extension.key.empty() || extension.version.empty() ||
            extension.changelogPath.empty()) {
          continue;
        }
        const std::string displayName =
            extension.name.empty() ? extension.key : extension.name;
        const auto existing = state.extensionChangelogVersions.find(extension.key);
        bool recordVersion = false;
        std::vector<ChangelogEntry> extensionEntries;
        if (existing == state.extensionChangelogVersions.end()) {
          recordVersion = true;
        } else if (!parseChangelogVersion(existing->second)) {
          recordVersion = true;
        } else {
          std::ifstream stream(extension.changelogPath);
          if (!stream) {
            recordVersion = true;
          } else {
            std::stringstream buffer;
            buffer << stream.rdbuf();
            extensionEntries = parseChangelogEntries(buffer.str());
            const auto newer =
                newerChangelogEntries(extensionEntries, existing->second);
            if (!newer.empty()) {
              recordVersion = true;
              if (state.collapseChangelog) {
                collapsedExtensionNotices.push_back(
                    "Updated " + displayName + " to v" + extension.version + ".");
              } else {
                for (const auto& entry : newer) {
                  std::string markdown = entry.markdown;
                  if (markdown.rfind("## ", 0) == 0) {
                    markdown = "## " + displayName + " " + markdown.substr(3);
                  }
                  if (!expandedExtensionNotices.empty()) {
                    expandedExtensionNotices += "\n\n";
                  }
                  expandedExtensionNotices += markdown;
                }
              }
            }
          }
        }
        if (recordVersion) {
          state.extensionChangelogVersions[extension.key] = extension.version;
          updated = true;
        }
      }
      if (!collapsedExtensionNotices.empty() || !expandedExtensionNotices.empty()) {
        TranscriptItem item;
        item.role = "notice";
        item.customType = "extension_changelog";
        if (state.collapseChangelog) {
          std::string text = "Extension Updates\n\n";
          for (size_t i = 0; i < collapsedExtensionNotices.size(); ++i) {
            if (i > 0) text += "\n\n";
            text += collapsedExtensionNotices[i];
          }
          item.text = std::move(text);
        } else {
          item.text = "Extension Updates\n\n" + expandedExtensionNotices;
        }
        notices.push_back(std::move(item));
      }
      if (!notices.empty()) {
        state.startupItems.insert(state.startupItems.end(), notices.begin(),
                                  notices.end());
      }
      if (updated) {
        Json versions = Json::object();
        for (const auto& kv : state.extensionChangelogVersions) {
          versions.set(kv.first, kv.second);
        }
        patch.set("extensionChangelogVersions", std::move(versions));
      }
    }
    if (patch.isObject() && !patch.asObject().empty()) {
      Json updateRequest = Json::object();
      updateRequest.set("patch", std::move(patch));
      requestSync("update_settings", updateRequest, 1000);
    }
  }
  if (options.resume) openResumeSelector();

  screen.Loop(renderer);
  {
    std::lock_guard<std::recursive_mutex> lock(stateMutex);
    state.login.cancelRequested = true;
    if (state.login.prompt) {
      state.login.prompt->done = true;
      state.login.prompt->cancelled = true;
      state.login.prompt->active = false;
    }
  }
  loginCv.notify_all();
  if (loginThread.joinable()) loginThread.join();
  stopReader.store(true);
  child.stop();
  if (reader.joinable()) reader.join();
  return 0;
}

#else

int runTui(const CliOptions&, const std::string&) {
  std::cerr << "pi-cpp: interactive TUI was not compiled (FTXUI unavailable); "
               "use -p/--print or --mode json|rpc\n";
  return 2;
}

#endif

}  // namespace pi::runtime::detail
