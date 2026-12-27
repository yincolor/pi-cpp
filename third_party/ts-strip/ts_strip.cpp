#include "ts_strip.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::ts_strip {

namespace {

enum class TokKind { Ident, Number, String, Template, Regex, Punct, Eof };

struct Token {
  TokKind kind = TokKind::Eof;
  std::string_view text;
  size_t start = 0;
  size_t end = 0;
  bool newline_before = false;
};

bool isIdentStart(unsigned char c) {
  return std::isalpha(c) || c == '_' || c == '$' || c >= 0x80;
}
bool isIdentPart(unsigned char c) { return isIdentStart(c) || std::isdigit(c); }
bool isDigit(unsigned char c) { return c >= '0' && c <= '9'; }

bool keywordAllowsRegex(std::string_view text) {
  static const char* const kws[] = {
      "return", "throw", "case", "delete", "void", "typeof", "new", "in", "of",
      "instanceof", "yield", "await", "do", "else", "export", "default", "extends",
      "implements", "as", "satisfies", "keyof", "infer", "is", "asserts",
      "readonly", "declare", "abstract", "type", "interface", "namespace", "module",
      "enum", "import"};
  for (const char* kw : kws) {
    if (text == kw) return true;
  }
  return false;
}
bool keywordEndsExpression(std::string_view text) {
  static const char* const kws[] = {
      "this", "true", "false", "null", "undefined", "super", "NaN", "Infinity"};
  for (const char* kw : kws) {
    if (text == kw) return true;
  }
  return false;
}

static bool regex_allowed_after(char prev) {
  if (prev == '\0') return true;
  return std::strchr("([{,;:=!?&|+-*/%^~<>", prev) != nullptr;
}

class Lexer {
 public:
  explicit Lexer(const std::string& src) : src_(src) {}

  std::vector<Token> run() {
    std::vector<Token> out;
    if (src_.size() >= 3 && static_cast<unsigned char>(src_[0]) == 0xEF &&
        static_cast<unsigned char>(src_[1]) == 0xBB &&
        static_cast<unsigned char>(src_[2]) == 0xBF) {
      pos_ = 3;
    }
    if (src_.compare(0, 2, "#!") == 0) {
      while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
    }
    bool can_start_regex = true;
    bool newline = false;
    while (pos_ < src_.size()) {
      skipWhitespaceAndComments(newline);
      if (pos_ >= src_.size()) break;
      size_t start = pos_;
      unsigned char c = static_cast<unsigned char>(src_[pos_]);
      Token tok;
      tok.start = start;
      tok.newline_before = newline;
      newline = false;
      if (isIdentStart(c)) {
        ++pos_;
        while (pos_ < src_.size() && isIdentPart(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        tok.kind = TokKind::Ident;
        tok.text = std::string_view(src_).substr(start, pos_ - start);
        tok.end = pos_;
        can_start_regex = keywordAllowsRegex(tok.text) ||
                          (!keywordEndsExpression(tok.text) && false);
        if (tok.text == "this" || tok.text == "true" || tok.text == "false" ||
            tok.text == "null" || tok.text == "super") {
          can_start_regex = false;
        }
      } else if (isDigit(c) || (c == '.' && pos_ + 1 < src_.size() &&
                                isDigit(static_cast<unsigned char>(src_[pos_ + 1])))) {
        scanNumber();
        tok.kind = TokKind::Number;
        tok.text = std::string_view(src_).substr(start, pos_ - start);
        tok.end = pos_;
        can_start_regex = false;
      } else if (c == '\'' || c == '"') {
        scanString(c);
        tok.kind = TokKind::String;
        tok.text = std::string_view(src_).substr(start, pos_ - start);
        tok.end = pos_;
        can_start_regex = false;
      } else if (c == '`') {
        scanTemplate();
        tok.kind = TokKind::Template;
        tok.text = std::string_view(src_).substr(start, pos_ - start);
        tok.end = pos_;
        can_start_regex = false;
      } else if (c == '/' && can_start_regex && pos_ + 1 < src_.size() &&
                 src_[pos_ + 1] != '/' && src_[pos_ + 1] != '*') {
        scanRegex();
        tok.kind = TokKind::Regex;
        tok.text = std::string_view(src_).substr(start, pos_ - start);
        tok.end = pos_;
        can_start_regex = false;
      } else {
        scanPunct();
        tok.kind = TokKind::Punct;
        tok.text = std::string_view(src_).substr(start, pos_ - start);
        tok.end = pos_;
        if (tok.text == ")" || tok.text == "]" || tok.text == "}" ||
            tok.text == "++" || tok.text == "--") {
          can_start_regex = false;
        } else {
          can_start_regex = true;
        }
      }
      out.push_back(tok);
    }
    Token eof;
    eof.kind = TokKind::Eof;
    eof.start = eof.end = src_.size();
    eof.newline_before = true;
    out.push_back(eof);
    return out;
  }

 private:
  void skipWhitespaceAndComments(bool& newline) {
    while (pos_ < src_.size()) {
      unsigned char c = static_cast<unsigned char>(src_[pos_]);
      if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f') {
        ++pos_;
      } else if (c == '\n') {
        ++pos_;
        newline = true;
      } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
        pos_ += 2;
        while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
      } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '*') {
        pos_ += 2;
        while (pos_ + 1 < src_.size() && !(src_[pos_] == '*' && src_[pos_ + 1] == '/')) {
          if (src_[pos_] == '\n') newline = true;
          ++pos_;
        }
        if (pos_ + 1 < src_.size()) pos_ += 2;
        else pos_ = src_.size();
      } else {
        break;
      }
    }
  }

  void scanNumber() {
    if (src_[pos_] == '0' && pos_ + 1 < src_.size() &&
        (src_[pos_ + 1] == 'x' || src_[pos_ + 1] == 'X' || src_[pos_ + 1] == 'b' ||
         src_[pos_ + 1] == 'B' || src_[pos_ + 1] == 'o' || src_[pos_ + 1] == 'O')) {
      pos_ += 2;
      while (pos_ < src_.size() &&
             (std::isalnum(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_')) {
        ++pos_;
      }
      if (pos_ < src_.size() && src_[pos_] == 'n') ++pos_;
      return;
    }
    while (pos_ < src_.size() &&
           (isDigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_')) {
      ++pos_;
    }
    if (pos_ < src_.size() && src_[pos_] == '.') {
      ++pos_;
      while (pos_ < src_.size() &&
             (isDigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_')) {
        ++pos_;
      }
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      size_t save = pos_++;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
      bool digits = false;
      while (pos_ < src_.size() &&
             (isDigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '_')) {
        ++pos_;
        digits = true;
      }
      if (!digits) pos_ = save;
    }
    if (pos_ < src_.size() && src_[pos_] == 'n') ++pos_;
  }

  void scanString(char quote) {
    ++pos_;
    while (pos_ < src_.size()) {
      char c = src_[pos_++];
      if (c == '\\') {
        if (pos_ < src_.size()) ++pos_;
      } else if (c == quote) {
        break;
      } else if (c == '\n') {
        break;
      }
    }
  }

  void scanTemplate() {
    ++pos_;  // opening `
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == '\\') {
        pos_ += (pos_ + 1 < src_.size()) ? 2 : 1;
      } else if (c == '`') {
        ++pos_;
        return;
      } else if (c == '$' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '{') {
        pos_ += 2;
        scanTemplateExpression();
      } else {
        ++pos_;
      }
    }
  }

  void scanTemplateExpression() {
    int depth = 1;
    char prev = '\0';
    while (pos_ < src_.size() && depth > 0) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else if (c == '{') {
        ++depth;
        ++pos_;
        prev = '{';
      } else if (c == '}') {
        --depth;
        ++pos_;
        prev = '}';
      } else if (c == '\'' || c == '"') {
        scanString(c);
        prev = c;
      } else if (c == '`') {
        scanTemplate();
        prev = '`';
      } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
        pos_ += 2;
        while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
      } else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '*') {
        pos_ += 2;
        while (pos_ + 1 < src_.size() && !(src_[pos_] == '*' && src_[pos_ + 1] == '/')) ++pos_;
        if (pos_ + 1 < src_.size()) pos_ += 2;
      } else if (c == '/' && regex_allowed_after(prev)) {
        scanRegex();
        prev = '/';
      } else {
        prev = c;
        ++pos_;
      }
    }
  }

  void scanRegex() {
    ++pos_;  // opening /
    bool in_class = false;
    while (pos_ < src_.size()) {
      char c = src_[pos_++];
      if (c == '\\') {
        if (pos_ < src_.size()) ++pos_;
      } else if (c == '[') {
        in_class = true;
      } else if (c == ']') {
        in_class = false;
      } else if (c == '/' && !in_class) {
        break;
      } else if (c == '\n') {
        break;
      }
    }
    while (pos_ < src_.size() && std::isalpha(static_cast<unsigned char>(src_[pos_]))) ++pos_;
  }

  void scanPunct() {
    static const char* const multi[] = {
        ">>>=", "===", "!==", ">>>", "**=", "??" "=", "&&=", "||=", "<<=", "...", "=>",
        "??", "?.", "==", "!=", "&&", "||", "++", "--", "+=", "-=", "*=", "/=", "%=",
        "&=", "|=", "^=", "**"};
    std::string_view rest(src_.data() + pos_, src_.size() - pos_);
    for (const char* m : multi) {
      size_t len = std::char_traits<char>::length(m);
      if (rest.size() >= len && rest.substr(0, len) == m) {
        pos_ += len;
        return;
      }
    }
    ++pos_;
  }

  const std::string& src_;
  size_t pos_ = 0;
};

struct Range {
  size_t start;
  size_t end;
};

class Stripper {
 public:
  explicit Stripper(const std::string& src) : src_(src), tokens_(Lexer(src).run()) {}

  StripResult run() {
    size_t i = 0;
    parseProgram(i, false);
    StripResult result;
    if (!error_.empty()) {
      result.ok = false;
      result.diagnostics = error_;
      return result;
    }
    // Apply all blanking ranges while preserving newline bytes.
    std::sort(ranges_.begin(), ranges_.end(),
              [](const Range& a, const Range& b) {
                return a.start < b.start || (a.start == b.start && a.end < b.end);
              });
    std::vector<Range> merged;
    for (const auto& r : ranges_) {
      if (r.end <= r.start) continue;
      if (!merged.empty() && r.start <= merged.back().end) {
        merged.back().end = std::max(merged.back().end, r.end);
      } else {
        merged.push_back(r);
      }
    }
    std::string out = src_;
    for (const auto& r : merged) {
      size_t end = std::min(r.end, out.size());
      for (size_t k = std::min(r.start, out.size()); k < end; ++k) {
        if (out[k] != '\n' && out[k] != '\r') out[k] = ' ';
      }
    }
    if (out.size() >= 2 && out[0] == '#' && out[1] == '!') {
      out[0] = '/';
      out[1] = '/';
    }
    if (!insertions_.empty()) {
      std::sort(insertions_.begin(), insertions_.end(),
                [](const auto& a, const auto& b) { return a.first > b.first; });
      for (const auto& item : insertions_) {
        const size_t pos = std::min(item.first, out.size());
        out.insert(pos, item.second);
      }
    }
    result.ok = true;
    result.code = std::move(out);
    return result;
  }

 private:
  const Token& tok(size_t i) const { return tokens_[std::min(i, tokens_.size() - 1)]; }
  size_t size() const { return tokens_.size(); }
  bool eof(size_t i) const { return tok(i).kind == TokKind::Eof; }
  bool isTok(size_t i, std::string_view text) const { return tok(i).text == text; }
  bool isIdent(size_t i) const { return tok(i).kind == TokKind::Ident; }
  bool isIdent(size_t i, std::string_view text) const {
    return tok(i).kind == TokKind::Ident && tok(i).text == text;
  }
  bool isPunct(size_t i, std::string_view text) const {
    return tok(i).kind == TokKind::Punct && tok(i).text == text;
  }

  void blankTokens(size_t startTok, size_t endTok) {
    if (endTok <= startTok || startTok >= tokens_.size()) return;
    size_t s = tokens_[startTok].start;
    size_t e = tokens_[std::min(endTok, tokens_.size()) - 1].end;
    ranges_.push_back({s, e});
  }
  void blankToken(size_t i) {
    if (i >= tokens_.size()) return;
    ranges_.push_back({tokens_[i].start, tokens_[i].end});
  }
  void blankFrom(size_t startTok, size_t endTok) { blankTokens(startTok, endTok); }

  void errorAt(size_t tokenIndex, const std::string& message) {
    if (!error_.empty()) return;
    size_t offset = tok(tokenIndex).start;
    size_t line = 1;
    size_t line_start = 0;
    for (size_t k = 0; k < offset && k < src_.size(); ++k) {
      if (src_[k] == '\n') {
        ++line;
        line_start = k + 1;
      }
    }
    error_ = std::to_string(line) + ":" + std::to_string(offset - line_start + 1) + ": " + message;
  }

  size_t skipBalanced(size_t i, std::string_view open, std::string_view close) {
    if (!isTok(i, open)) {
      errorAt(i, "expected '" + std::string(open) + "'");
      return i;
    }
    int depth = 0;
    const bool angle = open == "<" && close == ">";
    for (; i < size(); ++i) {
      if (isTok(i, open)) {
        ++depth;
      } else if (isTok(i, close)) {
        --depth;
        if (depth == 0) return i + 1;
      } else if (angle && tok(i).kind == TokKind::Punct && !tok(i).text.empty() &&
                 tok(i).text.find_first_not_of(">") == std::string::npos) {
        depth -= static_cast<int>(tok(i).text.size());
        if (depth <= 0) return i + 1;
      } else if (eof(i)) {
        break;
      }
    }
    errorAt(i, std::string("unterminated '") + std::string(open) + "'");
    return i;
  }

  // Lookahead helper: returns token index just after the matching close token,
  // or size() when unmatched; never sets an error or mutates state.
  size_t findBalancedNoError(size_t i, std::string_view open, std::string_view close) const {
    if (!isTok(i, open)) return size();
    int depth = 0;
    const bool angle = open == "<" && close == ">";
    for (; i < size(); ++i) {
      if (isTok(i, open)) {
        ++depth;
      } else if (isTok(i, close)) {
        --depth;
        if (depth == 0) return i + 1;
      } else if (angle && tok(i).kind == TokKind::Punct && !tok(i).text.empty() &&
                 tok(i).text.find_first_not_of(">") == std::string::npos) {
        depth -= static_cast<int>(tok(i).text.size());
        if (depth <= 0) return i + 1;
      } else if (eof(i)) {
        break;
      }
    }
    return size();
  }

  // Skip a TypeScript type expression starting at token i, returning the first
  // token after the type.
  size_t skipType(size_t i, int depth = 0) {
    if (depth > 64) {
      errorAt(i, "type expression nesting too deep");
      return i;
    }
    if (eof(i)) return i;
    while (isPunct(i, "|") || isPunct(i, "&")) ++i;
    i = skipTypeAtomic(i, depth);
    while (isPunct(i, "|") || isPunct(i, "&")) {
      ++i;
      i = skipTypeAtomic(i, depth);
    }
    if (isIdent(i, "extends")) {
      size_t j = skipType(i + 1, depth + 1);
      if (isPunct(j, "?")) {
        j = skipType(j + 1, depth + 1);
        if (isPunct(j, ":")) j = skipType(j + 1, depth + 1);
        i = j;
      }
    }
    return i;
  }

  size_t skipTypePostfix(size_t i) {
    while (isPunct(i, "[")) {
      i = skipBalanced(i, "[", "]");
    }
    return i;
  }

  size_t skipTypeEntity(size_t i) {
    if (!isIdent(i)) return i;
    ++i;
    while (isPunct(i, ".") && isIdent(i + 1)) i += 2;
    if (isPunct(i, "<")) i = skipBalanced(i, "<", ">");
    return i;
  }

  size_t skipTypeAtomic(size_t i, int depth) {
    if (eof(i)) return i;
    if (isPunct(i, "(")) {
      size_t j = skipBalanced(i, "(", ")");
      if (isPunct(j, "=>")) return skipType(j + 1, depth + 1);
      return skipTypePostfix(j);
    }
    if (isPunct(i, "<")) {
      size_t j = skipBalanced(i, "<", ">");
      if (isPunct(j, "(")) {
        j = skipBalanced(j, "(", ")");
        if (isPunct(j, "=>")) return skipType(j + 1, depth + 1);
      }
      return skipTypePostfix(j);
    }
    if (isPunct(i, "{")) return skipTypePostfix(skipBalanced(i, "{", "}"));
    if (isPunct(i, "[")) return skipTypePostfix(skipBalanced(i, "[", "]"));
    if (isPunct(i, "-") && tok(i + 1).kind == TokKind::Number) {
      return skipTypePostfix(i + 2);
    }
    if (tok(i).kind == TokKind::String || tok(i).kind == TokKind::Number ||
        tok(i).kind == TokKind::Template || tok(i).kind == TokKind::Regex) {
      return skipTypePostfix(i + 1);
    }
    if (isIdent(i)) {
      std::string_view t = tok(i).text;
      if (t == "asserts") {
        size_t j = i + 1;
        if (isIdent(j)) ++j;
        if (isIdent(j, "is")) j = skipType(j + 1, depth + 1);
        return j;
      }
      if (t == "keyof" || t == "readonly" || t == "unique") {
        return skipTypePostfix(skipTypeAtomic(i + 1, depth + 1));
      }
      if (t == "infer") {
        size_t j = i + 1;
        if (isIdent(j)) ++j;
        if (isIdent(j, "extends")) j = skipType(j + 1, depth + 1);
        return j;
      }
      if (t == "typeof") {
        size_t j = i + 1;
        if (isIdent(j, "import") && isPunct(j + 1, "(")) {
          j = skipBalanced(j + 1, "(", ")");
          while (isPunct(j, ".") && isIdent(j + 1)) j += 2;
          if (isPunct(j, "<")) j = skipBalanced(j, "<", ">");
          return skipTypePostfix(j);
        }
        j = skipTypeEntity(j);
        return skipTypePostfix(j);
      }
      if (t == "new" || (t == "abstract" && isIdent(i + 1, "new"))) {
        size_t j = t == "new" ? i + 1 : i + 2;
        if (isPunct(j, "<")) {
          j = skipBalanced(j, "<", ">");
          if (isPunct(j, "(")) {
            j = skipBalanced(j, "(", ")");
            if (isPunct(j, "=>")) return skipType(j + 1, depth + 1);
          }
          return skipTypePostfix(j);
        }
        return j;
      }
      if (t == "import" && isPunct(i + 1, "(")) {
        size_t j = skipBalanced(i + 1, "(", ")");
        while (isPunct(j, ".") && isIdent(j + 1)) j += 2;
        if (isPunct(j, "<")) j = skipBalanced(j, "<", ">");
        return skipTypePostfix(j);
      }
      // Type predicate `x is T`.
      if (isIdent(i + 1, "is")) {
        return skipTypePostfix(skipType(i + 2, depth + 1));
      }
      // Qualified name and generic arguments.
      size_t j = i + 1;
      while (isPunct(j, ".") && isIdent(j + 1)) j += 2;
      if (isPunct(j, "<")) j = skipBalanced(j, "<", ">");
      return skipTypePostfix(j);
    }
    return i;
  }

  // ------------------------------------------------------------------
  // Statement parsing
  // ------------------------------------------------------------------
  void parseProgram(size_t& i, bool in_block) {
    while (!eof(i)) {
      if (isPunct(i, "}")) {
        if (in_block) return;
        errorAt(i, "unexpected '}'");
        return;
      }
      if (!error_.empty()) return;
      size_t before = i;
      parseStatement(i);
      if (i == before) ++i;  // progress guard
    }
  }

  void parseBlock(size_t& i) {
    if (!isPunct(i, "{")) {
      errorAt(i, "expected '{'");
      return;
    }
    ++i;
    parseProgram(i, true);
    if (isPunct(i, "}")) ++i;
  }

  bool canEndExpression(const Token& t) const {
    if (t.kind == TokKind::Ident) {
      static const char* const not_expr[] = {
          "return", "throw", "case", "delete", "void", "typeof", "new", "in", "of",
          "instanceof", "yield", "await", "do", "else", "export",
          "import", "const", "let", "var", "function", "class",
          "if", "for", "while", "switch", "try", "catch", "finally", "with", "debugger",
          "break", "continue"};
      for (const char* kw : not_expr) {
        if (t.text == kw) return false;
      }
      return true;
    }
    if (t.kind == TokKind::Number || t.kind == TokKind::String ||
        t.kind == TokKind::Template || t.kind == TokKind::Regex) {
      return true;
    }
    return t.text == ")" || t.text == "]" || t.text == "}" || t.text == "++" ||
           t.text == "--";
  }

  bool startsStatementContinuation(size_t i) const {
    const Token& t = tok(i);
    if (t.kind == TokKind::Ident) {
      static const char* const cont[] = {
          "in", "of", "instanceof", "as", "satisfies", "extends", "implements"};
      for (const char* c : cont) {
        if (t.text == c) return true;
      }
      return false;
    }
    if (t.kind != TokKind::Punct) return false;
    static const char* const punct[] = {
        ".", "?.", "(", "[", "`", "+", "-", "*", "/", "%", "**", "=", "==", "===",
        "!=", "!==", "<", ">", "<=", ">=", "&&", "||", "??", "&", "|", "^", "?",
        ":", ",", "=>", "&&=", "||=", "??" "=", "+=", "-=", "*=", "/=", "%=", "&=", "|=",
        "^="};
    for (const char* p : punct) {
      if (t.text == p) return true;
    }
    return false;
  }

  void parseStatement(size_t& i) {
    const Token& t = tok(i);
    if (t.kind == TokKind::Eof) return;
    if (isPunct(i, ";")) {
      ++i;
      return;
    }
    if (isPunct(i, "{")) {
      parseBlock(i);
      return;
    }
    if (isIdent(i, "interface") && isIdent(i + 1)) {
      parseInterfaceDecl(i, i);
      return;
    }
    if (isIdent(i, "type") && isIdent(i + 1) &&
        !(isPunct(i + 2, ":") || isPunct(i + 2, "("))) {
      // `type Foo = ...` / `type Foo<T> = ...`; distinguish from identifier `type`.
      size_t probe = i + 2;
      if (isPunct(probe, "<")) probe = skipBalanced(probe, "<", ">");
      if (isPunct(probe, "=")) {
        parseTypeAliasDecl(i, i);
        return;
      }
    }
    if (isIdent(i, "declare")) {
      parseDeclare(i, i);
      return;
    }
    if (isIdent(i, "enum") || (isIdent(i, "const") && isIdent(i + 1, "enum"))) {
      errorAt(i, "enum is not supported by type stripping (requires code generation)");
      return;
    }
    if (isIdent(i, "namespace") && (isIdent(i + 1) || tok(i + 1).kind == TokKind::String)) {
      errorAt(i, "runtime namespace is not supported by type stripping");
      return;
    }
    if (isIdent(i, "module") && (tok(i + 1).kind == TokKind::String ||
                                 isIdent(i + 1))) {
      // `module "x" {}` / `module Foo {}` are TS namespace declarations unless
      // this is an identifier expression. Only treat as declaration when a
      // block or string module name follows.
      if (tok(i + 1).kind == TokKind::String) {
        errorAt(i, "runtime module declaration is not supported by type stripping");
        return;
      }
    }
    if (isIdent(i, "import") && !isPunct(i + 1, "(") && !isPunct(i + 1, ".")) {
      parseImportStmt(i);
      return;
    }
    if (isIdent(i, "export")) {
      parseExportStmt(i);
      return;
    }
    if (isIdent(i, "async") && isIdent(i + 1, "function")) {
      size_t start = i;
      size_t j = i + 1;
      bool signature_only = parseFunctionAt(j, true, start);
      if (signature_only) {
        // Whole declaration already blanked including async.
      }
      i = j;
      return;
    }
    if (isIdent(i, "function")) {
      parseFunctionAt(i, true, i);
      return;
    }
    if (isIdent(i, "abstract") && isIdent(i + 1, "class")) {
      blankToken(i);
      ++i;
      parseClass(i, false);
      return;
    }
    if (isIdent(i, "class")) {
      parseClass(i, false);
      return;
    }
    if (isIdent(i, "const") || isIdent(i, "let") || isIdent(i, "var")) {
      parseVarDecl(i, false);
      return;
    }
    if (isIdent(i, "using") && isIdent(i + 1)) {
      parseVarDecl(i, false);
      return;
    }
    if (isIdent(i, "if")) {
      parseIf(i);
      return;
    }
    if (isIdent(i, "while")) {
      ++i;
      parseParenExpression(i);
      parseStatement(i);
      return;
    }
    if (isIdent(i, "do")) {
      ++i;
      parseStatement(i);
      if (isIdent(i, "while")) {
        ++i;
        parseParenExpression(i);
      }
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isIdent(i, "for")) {
      parseFor(i);
      return;
    }
    if (isIdent(i, "switch")) {
      parseSwitch(i);
      return;
    }
    if (isIdent(i, "try")) {
      parseTry(i);
      return;
    }
    if (isIdent(i, "with")) {
      ++i;
      parseParenExpression(i);
      parseStatement(i);
      return;
    }
    if (isIdent(i, "return") || isIdent(i, "throw")) {
      bool is_return = isIdent(i, "return");
      ++i;
      if (!eof(i) && !isPunct(i, ";") && !isPunct(i, "}") &&
          !(tok(i).newline_before && is_return)) {
        parseExpression(i, {";", "}"}, true);
      }
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isIdent(i, "break") || isIdent(i, "continue")) {
      ++i;
      if (isIdent(i) && !tok(i).newline_before) ++i;
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isIdent(i, "debugger")) {
      ++i;
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isPunct(i, "@")) {
      errorAt(i, "decorators are not supported by type stripping");
      return;
    }
    // Labeled statement: `ident : statement`
    if (isIdent(i) && isPunct(i + 1, ":") && !isIdent(i, "case") &&
        !isIdent(i, "default")) {
      i += 2;
      parseStatement(i);
      return;
    }
    parseExpression(i, {";", "}"}, true);
    if (isPunct(i, ";")) ++i;
  }

  void parseParenExpression(size_t& i) {
    if (!isPunct(i, "(")) {
      errorAt(i, "expected '('");
      return;
    }
    ++i;
    parseExpression(i, {")"}, false);
    if (isPunct(i, ")")) ++i;
  }

  void parseIf(size_t& i) {
    ++i;
    parseParenExpression(i);
    parseStatement(i);
    if (isIdent(i, "else")) {
      ++i;
      parseStatement(i);
    }
  }

  void parseFor(size_t& i) {
    ++i;
    if (isIdent(i, "await")) ++i;
    if (!isPunct(i, "(")) {
      errorAt(i, "expected '(' after for");
      return;
    }
    ++i;
    if (!isPunct(i, ";")) {
      if (isIdent(i, "const") || isIdent(i, "let") || isIdent(i, "var")) {
        parseVarDecl(i, true);
      } else if (isIdent(i, "using")) {
        parseVarDecl(i, true);
      } else {
        parseExpression(i, {";", ")", "in", "of"}, false);
      }
      if (isIdent(i, "in") || isIdent(i, "of")) {
        ++i;
        parseExpression(i, {")"}, false);
        if (isPunct(i, ")")) ++i;
        parseStatement(i);
        return;
      }
    }
    if (isPunct(i, ";")) ++i;
    if (!isPunct(i, ")")) parseExpression(i, {";", ")"}, false);
    if (isPunct(i, ";")) ++i;
    if (!isPunct(i, ")")) parseExpression(i, {")"}, false);
    if (isPunct(i, ")")) ++i;
    parseStatement(i);
  }

  void parseSwitch(size_t& i) {
    ++i;
    parseParenExpression(i);
    if (!isPunct(i, "{")) {
      errorAt(i, "expected '{' after switch");
      return;
    }
    ++i;
    while (!eof(i) && !isPunct(i, "}")) {
      if (isIdent(i, "case")) {
        ++i;
        parseExpression(i, {":"}, false);
        if (isPunct(i, ":")) ++i;
      } else if (isIdent(i, "default") && isPunct(i + 1, ":")) {
        i += 2;
      } else {
        parseStatement(i);
        if (error_.empty() && !isIdent(i, "case") && !isIdent(i, "default") &&
            !isPunct(i, "}")) {
          // Ensure progress.
        }
      }
    }
    if (isPunct(i, "}")) ++i;
  }

  void parseTry(size_t& i) {
    ++i;
    parseBlock(i);
    if (isIdent(i, "catch")) {
      ++i;
      if (isPunct(i, "(")) {
        ++i;
        if (isPunct(i, "{")) {
          // catch without binding (newer JS).
        } else {
          if (isIdent(i)) {
            ++i;
          } else if (isPunct(i, "{") || isPunct(i, "[")) {
            i = skipBalanced(i, isPunct(i, "{") ? "{" : "[", isPunct(i, "{") ? "}" : "]");
          }
          if (isPunct(i, ":")) {
            size_t start = i;
            size_t end = skipType(i + 1);
            blankTokens(start, end);
            i = end;
          }
        }
        if (isPunct(i, ")")) ++i;
      }
      parseBlock(i);
    }
    if (isIdent(i, "finally")) {
      ++i;
      parseBlock(i);
    }
  }

  void parseVarDecl(size_t& i, bool for_header) {
    std::string_view kind = tok(i).text;
    ++i;
    (void)kind;
    for (;;) {
      if (eof(i)) return;
      if (isIdent(i)) {
        ++i;
        if (isPunct(i, "!") && !tok(i).newline_before) {
          blankToken(i);
          ++i;
        }
      } else if (isPunct(i, "{") || isPunct(i, "[")) {
        const bool brace = isPunct(i, "{");
        i = skipBalanced(i, brace ? "{" : "[", brace ? "}" : "]");
      } else {
        break;
      }
      if (isPunct(i, "?")) {
        blankToken(i);
        ++i;
      }
      if (isPunct(i, ":")) {
        size_t start = i;
        size_t end = skipType(i + 1);
        blankTokens(start, end);
        i = end;
      }
      if (isPunct(i, "=")) {
        ++i;
        if (for_header) {
          parseExpression(i, {",", ";", ")", "in", "of"}, false);
        } else {
          parseExpression(i, {",", ";"}, true);
        }
      }
      if (isPunct(i, ",")) {
        ++i;
        continue;
      }
      break;
    }
    if (!for_header && isPunct(i, ";")) ++i;
  }

  void parseInterfaceDecl(size_t& i, size_t blankStart) {
    size_t j = i + 1;
    if (!isIdent(j)) {
      errorAt(j, "expected interface name");
      return;
    }
    ++j;
    if (isPunct(j, "<")) j = skipBalanced(j, "<", ">");
    if (isIdent(j, "extends")) {
      ++j;
      while (!eof(j) && !isPunct(j, "{")) {
        if (isIdent(j, "implements")) break;
        if (isPunct(j, "<")) j = skipBalanced(j, "<", ">");
        else if (isPunct(j, "(")) j = skipBalanced(j, "(", ")");
        else ++j;
      }
    }
    if (isPunct(j, "{")) {
      j = skipBalanced(j, "{", "}");
    } else {
      while (!eof(j) && !isPunct(j, ";") && !tok(j).newline_before) ++j;
      if (isPunct(j, ";")) ++j;
    }
    blankTokens(blankStart, j);
    i = j;
  }

  void parseTypeAliasDecl(size_t& i, size_t blankStart) {
    size_t j = i + 1;
    if (!isIdent(j)) {
      errorAt(j, "expected type alias name");
      return;
    }
    ++j;
    if (isPunct(j, "<")) j = skipBalanced(j, "<", ">");
    if (!isPunct(j, "=")) {
      errorAt(j, "expected '=' in type alias");
      return;
    }
    j = skipType(j + 1);
    if (isPunct(j, ";")) ++j;
    blankTokens(blankStart, j);
    i = j;
  }

  void parseDeclare(size_t& i, size_t blankStart) {
    size_t j = i + 1;
    if (isIdent(j, "global") || isIdent(j, "module") || isIdent(j, "namespace")) {
      ++j;
      if (isIdent(j, "global")) ++j;
      if (tok(j).kind == TokKind::String) ++j;
      if (isIdent(j) && !isPunct(j, "{")) ++j;
      if (isPunct(j, "{")) {
        j = skipBalanced(j, "{", "}");
        if (isPunct(j, ";")) ++j;
        blankTokens(blankStart, j);
        i = j;
        return;
      }
    }
    int paren = 0;
    int bracket = 0;
    int angle = 0;
    while (!eof(j)) {
      if (isPunct(j, ";") && paren == 0 && bracket == 0 && angle == 0) {
        ++j;
        break;
      }
      if (isPunct(j, "{" ) && paren == 0 && bracket == 0 && angle == 0) {
        j = skipBalanced(j, "{", "}");
        if (isPunct(j, ";")) ++j;
        break;
      }
      if (isPunct(j, "(")) ++paren;
      else if (isPunct(j, ")")) --paren;
      else if (isPunct(j, "[")) ++bracket;
      else if (isPunct(j, "]")) --bracket;
      else if (isPunct(j, "<")) ++angle;
      else if (isPunct(j, ">")) --angle;
      else if (paren <= 0 && bracket <= 0 && angle <= 0 && tok(j).newline_before &&
               j > i + 1) {
        break;
      }
      ++j;
    }
    blankTokens(blankStart, j);
    i = j;
  }

  void skipSpecifierList(size_t& i) {
    // i is at '{'; processes import/export specifiers, blanking inline type
    // specifiers and their neighboring comma.
    if (!isPunct(i, "{")) return;
    ++i;
    int last_comma = -1;
    while (!eof(i) && !isPunct(i, "}")) {
      if (isPunct(i, ",")) {
        last_comma = static_cast<int>(i);
        ++i;
        continue;
      }
      size_t spec_start = i;
      bool type_only = false;
      if (isIdent(i, "type") && (isIdent(i + 1) || tok(i + 1).kind == TokKind::String)) {
        // `type` followed by `as` is a value specifier named `type`; otherwise inline type.
        if (!isIdent(i + 1, "as")) {
          type_only = true;
          ++i;
        }
      }
      if (isIdent(i) || tok(i).kind == TokKind::String) {
        ++i;
        if (isIdent(i, "as")) {
          i += 2;
        }
      } else {
        errorAt(i, "unexpected token in specifier list");
        return;
      }
      if (type_only) {
        blankTokens(spec_start, i);
        if (isPunct(i, ",")) {
          blankToken(i);
          ++i;
        } else if (last_comma >= 0) {
          blankToken(static_cast<size_t>(last_comma));
        }
        last_comma = -1;
      } else {
        last_comma = -1;
        if (isPunct(i, ",")) {
          last_comma = static_cast<int>(i);
          ++i;
        }
      }
    }
    if (isPunct(i, "}")) ++i;
  }

  void skipStatementEnd(size_t& i) {
    int brace = 0;
    int paren = 0;
    int bracket = 0;
    while (!eof(i)) {
      if (isPunct(i, ";") && brace == 0 && paren == 0 && bracket == 0) {
        ++i;
        return;
      }
      if (isPunct(i, "{") && brace == 0 && paren == 0 && bracket == 0) {
        i = skipBalanced(i, "{", "}");
        continue;
      }
      if (isPunct(i, "{")) ++brace;
      else if (isPunct(i, "}")) {
        if (brace > 0) --brace;
      } else if (isPunct(i, "(")) ++paren;
      else if (isPunct(i, ")")) --paren;
      else if (isPunct(i, "[")) ++bracket;
      else if (isPunct(i, "]")) --bracket;
      if (brace == 0 && paren == 0 && bracket == 0 && tok(i).newline_before && i > 0) {
        return;
      }
      ++i;
    }
  }

  void parseImportStmt(size_t& i) {
    size_t start = i;
    ++i;
    if (isIdent(i, "type") && (isIdent(i + 1) || isPunct(i + 1, "{") ||
                               isPunct(i + 1, "*") || isPunct(i + 1, "{"))) {
      // `import type ...`
      size_t j = i + 1;
      skipStatementEnd(j);
      blankTokens(start, j);
      i = j;
      return;
    }
    if (tok(i).kind == TokKind::String) {
      ++i;
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isIdent(i)) {
      // Default binding (or `import Foo = require(...)`).
      ++i;
      if (isPunct(i, "=")) {
        errorAt(i, "import equals is not supported by type stripping");
        return;
      }
      if (isPunct(i, ",")) ++i;
    }
    if (isPunct(i, "*")) {
      ++i;
      if (isIdent(i, "as")) i += 2;
    } else if (isPunct(i, "{")) {
      skipSpecifierList(i);
    }
    if (isIdent(i, "from")) {
      ++i;
      if (tok(i).kind == TokKind::String) ++i;
    }
    if (isPunct(i, ";")) ++i;
  }

  void parseExportStmt(size_t& i) {
    size_t start = i;
    ++i;
    if (isIdent(i, "type")) {
      // `export type Foo = ...`, `export type { ... }`, `export type * from`.
      if (isPunct(i + 1, "{") || isPunct(i + 1, "*")) {
        size_t j = i + 1;
        skipStatementEnd(j);
        blankTokens(start, j);
        i = j;
        return;
      }
      if (isIdent(i + 1)) {
        size_t probe = i + 2;
        if (isPunct(probe, "<")) probe = skipBalanced(probe, "<", ">");
        if (isPunct(probe, "=")) {
          size_t j = i;
          parseTypeAliasDecl(j, start);
          i = j;
          return;
        }
      }
      // `export type { ... }` without immediate `{` handled above; fallthrough
      // treats as normal export.
    }
    if (isIdent(i, "interface") && isIdent(i + 1)) {
      parseInterfaceDecl(i, start);
      return;
    }
    if (isIdent(i, "declare")) {
      parseDeclare(i, start);
      return;
    }
    if (isIdent(i, "enum") || (isIdent(i, "const") && isIdent(i + 1, "enum"))) {
      errorAt(i, "enum is not supported by type stripping (requires code generation)");
      return;
    }
    if (isIdent(i, "namespace") && (isIdent(i + 1) || tok(i + 1).kind == TokKind::String)) {
      errorAt(i, "runtime namespace is not supported by type stripping");
      return;
    }
    if (isIdent(i, "async") && isIdent(i + 1, "function")) {
      size_t j = i + 1;
      bool async_signature = parseFunctionAt(j, true, start);
      (void)async_signature;
      i = j;
      return;
    }
    if (isIdent(i, "function")) {
      parseFunctionAt(i, true, start);
      return;
    }
    if (isIdent(i, "class")) {
      parseClass(i, false);
      return;
    }
    if (isIdent(i, "const") || isIdent(i, "let") || isIdent(i, "var")) {
      parseVarDecl(i, false);
      return;
    }
    if (isIdent(i, "default")) {
      ++i;
      if (isIdent(i, "function") || (isIdent(i, "async") && isIdent(i + 1, "function"))) {
        size_t j = isIdent(i, "async") ? i + 1 : i;
        parseFunctionAt(j, true, j);
        i = j;
      } else if (isIdent(i, "class")) {
        parseClass(i, false);
      } else {
        parseExpression(i, {";", "}"}, true);
        if (isPunct(i, ";")) ++i;
      }
      return;
    }
    if (isPunct(i, "{")) {
      skipSpecifierList(i);
      if (isIdent(i, "from")) {
        ++i;
        if (tok(i).kind == TokKind::String) ++i;
      }
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isPunct(i, "*")) {
      ++i;
      if (isIdent(i, "as")) i += 2;
      if (isIdent(i, "from")) {
        ++i;
        if (tok(i).kind == TokKind::String) ++i;
      }
      if (isPunct(i, ";")) ++i;
      return;
    }
    if (isPunct(i, "=")) {
      errorAt(i, "export assignment is not supported by type stripping");
      return;
    }
    // Unknown export form: scan to statement end without blanking.
    parseExpression(i, {";", "}"}, true);
    if (isPunct(i, ";")) ++i;
  }

  // ------------------------------------------------------------------
  // Functions, classes, parameters, expressions
  // ------------------------------------------------------------------
  bool parseFunctionAt(size_t& i, bool declaration, size_t blankStart) {
    if (!isIdent(i, "function")) {
      errorAt(i, "expected function");
      return false;
    }
    ++i;
    if (isPunct(i, "*")) ++i;
    if (isIdent(i)) ++i;  // optional name
    if (isPunct(i, "<")) {
      size_t end = skipBalanced(i, "<", ">");
      blankTokens(i, end);
      i = end;
    }
    if (!isPunct(i, "(")) {
      errorAt(i, "expected '(' in function");
      return false;
    }
    size_t open = i;
    size_t close = skipBalanced(open, "(", ")");
    parseParameterList(open, close, false);
    i = close;
    if (isPunct(i, ":")) {
      size_t start = i;
      size_t end = skipType(i + 1);
      blankTokens(start, end);
      i = end;
    }
    if (isPunct(i, "{")) {
      parseBlock(i);
      return false;
    }
    // Overload signature / ambient function without body: remove entire declaration.
    if (declaration) {
      if (isPunct(i, ";")) ++i;
      else if (!eof(i) && !tok(i).newline_before) {
        // Unexpected token: leave to caller.
      }
      blankTokens(blankStart, i);
      return true;
    }
    return false;
  }

  void parseParameterList(size_t open, size_t close, bool is_constructor,
                          std::vector<std::string>* parameter_properties = nullptr) {
    size_t i = open + 1;
    std::vector<std::string> props;
    bool has_props = false;
    while (i < close && !eof(i) && !isPunct(i, ")")) {
      if (isPunct(i, ",")) {
        ++i;
        continue;
      }
      if (isPunct(i, "@")) {
        errorAt(i, "parameter decorators are not supported by type stripping");
        return;
      }
      size_t param_start = i;
      bool parameter_property = false;
      if (is_constructor) {
        for (;;) {
          if (isIdent(i) && (tok(i).text == "public" || tok(i).text == "private" ||
                             tok(i).text == "protected" || tok(i).text == "readonly" ||
                             tok(i).text == "override")) {
            // Parameter properties require emitting `this.<name> = <name>;`.
            if (isPunct(i + 1, ",") || isPunct(i + 1, ")")) break;
            blankToken(i);
            parameter_property = true;
            ++i;
            continue;
          }
          break;
        }
      }
      if (isPunct(i, "...")) ++i;
      if (isIdent(i, "this") &&
          (isPunct(i + 1, ":") || isPunct(i + 1, ",") || isPunct(i + 1, ")") ||
           isPunct(i + 1, "?"))) {
        size_t j = i + 1;
        if (isPunct(j, "?")) ++j;
        if (isPunct(j, ":")) j = skipType(j + 1);
        blankTokens(param_start, j);
        i = j;
        if (isPunct(i, ",")) {
          blankToken(i);
          ++i;
        }
        continue;
      }
      std::string param_name;
      if (isIdent(i)) {
        if (parameter_property) param_name = std::string(tok(i).text);
        ++i;
      } else if (isPunct(i, "{") || isPunct(i, "[")) {
        const bool brace = isPunct(i, "{");
        i = skipBalanced(i, brace ? "{" : "[", brace ? "}" : "]");
        if (parameter_property) {
          errorAt(param_start, "destructured parameter properties are not supported");
          return;
        }
      } else {
        errorAt(i, "unexpected token in parameter list");
        return;
      }
      if (parameter_property) {
        if (param_name.empty()) {
          errorAt(param_start, "invalid parameter property");
          return;
        }
        has_props = true;
        props.push_back(param_name);
      }
      if (isPunct(i, "?")) {
        blankToken(i);
        ++i;
      }
      if (isPunct(i, ":")) {
        size_t start = i;
        size_t end = skipType(i + 1);
        blankTokens(start, end);
        i = end;
      }
      if (isPunct(i, "=")) {
        ++i;
        parseExpression(i, {",", ")"}, false);
      }
      if (i < close && isPunct(i, ",")) {
        ++i;
      } else if (i < close && !isPunct(i, ")")) {
        // Skip unknown token to avoid an infinite loop.
        if (error_.empty()) errorAt(i, "unexpected token in parameter list");
        return;
      }
    }
    if (has_props && parameter_properties) *parameter_properties = std::move(props);
  }

  void parseClass(size_t& i, bool is_expression) {
    (void)is_expression;
    ++i;
    if (isIdent(i) && !isIdent(i, "extends") && !isIdent(i, "implements")) ++i;
    if (isPunct(i, "<")) {
      size_t end = skipBalanced(i, "<", ">");
      blankTokens(i, end);
      i = end;
    }
    if (isIdent(i, "extends")) {
      ++i;
      while (!eof(i) && !isPunct(i, "{") && !isIdent(i, "implements")) {
        if (isPunct(i, "<")) {
          size_t end = skipBalanced(i, "<", ">");
          blankTokens(i, end);
          i = end;
        } else if (isPunct(i, "(")) {
          i = skipBalanced(i, "(", ")");
        } else {
          ++i;
        }
      }
    }
    if (isIdent(i, "implements")) {
      size_t start = i;
      ++i;
      int angle = 0;
      while (!eof(i) && !isPunct(i, "{")) {
        if (isPunct(i, "<")) ++angle;
        else if (isPunct(i, ">") && angle > 0) --angle;
        ++i;
      }
      blankTokens(start, i);
    }
    if (!isPunct(i, "{")) {
      errorAt(i, "expected '{' in class body");
      return;
    }
    parseClassBody(i);
  }

  void parseClassBody(size_t& i) {
    if (!isPunct(i, "{")) return;
    ++i;
    while (!eof(i) && !isPunct(i, "}")) {
      if (isPunct(i, ";") || isPunct(i, ",")) {
        ++i;
        continue;
      }
      if (isPunct(i, "@")) {
        errorAt(i, "decorators are not supported by type stripping");
        return;
      }
      size_t member_start = i;
      for (;;) {
        if (isIdent(i) && (tok(i).text == "public" || tok(i).text == "private" ||
                           tok(i).text == "protected" || tok(i).text == "readonly" ||
                           tok(i).text == "abstract" || tok(i).text == "override" ||
                           tok(i).text == "declare" || tok(i).text == "accessor")) {
          // Modifier only when another member token follows.
          if (!isPunct(i + 1, "(") && !isPunct(i + 1, "=") && !isPunct(i + 1, ":") &&
              !isPunct(i + 1, ";") && !isPunct(i + 1, "}") && !isPunct(i + 1, "<")) {
            blankToken(i);
            ++i;
            continue;
          }
        }
        break;
      }
      bool is_ctor = isIdent(i, "constructor");
      if (isIdent(i, "get") || isIdent(i, "set") || isIdent(i, "async")) {
        if (isIdent(i + 1) || tok(i + 1).kind == TokKind::String ||
            isPunct(i + 1, "[") || isPunct(i + 1, "*")) {
          ++i;
        }
      }
      if (isPunct(i, "*")) ++i;
      if (isPunct(i, "#") && isIdent(i + 1)) {
        i += 2;
      } else if (isIdent(i)) {
        ++i;
      } else if (tok(i).kind == TokKind::String || tok(i).kind == TokKind::Number) {
        ++i;
      } else if (isPunct(i, "[")) {
        i = skipBalanced(i, "[", "]");
      } else {
        errorAt(i, "unexpected token in class body");
        return;
      }
      if (isPunct(i, "?") || isPunct(i, "!")) {
        blankToken(i);
        ++i;
      }
      if (isPunct(i, "<")) {
        size_t end = skipBalanced(i, "<", ">");
        blankTokens(i, end);
        i = end;
      }
      if (isPunct(i, "(")) {
        size_t open = i;
        size_t close = skipBalanced(open, "(", ")");
        std::vector<std::string> ctor_props;
        parseParameterList(open, close, is_ctor, is_ctor ? &ctor_props : nullptr);
        i = close;
        if (isPunct(i, ":")) {
          size_t start = i;
          size_t end = skipType(i + 1);
          blankTokens(start, end);
          i = end;
        }
        if (isPunct(i, "{")) {
          const size_t body_offset = tok(i).end;
          parseBlock(i);
          if (!ctor_props.empty()) {
            std::string assignments;
            for (const std::string& prop : ctor_props) {
              assignments += "this." + prop + "=" + prop + ";";
            }
            insertions_.push_back({body_offset, assignments});
          }
        } else {
          // Abstract/overload method signature without body: remove it.
          if (isPunct(i, ";")) ++i;
          blankTokens(member_start, i);
        }
        continue;
      }
      if (isPunct(i, ":")) {
        size_t start = i;
        size_t end = skipType(i + 1);
        blankTokens(start, end);
        i = end;
      }
      if (isPunct(i, "=")) {
        ++i;
        parseExpression(i, {";", "}"}, true);
      }
      if (isPunct(i, ";")) ++i;
    }
    if (isPunct(i, "}")) ++i;
  }

  void parseObjectLiteral(size_t& i) {
    if (!isPunct(i, "{")) return;
    ++i;
    while (!eof(i) && !isPunct(i, "}")) {
      if (isPunct(i, ",")) {
        ++i;
        continue;
      }
      if (isPunct(i, "...")) {
        ++i;
        parseExpression(i, {",", "}"}, false);
        continue;
      }
      if (isPunct(i, "@")) {
        errorAt(i, "decorators are not supported by type stripping");
        return;
      }
      if (isIdent(i, "get") || isIdent(i, "set") || isIdent(i, "async")) {
        if (isIdent(i + 1) || tok(i + 1).kind == TokKind::String ||
            isPunct(i + 1, "[") || isPunct(i + 1, "*")) {
          ++i;
        }
      }
      if (isPunct(i, "*")) ++i;
      if (isPunct(i, "[")) {
        i = skipBalanced(i, "[", "]");
      } else if (isIdent(i) || tok(i).kind == TokKind::String ||
                 tok(i).kind == TokKind::Number) {
        ++i;
      } else {
        errorAt(i, "unexpected token in object literal");
        return;
      }
      if (isPunct(i, "<")) {
        size_t end = skipBalanced(i, "<", ">");
        blankTokens(i, end);
        i = end;
      }
      if (isPunct(i, "(")) {
        size_t open = i;
        size_t close = skipBalanced(open, "(", ")");
        parseParameterList(open, close, false);
        i = close;
        if (isPunct(i, ":")) {
          size_t start = i;
          size_t end = skipType(i + 1);
          blankTokens(start, end);
          i = end;
        }
        if (isPunct(i, "{")) parseBlock(i);
        continue;
      }
      if (isPunct(i, ":")) {
        ++i;
        parseExpression(i, {",", "}"}, false);
      } else if (isPunct(i, "=")) {
        ++i;
        parseExpression(i, {",", "}"}, false);
      }
      if (isPunct(i, ",")) ++i;
    }
    if (isPunct(i, "}")) ++i;
  }

  void parseArrayLiteral(size_t& i) {
    if (!isPunct(i, "[")) return;
    ++i;
    while (!eof(i) && !isPunct(i, "]")) {
      if (isPunct(i, ",")) {
        ++i;
        continue;
      }
      if (isPunct(i, "...")) ++i;
      parseExpression(i, {",", "]"}, false);
      if (isPunct(i, ",")) ++i;
    }
    if (isPunct(i, "]")) ++i;
  }

  bool isTypeArgsCandidate(size_t open, size_t& close_out) {
    // Try to skip a balanced `<...>` and check that the content looks like type
    // arguments and that the following token can follow an expression.
    size_t start = open;
    int depth = 0;
    int braceDepth = 0;
    int parenDepth = 0;
    int bracketDepth = 0;
    size_t i = open;
    for (; i < size(); ++i) {
      if (isTok(i, "<")) ++depth;
      else if (isTok(i, ">")) {
        --depth;
        if (depth == 0 && braceDepth == 0 && parenDepth == 0 && bracketDepth == 0) break;
      } else if (tok(i).kind == TokKind::Punct && !tok(i).text.empty() &&
                 tok(i).text.find_first_not_of(">") == std::string::npos) {
        depth -= static_cast<int>(tok(i).text.size());
        if (depth <= 0 && braceDepth == 0 && parenDepth == 0 && bracketDepth == 0) break;
        if (depth < 0) return false;
      } else if (eof(i)) {
        return false;
      } else if (isTok(i, "{")) {
        ++braceDepth;
      } else if (isTok(i, "}")) {
        if (braceDepth > 0) --braceDepth;
        else return false;
      } else if (isTok(i, "(")) {
        ++parenDepth;
      } else if (isTok(i, ")")) {
        if (parenDepth > 0) --parenDepth;
        else return false;
      } else if (isTok(i, "[")) {
        ++bracketDepth;
      } else if (isTok(i, "]")) {
        if (bracketDepth > 0) --bracketDepth;
        else return false;
      } else if (isTok(i, ";")) {
        if (braceDepth == 0 && parenDepth == 0 && bracketDepth == 0) return false;
      } else if (braceDepth == 0 && parenDepth == 0 && bracketDepth == 0) {
        if (isTok(i, "&&") || isTok(i, "||") || isTok(i, "===") ||
            isTok(i, "!==") || isTok(i, "==") || isTok(i, "!=") ||
            isTok(i, "=") || isTok(i, "++") || isTok(i, "--")) {
          return false;
        }
      }
      if (i - start > 512) return false;
    }
    const bool close_token = i < size() && (isTok(i, ">") ||
        (tok(i).kind == TokKind::Punct && !tok(i).text.empty() &&
         tok(i).text.find_first_not_of(">") == std::string::npos));
    if (!close_token || i == open + 1) return false;
    size_t after = i + 1;
    const Token& next = tok(after);
    if (next.kind == TokKind::Eof) {
      close_out = after;
      return true;
    }
    if (next.kind == TokKind::Punct) {
      static const char* const allowed[] = {
          "(", ")", "[", "]", "{", "}", ".", "?.", ",", ";", ":", "?", "=", "=>",
          "+", "-", "*", "/", "%", "**", "==", "===", "!=", "!==", "<", ">",
          "&&", "||", "??", "&", "|", "^", "!"};
      for (const char* a : allowed) {
        if (next.text == a) {
          close_out = after;
          return true;
        }
      }
      return false;
    }
    if (next.kind == TokKind::Ident) {
      static const char* const allowed[] = {"in", "of", "instanceof", "as", "satisfies"};
      for (const char* a : allowed) {
        if (next.text == a) {
          close_out = after;
          return true;
        }
      }
      return false;
    }
    close_out = after;
    return true;
  }

  bool tryParseArrow(size_t& i) {
    const std::string saved_error = error_;
    size_t j = i;
    bool has_async = false;
    if (isIdent(j, "async") && !tok(j + 1).newline_before &&
        (isPunct(j + 1, "(") || isPunct(j + 1, "<") || isIdent(j + 1))) {
      has_async = true;
      ++j;
    }
    if (isIdent(j, "function") || isIdent(j, "class")) return false;
    size_t type_params_start = j, type_params_end = j;
    if (isPunct(j, "<")) {
      type_params_start = j;
      type_params_end = findBalancedNoError(j, "<", ">");
      if (type_params_end >= size()) {
        error_ = saved_error;
        return false;
      }
      j = type_params_end;
    }
    size_t params_open = j;
    bool parenthesized = false;
    size_t params_close = j;
    if (isPunct(j, "(")) {
      parenthesized = true;
      params_close = findBalancedNoError(j, "(", ")");
      if (params_close >= size()) {
        error_ = saved_error;
        return false;
      }
      j = params_close;
    } else if (isIdent(j)) {
      ++j;
      if (isPunct(j, "?")) ++j;
      if (isPunct(j, ":")) j = skipType(j + 1);
    } else {
      error_ = saved_error;
      return false;
    }
    size_t return_start = j, return_end = j;
    if (isPunct(j, ":")) {
      return_start = j;
      return_end = skipType(j + 1);
      if (return_end == j + 1 || !error_.empty()) {
        error_ = saved_error;
        return false;
      }
      j = return_end;
    }
    if (!isPunct(j, "=>")) {
      error_ = saved_error;
      return false;
    }
    // Commit arrow. If a multiline return type leaves a line break before
    // `=>` (invalid for arrow functions), move the closing `)` next to `=>`
    // by blanking the original one and inserting it at the arrow position.
    if (parenthesized && return_end > return_start) {
      bool has_newline = false;
      const size_t ns = tok(params_close - 1).end;
      const size_t ne = tok(j).start;
      for (size_t k = ns; k < ne && k < src_.size(); ++k) {
        if (src_[k] == '\n' || src_[k] == '\r') { has_newline = true; break; }
      }
      if (has_newline) {
        blankToken(params_close - 1);
        insertions_.push_back({tok(j).start, ")"});
      }
    }
    if (type_params_end > type_params_start) blankTokens(type_params_start, type_params_end);
    if (return_end > return_start) blankTokens(return_start, return_end);
    if (parenthesized) {
      parseParameterList(params_open, params_close, false);
    } else {
      // single identifier parameter; strip optional annotation / `?`
      size_t p = has_async ? i + 1 : i;
      ++p;
      if (isPunct(p, "?")) {
        blankToken(p);
        ++p;
      }
      if (isPunct(p, ":")) {
        size_t end = skipType(p + 1);
        blankTokens(p, end);
        p = end;
      }
    }
    i = j + 1;  // after =>
    if (isPunct(i, "{")) {
      parseBlock(i);
    } else {
      parseExpression(i, {";", "}", ",", ")", "]", ":"}, true);
    }
    return true;
  }

  void parseExpression(size_t& i, std::initializer_list<std::string_view> stops,
                       bool newline_terminates) {
    bool expect_operand = true;
    const Token* previous = nullptr;
    while (!eof(i)) {
      const Token& t = tok(i);
      bool stopped = false;
      for (std::string_view s : stops) {
        if (t.text == s) {
          stopped = true;
          break;
        }
      }
      if (stopped) break;
      if (newline_terminates && t.newline_before && previous && canEndExpression(*previous) &&
          !startsStatementContinuation(i)) {
        break;
      }
      if (isPunct(i, ";") || (isPunct(i, "}") && expect_operand == false)) {
        // Statement boundary unless explicitly in stops.
        bool is_stop = false;
        for (std::string_view s : stops) {
          if (t.text == s) is_stop = true;
        }
        if (!is_stop && (isPunct(i, ";") || isPunct(i, "}"))) break;
      }
      if (isIdent(i, "function")) {
        size_t start = i;
        size_t j = i;
        parseFunctionAt(j, false, start);
        i = j;
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isIdent(i, "class")) {
        parseClass(i, true);
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isPunct(i, "(")) {
        if (tryParseArrow(i)) {
          previous = &tok(i - 1);
          expect_operand = false;
          continue;
        }
        ++i;
        parseExpression(i, {")"}, false);
        if (isPunct(i, ")")) ++i;
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isPunct(i, "{")) {
        parseObjectLiteral(i);
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isPunct(i, "[")) {
        parseArrayLiteral(i);
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isIdent(i) && expect_operand) {
        if (tryParseArrow(i)) {
          previous = &tok(i - 1);
          expect_operand = false;
          continue;
        }
      }
      if (isIdent(i, "async") || (isPunct(i, "<") && expect_operand)) {
        if (tryParseArrow(i)) {
          previous = &tok(i - 1);
          expect_operand = false;
          continue;
        }
      }
      if (isPunct(i, "<")) {
        if (expect_operand) {
          // Type assertion `<Type>expr` (JSX is unsupported).
          const std::string saved_error = error_;
          size_t j = skipType(i + 1);
          if (j > i + 1 && isPunct(j, ">") && error_.empty()) {
            blankTokens(i, j + 1);
            i = j + 1;
            previous = nullptr;
            expect_operand = true;
            continue;
          }
          if (!error_.empty() && saved_error.empty()) {
            // Not a type assertion; let the expression parser treat `<` as an operator.
            error_ = saved_error;
          } else if (!error_.empty()) {
            return;
          }
        } else if (previous && previous->end == t.start) {
          size_t close = i;
          if (isTypeArgsCandidate(i, close)) {
            blankTokens(i, close);
            i = close;
            previous = &tok(i - 1);
            expect_operand = false;
            continue;
          }
        }
        ++i;
        previous = &tok(i - 1);
        expect_operand = true;
        continue;
      }
      if (isIdent(i, "as") || isIdent(i, "satisfies")) {
        if (!expect_operand && previous && canEndExpression(*previous)) {
          const Token* expr_prev = previous;
          size_t end = skipType(i + 1);
          if (!error_.empty()) return;
          blankTokens(i, end);
          i = end;
          previous = expr_prev;
          expect_operand = false;
          continue;
        }
        ++i;
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isPunct(i, "!")) {
        bool strip = false;
        if (!expect_operand && previous && previous->end == t.start &&
            canEndExpression(*previous)) {
          const Token& next = tok(i + 1);
          bool next_expr_start = next.kind == TokKind::Ident || next.kind == TokKind::Number ||
                                 next.kind == TokKind::String || next.kind == TokKind::Template ||
                                 next.kind == TokKind::Regex || isPunct(i + 1, "{");
          if (tok(i + 1).newline_before || eof(i + 1) || !next_expr_start ||
              isIdent(i + 1, "instanceof") || isIdent(i + 1, "in") ||
              isIdent(i + 1, "as") || isIdent(i + 1, "satisfies")) {
            strip = true;
          }
          if (isPunct(i + 1, "(") || isPunct(i + 1, "[")) strip = true;
        }
        const Token* prev_before = previous;
        if (strip) blankToken(i);
        ++i;
        previous = strip ? prev_before : &tok(i - 1);
        expect_operand = !strip;
        continue;
      }
      if (isPunct(i, "=>")) {
        ++i;
        if (isPunct(i, "{")) parseBlock(i);
        else parseExpression(i, stops, newline_terminates);
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isPunct(i, "@")) {
        errorAt(i, "decorators are not supported by type stripping");
        return;
      }
      // Default token consumption.
      if (t.kind == TokKind::Ident) {
        bool operand_start = expect_operand;
        std::string_view text = t.text;
        if (text == "return" || text == "throw" || text == "case" || text == "delete" ||
            text == "void" || text == "typeof" || text == "new" || text == "in" ||
            text == "of" || text == "instanceof" || text == "yield" || text == "await" ||
            text == "else" || text == "do" || text == "extends" || text == "as" ||
            text == "satisfies" || text == "keyof" || text == "infer") {
          expect_operand = true;
        } else {
          expect_operand = false;
        }
        (void)operand_start;
        ++i;
        previous = &tok(i - 1);
        continue;
      }
      if (t.kind == TokKind::Number || t.kind == TokKind::String ||
          t.kind == TokKind::Template || t.kind == TokKind::Regex) {
        ++i;
        previous = &tok(i - 1);
        expect_operand = false;
        continue;
      }
      if (isPunct(i, ")") || isPunct(i, "]")) {
        // Closing delimiters are normally handled by the caller's stop list.
        break;
      }
      if (isPunct(i, ".") || isPunct(i, "?.")) {
        ++i;
        if (isIdent(i)) {
          ++i;
          previous = &tok(i - 1);
          expect_operand = false;
        } else {
          previous = &tok(i - 1);
        }
        continue;
      }
      ++i;
      previous = &tok(i - 1);
      expect_operand = true;
    }
  }

  const std::string& src_;
  std::vector<Token> tokens_;
  std::vector<Range> ranges_;
  std::vector<std::pair<size_t, std::string>> insertions_;
  std::string error_;
};

}  // namespace

std::optional<std::string> strip(const std::string& source, std::string& diagnostics);

namespace {

size_t skipRegexRaw(const std::string& text, size_t j, size_t n) {
  ++j;  // opening /
  bool in_class = false;
  while (j < n) {
    char c = text[j++];
    if (c == '\\') { if (j < n) ++j; }
    else if (c == '[') in_class = true;
    else if (c == ']') in_class = false;
    else if (c == '/' && !in_class) break;
    else if (c == '\n' || c == '\r') break;
  }
  while (j < n && std::isalpha(static_cast<unsigned char>(text[j]))) ++j;
  return j;
}

size_t skipNestedTemplate(const std::string& text, size_t i, bool& ok) {
  // i points at opening backtick
  size_t n = text.size();
  ++i;
  while (i < n) {
    char c = text[i];
    if (c == '\\') { i += (i + 1 < n) ? 2 : 1; continue; }
    if (c == '`') return i + 1;
    if (c == '$' && i + 1 < n && text[i + 1] == '{') {
      size_t j = i + 2;
      int depth = 1;
      char prev = '\0';
      while (j < n && depth > 0) {
        char d = text[j];
        if (d == ' ' || d == '\t' || d == '\r' || d == '\n') {
          ++j;
        } else if (d == '\'' || d == '"') {
          char q = d; ++j;
          while (j < n) { if (text[j] == '\\') { j += 2; continue; } if (text[j] == q) { ++j; break; } ++j; }
          prev = q;
        } else if (d == '`') {
          bool innerOk = true;
          j = skipNestedTemplate(text, j, innerOk);
          if (!innerOk) { ok = false; return j; }
          prev = '`';
        } else if (d == '/' && j + 1 < n && text[j + 1] == '/') {
          j += 2; while (j < n && text[j] != '\n') ++j;
        } else if (d == '/' && j + 1 < n && text[j + 1] == '*') {
          j += 2; while (j + 1 < n && !(text[j] == '*' && text[j + 1] == '/')) ++j; if (j + 1 < n) j += 2;
        } else if (d == '/' && regex_allowed_after(prev)) {
          j = skipRegexRaw(text, j, n);
          prev = '/';
        } else if (d == '{') { ++depth; ++j; prev = '{'; }
        else if (d == '}') { --depth; ++j; prev = '}'; }
        else { prev = d; ++j; }
      }
      if (depth != 0) { ok = false; return j; }
      i = j; continue;
    }
    ++i;
  }
  ok = false;
  return n;
}

std::string preprocessTemplateExpressions(const std::string& source, std::string& error) {
  std::string out = source;
  std::vector<Token> tokens = Lexer(source).run();
  for (const Token& tok : tokens) {
    if (tok.kind != TokKind::Template) continue;
    const size_t start = tok.start;
    const size_t end = tok.end;
    std::string raw = source.substr(start, end - start);
    if (raw.size() < 2 || raw.front() != '`') continue;
    size_t i = 1;
    const size_t limit = raw.size();
    while (i < limit) {
      char c = raw[i];
      if (c == '\\') { i += (i + 1 < limit) ? 2 : 1; continue; }
      if (c == '`' && i == limit - 1) break;
      if (c == '$' && i + 1 < limit && raw[i + 1] == '{') {
        size_t exprStart = i + 2;
        size_t j = exprStart;
        int depth = 1;
        char prev = '\0';
        while (j < limit && depth > 0) {
          char d = raw[j];
          if (d == ' ' || d == '\t' || d == '\r' || d == '\n') {
            ++j;
          } else if (d == '\'' || d == '"') {
            char q = d; ++j;
            while (j < limit) { if (raw[j] == '\\') { j += 2; continue; } if (raw[j] == q) { ++j; break; } ++j; }
            prev = q;
          } else if (d == '`') {
            bool ok = true;
            j = skipNestedTemplate(raw, j, ok);
            if (!ok) { if (error.empty()) error = "unterminated template expression"; return source; }
            prev = '`';
          } else if (d == '/' && j + 1 < limit && raw[j + 1] == '/') {
            j += 2; while (j < limit && raw[j] != '\n') ++j;
          } else if (d == '/' && j + 1 < limit && raw[j + 1] == '*') {
            j += 2; while (j + 1 < limit && !(raw[j] == '*' && raw[j + 1] == '/')) ++j; if (j + 1 < limit) j += 2;
          } else if (d == '/' && regex_allowed_after(prev)) {
            j = skipRegexRaw(raw, j, limit);
            prev = '/';
          } else if (d == '{') { ++depth; ++j; prev = '{'; }
          else if (d == '}') { --depth; ++j; prev = '}'; }
          else { prev = d; ++j; }
        }
        if (depth != 0) {
          if (error.empty()) error = "unterminated template expression";
          return source;
        }
        std::string expr = raw.substr(exprStart, j - 1 - exprStart);
        std::string exprError;
        auto stripped = strip(expr, exprError);
        if (!stripped.has_value()) {
          if (error.empty()) error = exprError;
          return source;
        }
        if (stripped->size() != expr.size()) {
          if (error.empty()) error = "template expression stripping changed length";
          return source;
        }
        for (size_t k = 0; k < expr.size(); ++k) raw[exprStart + k] = (*stripped)[k];
        i = j;
        continue;
      }
      ++i;
    }
    for (size_t k = 0; k < raw.size(); ++k) out[start + k] = raw[k];
  }
  return out;
}

}  // namespace

StripResult strip(const std::string& source) {
  std::string preError;
  std::string processed = preprocessTemplateExpressions(source, preError);
  if (!preError.empty()) {
    StripResult result;
    result.ok = false;
    result.diagnostics = preError;
    return result;
  }
  Stripper stripper(processed);
  return stripper.run();
}

std::optional<std::string> strip(const std::string& source, std::string& diagnostics) {
  StripResult result = strip(source);
  if (!result.ok) {
    diagnostics = result.diagnostics;
    return std::nullopt;
  }
  diagnostics.clear();
  return std::move(result.code);
}

}  // namespace pi::ts_strip
