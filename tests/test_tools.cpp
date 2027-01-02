#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "pi/agent/cancel.hpp"
#include "pi/ai/image.hpp"
#include "pi/tools/tools.hpp"
#include "test_compat.hpp"

using namespace pi::tools;
using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolExecutionContext;
using pi::agent::ToolResult;
using pi::ai::ContentBlock;
using pi::ai::ContentType;
using pi::ai::Json;
namespace fs = std::filesystem;

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": "     \
                << #cond << "\n";                                                \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

#define CHECK_EQ(a, b)                                                           \
  do {                                                                           \
    auto _a = (a);                                                               \
    auto _b = (b);                                                               \
    if (!(_a == _b)) {                                                           \
      std::cerr << "CHECK_EQ failed at " << __FILE__ << ":" << __LINE__ << ": "  \
                << #a << " == " << #b << "\n";                                   \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

#define CHECK_CONTAINS(haystack, needle)                                         \
  do {                                                                           \
    const std::string _h = (haystack);                                           \
    const std::string _n = (needle);                                             \
    if (_h.find(_n) == std::string::npos) {                                      \
      std::cerr << "CHECK_CONTAINS failed at " << __FILE__ << ":" << __LINE__     \
                << ": missing [" << _n << "] in:\n" << _h << "\n";              \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

#define CHECK_NOT_CONTAINS(haystack, needle)                                     \
  do {                                                                           \
    const std::string _h = (haystack);                                           \
    const std::string _n = (needle);                                             \
    if (_h.find(_n) != std::string::npos) {                                      \
      std::cerr << "CHECK_NOT_CONTAINS failed at " << __FILE__ << ":" << __LINE__\
                << ": unexpected [" << _n << "]\n";                             \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

struct TempDir {
  fs::path path;
  TempDir() {
    static std::atomic<uint64_t> counter{0};
    path = fs::temp_directory_path() /
           ("pi-cpp-tools-test-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
            std::to_string(++counter));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string textOf(const ToolResult& result) {
  if (result.content.empty()) return "";
  return result.content[0].text;
}

void writeRaw(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string readRaw(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

template <typename Fn>
std::string expectThrow(Fn&& fn) {
  try {
    fn();
  } catch (const std::exception& error) {
    return error.what();
  }
  std::cerr << "expected exception was not thrown\n";
  ++failures;
  return "";
}

void testTruncateAndFormat() {
  CHECK_EQ(formatSize(512), std::string("512B"));
  CHECK_EQ(formatSize(1536), std::string("1.5KB"));
  CHECK_EQ(formatSize(2 * 1024 * 1024), std::string("2.0MB"));

  auto head = truncateHead("a\nb\nc", 2, 1024);
  CHECK(head.truncated);
  CHECK_EQ(head.content, std::string("a\nb"));
  CHECK_EQ(head.truncatedBy, std::string("lines"));
  CHECK_EQ(head.totalLines, static_cast<int64_t>(3));

  auto tail = truncateTail("a\nb\nc", 2, 1024);
  CHECK(tail.truncated);
  CHECK_EQ(tail.content, std::string("b\nc"));
  CHECK_EQ(tail.truncatedBy, std::string("lines"));

  auto bytes = truncateHead("abcdef", 10, 3);
  CHECK(bytes.truncated);
  CHECK(bytes.firstLineExceedsLimit);
  CHECK_EQ(bytes.content, std::string(""));
  CHECK_EQ(bytes.truncatedBy, std::string("bytes"));
}

void testBashResolution() {
  TempDir temp;
  fs::path fakeBash = temp.path / "fakebash";
  writeRaw(fakeBash, "#!/bin/sh\nexit 0\n");
#ifndef _WIN32
  fs::permissions(fakeBash, fs::perms::owner_all);
#endif

  BashOptions configured;
  configured.cwd = temp.path;
  configured.configuredPath = fakeBash.string();
  configured.useEnvironment = false;
  configured.enableSystemProbes = false;
  configured.windows = false;
  auto resolved = resolveBash(configured);
  CHECK(resolved.found);
  CHECK_EQ(resolved.source, std::string("config"));
  CHECK_EQ(resolved.executable, fakeBash.string());

  BashOptions viaEnv;
  viaEnv.cwd = temp.path;
  viaEnv.envPath = fakeBash.string();
  viaEnv.useEnvironment = false;
  viaEnv.enableSystemProbes = false;
  viaEnv.windows = false;
  auto envResolved = resolveBash(viaEnv);
  CHECK(envResolved.found);
  CHECK_EQ(envResolved.source, std::string("env"));

  fs::path pathDir = temp.path / "bin";
  fs::create_directories(pathDir);
  fs::path pathBash = pathDir / "bash";
  writeRaw(pathBash, "#!/bin/sh\nexit 0\n");
#ifndef _WIN32
  fs::permissions(pathBash, fs::perms::owner_all);
#endif
  BashOptions viaPath;
  viaPath.cwd = temp.path;
  viaPath.useEnvironment = false;
  viaPath.enableSystemProbes = false;
  viaPath.windows = false;
  viaPath.pathEnv = pathDir.string();
  auto pathResolved = resolveBash(viaPath);
  CHECK(pathResolved.found);
  CHECK_EQ(pathResolved.source, std::string("path"));
  CHECK_EQ(pathResolved.executable, pathBash.string());

  BashOptions missing;
  missing.cwd = temp.path;
  missing.useEnvironment = false;
  missing.enableSystemProbes = false;
  missing.windows = false;
  auto missingResolved = resolveBash(missing);
  CHECK(!missingResolved.found);
  CHECK_CONTAINS(missingResolved.error, "bash.path");
  CHECK_CONTAINS(missingResolved.error, "PI_CPP_BASH");
  CHECK_CONTAINS(missingResolved.error, "WSL");
  CHECK_CONTAINS(missingResolved.error, "Git Bash");

  BashOptions badConfigured;
  badConfigured.cwd = temp.path;
  badConfigured.configuredPath = (temp.path / "does-not-exist").string();
  badConfigured.useEnvironment = false;
  badConfigured.enableSystemProbes = false;
  badConfigured.windows = false;
  auto badResolved = resolveBash(badConfigured);
  CHECK(!badResolved.found);
  CHECK_CONTAINS(badResolved.error, "configured bash.path");

  BashOptions winOptions;
  winOptions.windows = true;
  winOptions.useEnvironment = false;
  winOptions.enableSystemProbes = false;
  auto bashTool = createBashTool(winOptions);
  CHECK_CONTAINS(bashTool->description(), "POSIX shell semantics");
  CHECK_CONTAINS(bashTool->description(), "WSL");
  CHECK_CONTAINS(bashTool->description(), "Git Bash");
}

void testReadWriteEdit() {
  TempDir temp;
  auto writeTool = createWriteTool(temp.path);
  auto readTool = createReadTool(temp.path);
  auto editTool = createEditTool(temp.path);
  CancelToken token;

  Json writeArgs = Json::parse(R"({"path":"sub/dir/a.txt","content":"line1\nline2\nline3\n"})");
  auto writeResult = writeTool->execute("c1", writeArgs, token, {});
  CHECK_EQ(textOf(writeResult), std::string("Successfully wrote to sub/dir/a.txt"));
  CHECK_EQ(readRaw(temp.path / "sub/dir/a.txt"), std::string("line1\nline2\nline3\n"));

  auto readText = textOf(readTool->execute("c2", Json::parse(R"({"path":"sub/dir/a.txt"})"), token, {}));
  CHECK_EQ(readText, std::string("line1\nline2\nline3\n"));

  auto readRange = textOf(readTool->execute(
      "c3", Json::parse(R"({"path":"sub/dir/a.txt","offset":2,"limit":1})"), token, {}));
  CHECK_CONTAINS(readRange, "line2");
  CHECK_CONTAINS(readRange, "more lines in file. Use offset=3 to continue.");

  auto offsetError = expectThrow([&]() {
    readTool->execute("c4", Json::parse(R"({"path":"sub/dir/a.txt","offset":10})"), token, {});
  });
  CHECK_CONTAINS(offsetError, "beyond end of file");

  auto missingError = expectThrow([&]() {
    readTool->execute("c5", Json::parse(R"({"path":"missing.txt"})"), token, {});
  });
  CHECK_CONTAINS(missingError, "No such file");

  std::string big;
  for (int i = 0; i < 2100; ++i) big += "L" + std::to_string(i) + "\n";
  writeRaw(temp.path / "big.txt", big);
  auto bigResult = readTool->execute("c6", Json::parse(R"({"path":"big.txt"})"), token, {});
  auto bigText = textOf(bigResult);
  CHECK_CONTAINS(bigText, "[Showing lines 1-2000 of 2101. Use offset=2001 to continue.]");
  CHECK(bigResult.details.find("truncation") != nullptr);

  const std::string tinyPngBase64 =
      "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACAQMAAABIeJ9nAAAAIGNIUk0AAHomAACAhAAA+gAAAIDoAAB1MAAA6mAAADqYAAAXcJy6UTwAAAAGUExURf8AAP///0EdNBEAAAABYktHRAH/Ai3eAAAAB3RJTUUH6gEOADM5Ddoh/wAAAAxJREFUCNdjYGBgAAAABAABJzQnCgAAACV0RVh0ZGF0ZTpjcmVhdGUAMjAyNi0wMS0xNFQwMDo1MTo1NyswMDowMOnKzHgAAAAldEVYdGRhdGU6bW9kaWZ5ADIwMjYtMDEtMTRUMDA6NTE6NTcrMDA6MDCYl3TEAAAAKHRFWHRkYXRlOnRpbWVzdGFtcAAyMDI2LTAxLTE0VDAwOjUxOjU3KzAwOjAwz4JVGwAAAABJRU5ErkJggg==";
  std::string png;
  CHECK(pi::ai::imageBase64Decode(tinyPngBase64, &png));
  writeRaw(temp.path / "pic.png", png);
  auto imageResult = readTool->execute("c7", Json::parse(R"({"path":"pic.png"})"), token, {});
  CHECK_EQ(imageResult.content.size(), static_cast<size_t>(2));
  if (imageResult.content.size() == 2) {
    CHECK_CONTAINS(imageResult.content[0].text, "Read image file pic.png [image/png]");
    CHECK_EQ(imageResult.content[1].type, ContentType::Image);
    CHECK_EQ(imageResult.content[1].mimeType, std::string("image/png"));
    CHECK(!imageResult.content[1].imageData.empty());
  }

  // Edit: single replacement.
  writeRaw(temp.path / "edit.txt", "one\ntwo\nthree\n");
  auto editResult = editTool->execute(
      "e1", Json::parse(R"({"path":"edit.txt","edits":[{"oldText":"two","newText":"TWO"}]})"),
      token, {});
  CHECK_EQ(textOf(editResult), std::string("Successfully replaced 1 block(s) in edit.txt."));
  CHECK_EQ(readRaw(temp.path / "edit.txt"), std::string("one\nTWO\nthree\n"));

  // Multi disjoint edits applied against original.
  editTool->execute(
      "e2", Json::parse(R"({"path":"edit.txt","edits":[{"oldText":"one","newText":"1"},{"oldText":"three","newText":"3"}]})"),
      token, {});
  CHECK_EQ(readRaw(temp.path / "edit.txt"), std::string("1\nTWO\n3\n"));

  // Legacy top-level oldText/newText.
  editTool->execute("e3", Json::parse(R"({"path":"edit.txt","oldText":"TWO","newText":"2"})"), token, {});
  CHECK_EQ(readRaw(temp.path / "edit.txt"), std::string("1\n2\n3\n"));

  // Edits provided as a JSON string.
  editTool->execute("e4", Json::parse(R"({"path":"edit.txt","edits":"[{\"oldText\":\"2\",\"newText\":\"two\"}]"})"), token, {});
  CHECK_EQ(readRaw(temp.path / "edit.txt"), std::string("1\ntwo\n3\n"));

  auto duplicateError = expectThrow([&]() {
    writeRaw(temp.path / "dup.txt", "x x");
    editTool->execute("e5", Json::parse(R"({"path":"dup.txt","edits":[{"oldText":"x","newText":"y"}]})"), token, {});
  });
  CHECK_CONTAINS(duplicateError, "occurrences");

  auto overlapError = expectThrow([&]() {
    writeRaw(temp.path / "overlap.txt", "abcdef");
    editTool->execute("e6", Json::parse(R"({"path":"overlap.txt","edits":[{"oldText":"abc","newText":"X"},{"oldText":"cde","newText":"Y"}]})"), token, {});
  });
  CHECK_CONTAINS(overlapError, "overlap");

  auto notFoundError = expectThrow([&]() {
    editTool->execute("e7", Json::parse(R"({"path":"edit.txt","edits":[{"oldText":"zzz","newText":"y"}]})"), token, {});
  });
  CHECK_CONTAINS(notFoundError, "Could not find the exact text");

  auto noChangeError = expectThrow([&]() {
    editTool->execute("e8", Json::parse(R"({"path":"edit.txt","edits":[{"oldText":"two","newText":"two"}]})"), token, {});
  });
  CHECK_CONTAINS(noChangeError, "No changes made");

  auto emptyError = expectThrow([&]() {
    editTool->execute("e9", Json::parse(R"({"path":"edit.txt","edits":[]})"), token, {});
  });
  CHECK_CONTAINS(emptyError, "at least one replacement");

  auto emptyOldError = expectThrow([&]() {
    editTool->execute("e10", Json::parse(R"({"path":"edit.txt","edits":[{"oldText":"","newText":"x"}]})"), token, {});
  });
  CHECK_CONTAINS(emptyOldError, "oldText must not be empty");

  // BOM and CRLF preservation.
  writeRaw(temp.path / "crlf.txt", std::string("\xEF\xBB\xBF") + "a\r\nb\r\n");
  auto crlfEdit = editTool->execute(
      "e11", Json::parse(R"({"path":"crlf.txt","edits":[{"oldText":"b","newText":"B"}]})"),
      token, {});
  CHECK_EQ(readRaw(temp.path / "crlf.txt"), std::string("\xEF\xBB\xBF") + "a\r\nB\r\n");
  CHECK(crlfEdit.details.find("diff") != nullptr);
  CHECK(crlfEdit.details.find("patch") != nullptr);
  CHECK(crlfEdit.details.find("firstChangedLine") != nullptr);

  // Diff details and unified patch.
  writeRaw(temp.path / "diff.txt", "alpha\nbeta\ngamma\n");
  auto diffEdit = editTool->execute(
      "e12", Json::parse(R"({"path":"diff.txt","edits":[{"oldText":"beta","newText":"BETA"}]})"),
      token, {});
  const Json* diffValue = diffEdit.details.find("diff");
  const Json* patchValue = diffEdit.details.find("patch");
  CHECK(diffValue && diffValue->isString());
  CHECK(patchValue && patchValue->isString());
  if (diffValue) {
    CHECK_CONTAINS(diffValue->asString(), "-2 beta");
    CHECK_CONTAINS(diffValue->asString(), "+2 BETA");
  }
  if (patchValue) {
    CHECK_CONTAINS(patchValue->asString(), "--- diff.txt");
    CHECK_CONTAINS(patchValue->asString(), "+++ diff.txt");
    CHECK_CONTAINS(patchValue->asString(), "@@ -1,3 +1,3 @@");
    CHECK_CONTAINS(patchValue->asString(), "-beta");
    CHECK_CONTAINS(patchValue->asString(), "+BETA");
  }
  const Json* firstLine = diffEdit.details.find("firstChangedLine");
  CHECK(firstLine && firstLine->isNumber());
  if (firstLine) CHECK_EQ(static_cast<int>(firstLine->asDouble()), 2);

  // Fuzzy matching normalizes smart quotes/dashes, trailing whitespace and Unicode spaces.
  writeRaw(temp.path / "fuzzy.txt",
           "He said \xE2\x80\x9Chi\xE2\x80\x9D \xE2\x80\x93 ok\xC2\xA0\nnext\n");
  editTool->execute(
      "e13",
      Json::parse(R"({"path":"fuzzy.txt","edits":[{"oldText":"He said \"hi\" - ok\n","newText":"REPLACED\n"}]})"),
      token, {});
  CHECK_EQ(readRaw(temp.path / "fuzzy.txt"), std::string("REPLACED\nnext\n"));

  // Fuzzy CRLF matching preserves untouched line endings.
  writeRaw(temp.path / "fuzzy-crlf.txt", "a\r\nb  \r\nc\r\n");
  editTool->execute(
      "e14", Json::parse(R"({"path":"fuzzy-crlf.txt","edits":[{"oldText":"b\n","newText":"B\n"}]})"),
      token, {});
  CHECK_EQ(readRaw(temp.path / "fuzzy-crlf.txt"), std::string("a\r\nB\r\nc\r\n"));

  // Unicode-space and macOS apostrophe path candidates for read/edit.
  writeRaw(temp.path / u8"Capture d’écran.txt", "shared\n");
  auto unicodeRead = readTool->execute(
      "r1", Json::parse(u8R"({"path":"Capture d'écran.txt"})"), token, {});
  CHECK_CONTAINS(textOf(unicodeRead), "shared");
  editTool->execute(
      "e15", Json::parse(u8R"({"path":"Capture d'écran.txt","edits":[{"oldText":"shared","newText":"edited"}]})"),
      token, {});
  CHECK_EQ(readRaw(temp.path / u8"Capture d’écran.txt"), std::string("edited\n"));

  writeRaw(temp.path / "Shot 1\xE2\x80\xAF" "AM.png", png);
  auto narrowRead = readTool->execute(
      "r2", Json::parse(R"({"path":"Shot 1 AM.png"})"), token, {});
  CHECK_EQ(narrowRead.content.size(), static_cast<size_t>(2));
}

void testBashExecution() {
  TempDir temp;
  BashOptions options(temp.path);
  options.useEnvironment = false;
  options.enableSystemProbes = true;
  auto resolved = resolveBash(options);
  if (!resolved.found) {
    std::cerr << "skipping bash execution tests: " << resolved.error << "\n";
    return;
  }
  options.configuredPath = resolved.executable;
  options.cwd = temp.path;
  auto bashTool = createBashTool(options);
  CancelToken token;

  auto ok = bashTool->execute(
      "b1", Json::parse(R"({"command":"echo hello; echo err >&2","timeout":5})"), token, {});
  CHECK(!ok.isError);
  auto okText = textOf(ok);
  CHECK_CONTAINS(okText, "hello");
  CHECK_CONTAINS(okText, "err");

  auto empty = bashTool->execute("b2", Json::parse(R"({"command":"true"})"), token, {});
  CHECK(!empty.isError);
  CHECK_EQ(textOf(empty), std::string("(no output)"));

  auto nonzero = bashTool->execute("b3", Json::parse(R"({"command":"echo out; exit 3"})"), token, {});
  CHECK(nonzero.isError);
  CHECK_CONTAINS(textOf(nonzero), "out");
  CHECK_CONTAINS(textOf(nonzero), "Command exited with code 3");

  auto cwdResult = bashTool->execute("b4", Json::parse(R"({"command":"test -d . && echo ok"})"), token, {});
  CHECK_CONTAINS(textOf(cwdResult), "ok");

  auto invalidTimeout = expectThrow([&]() {
    bashTool->execute("b5", Json::parse(R"({"command":"true","timeout":0})"), token, {});
  });
  CHECK_CONTAINS(invalidTimeout, "Invalid timeout");

  auto timeoutStart = std::chrono::steady_clock::now();
  auto timeoutError = expectThrow([&]() {
    bashTool->execute("b6", Json::parse(R"({"command":"sleep 5","timeout":0.15})"), token, {});
  });
  auto timeoutElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - timeoutStart)
                            .count();
  CHECK_CONTAINS(timeoutError, "Command timed out after 0.15 seconds");
  CHECK(timeoutElapsed < 2000);

  // Shell exits early but a background process keeps the pipes open: the
  // timeout reports the shell's real exit instead of only the deadline
  // (upstream #11613).
  auto shellExitError = expectThrow([&]() {
    bashTool->execute("b6b", Json::parse(R"({"command":"sleep 1.2 & sleep 0.2; exit 3","timeout":0.6})"),
                      token, {});
  });
  CHECK_CONTAINS(shellExitError, "Command timed out after 0.6 seconds");
  CHECK_CONTAINS(shellExitError, "The shell exited with code 3 after ");
  CHECK_CONTAINS(shellExitError, "seconds, but background processes it started kept writing output until the timeout.");

  CancelToken cancelToken;
  std::string abortError;
  auto cancelStart = std::chrono::steady_clock::now();
  std::thread runner([&]() {
    try {
      bashTool->execute("b7", Json::parse(R"({"command":"sleep 5"})"), cancelToken, {});
    } catch (const std::exception& error) {
      abortError = error.what();
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  cancelToken.cancel();
  runner.join();
  auto cancelElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - cancelStart)
                           .count();
  CHECK_CONTAINS(abortError, "Command aborted");
  CHECK(cancelElapsed < 2000);

  auto largeResult = bashTool->execute(
      "b8",
      Json::parse(
          R"({"command":"i=1; while [ $i -le 2100 ]; do echo line$i; i=$((i+1)); done"})"),
      token, {});
  auto largeText = textOf(largeResult);
  CHECK_CONTAINS(largeText, "line2100");
  CHECK_CONTAINS(largeText, "Showing lines ");
  const Json* fullPath = largeResult.details.find("fullOutputPath");
  CHECK(fullPath != nullptr);
  if (fullPath && fullPath->isString()) {
    CHECK(fs::exists(fullPath->asString()));
    auto full = readRaw(fullPath->asString());
    CHECK_CONTAINS(full, "line1\n");
    CHECK_CONTAINS(full, "line2100");
    std::error_code ec;
    fs::remove(fullPath->asString(), ec);
  }
}

void testGrepFindLs() {
  TempDir temp;
  TempDir isolatedEnv;
  const fs::path emptyPath = isolatedEnv.path / "empty-path";
  const fs::path isolatedAgent = isolatedEnv.path / "agent";
  fs::create_directories(emptyPath);
  fs::create_directories(isolatedAgent);
  const char* oldPath = std::getenv("PATH");
  const std::string savedPath = oldPath ? oldPath : "";
  const bool hadPath = oldPath != nullptr;
  const char* oldAgentDir = std::getenv("PI_CPP_AGENT_DIR");
  const std::string savedAgentDir = oldAgentDir ? oldAgentDir : "";
  const bool hadAgentDir = oldAgentDir != nullptr;
  const char* oldToolsDir = std::getenv("PI_CPP_TOOLS_DIR");
  const std::string savedToolsDir = oldToolsDir ? oldToolsDir : "";
  const bool hadToolsDir = oldToolsDir != nullptr;
  testSetEnv("PATH", emptyPath.string().c_str());
  testSetEnv("PI_CPP_AGENT_DIR", isolatedAgent.string().c_str());
  testUnsetEnv("PI_CPP_TOOLS_DIR");
  writeRaw(temp.path / "a.txt", "Hello World\nsecond line\nthird Hello\n");
  writeRaw(temp.path / "sub/b.txt", "hello lower\nHELLO UPPER\n");
  writeRaw(temp.path / "sub/c.log", "Hello log\n");
  writeRaw(temp.path / ".hidden.txt", "Hello hidden\n");
  writeRaw(temp.path / ".git/config", "git config\n");
  writeRaw(temp.path / ".gitignore", "ignored.txt\n");
  writeRaw(temp.path / "ignored.txt", "Hello ignored\n");
  fs::create_directories(temp.path / "empty");

  auto grepTool = createGrepTool(temp.path);
  auto findTool = createFindTool(temp.path);
  auto lsTool = createLsTool(temp.path);
  CancelToken token;

  auto grepResult = grepTool->execute("g1", Json::parse(R"({"pattern":"Hello"})"), token, {});
  auto grepText = textOf(grepResult);
  CHECK_CONTAINS(grepText, "a.txt:1: Hello World");
  CHECK_CONTAINS(grepText, "a.txt:3: third Hello");
  CHECK_CONTAINS(grepText, "sub/c.log:1: Hello log");
  CHECK_CONTAINS(grepText, ".hidden.txt:1: Hello hidden");
  CHECK_NOT_CONTAINS(grepText, ".git/config");
  CHECK_NOT_CONTAINS(grepText, "ignored.txt");

  auto insensitive = grepTool->execute(
      "g2", Json::parse(R"({"pattern":"hello","ignoreCase":true,"glob":"*.txt"})"), token, {});
  auto insensitiveText = textOf(insensitive);
  CHECK_CONTAINS(insensitiveText, "sub/b.txt:1: hello lower");
  CHECK_CONTAINS(insensitiveText, "sub/b.txt:2: HELLO UPPER");
  CHECK_NOT_CONTAINS(insensitiveText, "sub/c.log");
  CHECK_CONTAINS(insensitiveText, "ignored.txt:1: Hello ignored");

  auto literalRegex = grepTool->execute(
      "g3", Json::parse(R"({"pattern":"Hello W.rld","literal":true})"), token, {});
  CHECK_EQ(textOf(literalRegex), std::string("No matches found"));

  auto contextResult = grepTool->execute(
      "g4", Json::parse(R"({"pattern":"second line","context":1})"), token, {});
  auto contextText = textOf(contextResult);
  CHECK_CONTAINS(contextText, "a.txt-1- Hello World");
  CHECK_CONTAINS(contextText, "a.txt:2: second line");
  CHECK_CONTAINS(contextText, "a.txt-3- third Hello");

  auto limitResult = grepTool->execute("g5", Json::parse(R"({"pattern":"Hello","limit":1})"), token, {});
  auto limitText = textOf(limitResult);
  CHECK_CONTAINS(limitText, "1 matches limit reached. Use limit=2");
  CHECK_EQ(limitText.find("a.txt:3: third Hello"), std::string::npos);

  auto fileGrep = grepTool->execute(
      "g6", Json::parse(R"({"pattern":"HELLO","path":"sub/b.txt","ignoreCase":true})"), token, {});
  auto fileGrepText = textOf(fileGrep);
  CHECK_CONTAINS(fileGrepText, "b.txt:1: hello lower");
  CHECK_CONTAINS(fileGrepText, "b.txt:2: HELLO UPPER");

  auto findResult = findTool->execute("f1", Json::parse(R"({"pattern":"*.txt"})"), token, {});
  auto findText = textOf(findResult);
  CHECK_CONTAINS(findText, "a.txt");
  CHECK_CONTAINS(findText, ".hidden.txt");
  CHECK_CONTAINS(findText, "sub/b.txt");
  CHECK_NOT_CONTAINS(findText, "ignored.txt");
  CHECK_NOT_CONTAINS(findText, "sub/c.log");
  CHECK_NOT_CONTAINS(findText, ".git/config");

  auto findPathPattern = findTool->execute(
      "f2", Json::parse(R"({"pattern":"sub/**/*.txt"})"), token, {});
  CHECK_CONTAINS(textOf(findPathPattern), "sub/b.txt");

  auto findLimit = findTool->execute("f3", Json::parse(R"({"pattern":"*.txt","limit":1})"), token, {});
  CHECK_CONTAINS(textOf(findLimit), "1 results limit reached");

  auto findNone = findTool->execute("f4", Json::parse(R"({"pattern":"*.zzz"})"), token, {});
  CHECK_EQ(textOf(findNone), std::string("No files found matching pattern"));

  auto lsResult = lsTool->execute("l1", Json::parse(R"({})"), token, {});
  auto lsText = textOf(lsResult);
  CHECK_CONTAINS(lsText, ".git/\n");
  CHECK_CONTAINS(lsText, ".gitignore\n");
  CHECK_CONTAINS(lsText, ".hidden.txt\n");
  CHECK_CONTAINS(lsText, "a.txt\n");
  CHECK_CONTAINS(lsText, "empty/\n");
  CHECK_CONTAINS(lsText, "sub/");
  CHECK(lsText.find(".git/") < lsText.find("a.txt"));

  auto emptyLs = lsTool->execute("l2", Json::parse(R"({"path":"empty"})"), token, {});
  CHECK_EQ(textOf(emptyLs), std::string("(empty directory)"));

  auto lsLimit = lsTool->execute("l3", Json::parse(R"({"limit":2})"), token, {});
  CHECK_CONTAINS(textOf(lsLimit), "2 entries limit reached. Use limit=4");

  auto lsFileError = expectThrow([&]() {
    lsTool->execute("l4", Json::parse(R"({"path":"a.txt"})"), token, {});
  });
  CHECK_CONTAINS(lsFileError, "Not a directory");

  if (hadPath) testSetEnv("PATH", savedPath.c_str());
  else testUnsetEnv("PATH");
  if (hadAgentDir) testSetEnv("PI_CPP_AGENT_DIR", savedAgentDir.c_str());
  else testUnsetEnv("PI_CPP_AGENT_DIR");
  if (hadToolsDir) testSetEnv("PI_CPP_TOOLS_DIR", savedToolsDir.c_str());
  else testUnsetEnv("PI_CPP_TOOLS_DIR");
}


void testNativeSearchBackends() {
#ifndef _WIN32
  TempDir temp;
  fs::path agentDir = temp.path / "agent";
  fs::create_directories(agentDir / "bin");
  fs::path fakeRg = agentDir / "bin" / "rg";
  writeRaw(fakeRg,
           "#!/bin/sh\n"
           "cat <<'JSON'\n"
           "{\"type\":\"match\",\"data\":{\"path\":{\"text\":\"native/from-rg.txt\"},"
           "\"lines\":{\"text\":\"Hello native\\n\"},\"line_number\":7}}\n"
           "JSON\n");
  fs::permissions(fakeRg, fs::perms::owner_all, fs::perm_options::replace);
  fs::path fakeFd = agentDir / "bin" / "fd";
  writeRaw(fakeFd,
           "#!/bin/sh\n"
           "for arg in \"$@\"; do [ \"$arg\" = \"*.zzz\" ] && exit 0; done\n"
           "printf 'sub/native.txt\\nignored.txt\\nother.txt\\n'\n");
  fs::permissions(fakeFd, fs::perms::owner_all, fs::perm_options::replace);

  const char* oldToolsDir = std::getenv("PI_CPP_TOOLS_DIR");
  std::string savedToolsDir = oldToolsDir ? oldToolsDir : "";
  bool hadToolsDir = oldToolsDir != nullptr;
  testSetEnv("PI_CPP_TOOLS_DIR", (agentDir / "bin").string().c_str());

  auto grepTool = createGrepTool(temp.path);
  auto findTool = createFindTool(temp.path);
  CancelToken token;
  auto grepText = textOf(grepTool->execute(
      "ng1", Json::parse(R"({"pattern":"Hello"})"), token, {}));
  CHECK_CONTAINS(grepText, "native/from-rg.txt:7: Hello native");

  auto findText = textOf(findTool->execute(
      "nf1", Json::parse(R"({"pattern":"*.txt","limit":2})"), token, {}));
  CHECK_CONTAINS(findText, "sub/native.txt");
  CHECK_CONTAINS(findText, "ignored.txt");
  CHECK_NOT_CONTAINS(findText, "other.txt");
  CHECK_CONTAINS(findText, "2 results limit reached");

  auto findNone = textOf(findTool->execute(
      "nf2", Json::parse(R"({"pattern":"*.zzz"})"), token, {}));
  CHECK_EQ(findNone, std::string("No files found matching pattern"));

  if (hadToolsDir) testSetEnv("PI_CPP_TOOLS_DIR", savedToolsDir.c_str());
  else testUnsetEnv("PI_CPP_TOOLS_DIR");
#else
  (void)0;
#endif
}

void testImageProcessing() {
  using namespace pi::ai;
  const std::string tinyPngBase64 =
      "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACAQMAAABIeJ9nAAAAIGNIUk0AAHomAACAhAAA+gAAAIDoAAB1MAAA6mAAADqYAAAXcJy6UTwAAAAGUExURf8AAP///0EdNBEAAAABYktHRAH/Ai3eAAAAB3RJTUUH6gEOADM5Ddoh/wAAAAxJREFUCNdjYGBgAAAABAABJzQnCgAAACV0RVh0ZGF0ZTpjcmVhdGUAMjAyNi0wMS0xNFQwMDo1MTo1NyswMDowMOnKzHgAAAAldEVYdGRhdGU6bW9kaWZ5ADIwMjYtMDEtMTRUMDA6NTE6NTcrMDA6MDCYl3TEAAAAKHRFWHRkYXRlOnRpbWVzdGFtcAAyMDI2LTAxLTE0VDAwOjUxOjU3KzAwOjAwz4JVGwAAAABJRU5ErkJggg==";
  const std::string mediumPngBase64 =
      "iVBORw0KGgoAAAANSUhEUgAAAGQAAABkCAAAAABVicqIAAAAAmJLR0QA/4ePzL8AAAAHdElNRQfqAQ4AMzkN2iH/AAAAP0lEQVRo3u3NQQEAAAQEMASXXYrz2gqst/Lm4ZBIJBKJRCKRSCQSiUQikUgkEolEIpFIJBKJRCKRSCQSiSTsAP1cAUZeKtreAAAAJXRFWHRkYXRlOmNyZWF0ZQAyMDI2LTAxLTE0VDAwOjUxOjU3KzAwOjAw6crMeAAAACV0RVh0ZGF0ZTptb2RpZnkAMjAyNi0wMS0xNFQwMDo1MTo1NyswMDowMJiXdMQAAAAodEVYdGRhdGU6dGltZXN0YW1wADIwMjYtMDEtMTRUMDA6NTE6NTcrMDA6MDDPglUbAAAAAElFTkSuQmCC";
  const std::string jpegOrient6Base64 =
      "/9j/4QBEaHR0cDovL25zLmFkb2JlLmNvbS94YXAvMS4wLwA8eDp4bXBtZXRhIHhtbG5zOng9ImFkb2JlOm5zOm1ldGEvIi8+/+EAIkV4aWYAAElJKgAIAAAAAQASAQMAAQAAAAYAAAAAAAAA/+AAEEpGSUYAAQIAAAEAAQAA/8AAEQgAAQACAwERAAIRAQMRAf/bAEMAAwICAwICAwMDAwQDAwQFCAUFBAQFCgcHBggMCgwMCwoLCw0OEhANDhEOCwsQFhARExQVFRUMDxcYFhQYEhQVFP/bAEMBAwQEBQQFCQUFCRQNCw0UFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFP/EAB8AAAEFAQEBAQEBAAAAAAAAAAABAgMEBQYHCAkKC//EALUQAAIBAwMCBAMFBQQEAAABfQECAwAEEQUSITFBBhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkqNDU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2drh4uPk5ebn6Onq8fLz9PX29/j5+v/EAB8BAAMBAQEBAQEBAQEAAAAAAAABAgMEBQYHCAkKC//EALURAAIBAgQEAwQHBQQEAAECdwABAgMRBAUhMQYSQVEHYXETIjKBCBRCkaGxwQkjM1LwFWJy0QoWJDThJfEXGBkaJicoKSo1Njc4OTpDREVGR0hJSlNUVVZXWFlaY2RlZmdoaWpzdHV2d3h5eoKDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uLj5OXm5+jp6vLz9PX29/j5+v/aAAwDAQACEQMRAD8A+B/EP/If1L/r5l/9DNf6NcCf8kllP/YNQ/8ATUTDjP8A5KfM/wDr/W/9OSP/2Q==";

  std::string tinyPng;
  CHECK(imageBase64Decode(tinyPngBase64, &tinyPng));
  ImageSize size = probeImageSize(tinyPng, "image/png");
  CHECK_EQ(size.width, 2);
  CHECK_EQ(size.height, 2);
  ProcessedImage unchanged = processImage(tinyPng, "image/png");
  CHECK(unchanged.ok);
  CHECK(!unchanged.wasResized);
  CHECK_EQ(unchanged.mimeType, std::string("image/png"));
  CHECK_EQ(unchanged.originalWidth, 2);
  CHECK_EQ(unchanged.width, 2);
  CHECK_EQ(unchanged.data, tinyPngBase64);
  CHECK(unchanged.hints.empty());

  std::string mediumPng;
  CHECK(imageBase64Decode(mediumPngBase64, &mediumPng));
  ImageResizeOptions smallOptions;
  smallOptions.maxWidth = 50;
  smallOptions.maxHeight = 50;
  ProcessedImage resized = processImage(mediumPng, "image/png", smallOptions);
  CHECK(resized.ok);
  CHECK(resized.wasResized);
  CHECK_EQ(resized.originalWidth, 100);
  CHECK_EQ(resized.originalHeight, 100);
  CHECK_EQ(resized.width, 50);
  CHECK_EQ(resized.height, 50);
  bool hasDimNote = false;
  for (const auto& hint : resized.hints) {
    if (hint.find("original 100x100, displayed at 50x50") != std::string::npos &&
        hint.find("Multiply coordinates by 2.00") != std::string::npos) {
      hasDimNote = true;
    }
  }
  CHECK(hasDimNote);
  CHECK(!resized.data.empty());
  {
    std::string decoded;
    CHECK(imageBase64Decode(resized.data, &decoded));
    CHECK(decoded.size() > 8);
    if (decoded.size() >= 8) {
      CHECK_EQ(decoded.substr(0, 8), std::string("\x89PNG\r\n\x1a\n", 8));
    }
  }

  // BMP 2x2 24-bit conversion to PNG.
  std::string bmp(54 + 16, '\0');
  bmp[0] = 'B'; bmp[1] = 'M';
  auto putLE32 = [&](size_t off, uint32_t v) {
    bmp[off] = static_cast<char>(v & 0xff);
    bmp[off + 1] = static_cast<char>((v >> 8) & 0xff);
    bmp[off + 2] = static_cast<char>((v >> 16) & 0xff);
    bmp[off + 3] = static_cast<char>((v >> 24) & 0xff);
  };
  auto putLE16 = [&](size_t off, uint16_t v) {
    bmp[off] = static_cast<char>(v & 0xff);
    bmp[off + 1] = static_cast<char>((v >> 8) & 0xff);
  };
  putLE32(2, static_cast<uint32_t>(bmp.size()));
  putLE32(10, 54);
  putLE32(14, 40);
  putLE32(18, 2);
  putLE32(22, 2);
  putLE16(26, 1);
  putLE16(28, 24);
  putLE32(34, 16);
  // two rows, 8 bytes each padded; red and green pixels.
  const unsigned char pixels[16] = {0, 0, 255, 0, 255, 0, 0, 0,
                                    255, 0, 0, 255, 255, 255, 0, 0};
  for (size_t i = 0; i < 16; ++i) bmp[54 + i] = static_cast<char>(pixels[i]);
  ImageSize bmpSize = probeImageSize(bmp, "image/bmp");
  CHECK_EQ(bmpSize.width, 2);
  CHECK_EQ(bmpSize.height, 2);
  ProcessedImage converted = processImage(bmp, "image/bmp");
  CHECK(converted.ok);
  CHECK_EQ(converted.mimeType, std::string("image/png"));
  CHECK(!converted.wasResized);
  bool hasConversionHint = false;
  for (const auto& hint : converted.hints) {
    if (hint == "[Image converted from image/bmp to image/png.]") hasConversionHint = true;
  }
  CHECK(hasConversionHint);
  {
    std::string decoded;
    CHECK(imageBase64Decode(converted.data, &decoded));
    CHECK(decoded.size() >= 8);
    if (decoded.size() >= 8) {
      CHECK_EQ(decoded.substr(0, 8), std::string("\x89PNG\r\n\x1a\n", 8));
    }
  }

  // JPEG EXIF orientation: 2x1 image with orientation 6 becomes 1x2.
  std::string jpeg;
  CHECK(imageBase64Decode(jpegOrient6Base64, &jpeg));
  ImageSize jpegSize = probeImageSize(jpeg, "image/jpeg");
  CHECK_EQ(jpegSize.width, 2);
  CHECK_EQ(jpegSize.height, 1);
  ImageResizeOptions forceSmall;
  forceSmall.maxWidth = 1;
  forceSmall.maxHeight = 1;
  ProcessedImage oriented = processImage(jpeg, "image/jpeg", forceSmall);
  CHECK(oriented.ok);
  CHECK(oriented.wasResized);
  CHECK_EQ(oriented.originalWidth, 1);
  CHECK_EQ(oriented.originalHeight, 2);
  bool hasOrientedNote = false;
  for (const auto& hint : oriented.hints) {
    if (hint.find("original 1x2, displayed at 1x1") != std::string::npos) {
      hasOrientedNote = true;
    }
  }
  CHECK(hasOrientedNote);

  // Read tool uses image processing and reports resize hints.
  TempDir temp;
  writeRaw(temp.path / "medium.png", mediumPng);
  ReadToolOptions readOptions;
  readOptions.resizeOptions = smallOptions;
  auto readTool = createReadTool(temp.path, readOptions);
  CancelToken token;
  auto result = readTool->execute("img1", Json::parse(R"({"path":"medium.png"})"), token, {});
  CHECK_EQ(result.content.size(), static_cast<size_t>(2));
  if (result.content.size() == 2) {
    CHECK_CONTAINS(result.content[0].text, "Read image file medium.png [");
    CHECK_CONTAINS(result.content[0].text, "original 100x100, displayed at 50x50");
    CHECK_EQ(result.content[1].type, ContentType::Image);
    CHECK(!result.content[1].imageData.empty());
  }
}

void testToolExecutionContext() {
  TempDir base;
  TempDir other;
  writeRaw(other.path / "ctx.txt", "ctx content\n");
  auto tools = createDefaultTools(base.path);
  auto findTool = [&](const std::string& name) -> pi::agent::ToolPtr {
    for (const auto& tool : tools) {
      if (tool && tool->name() == name) return tool;
    }
    return nullptr;
  };
  auto readTool = findTool("read");
  auto writeTool = findTool("write");
  auto editTool = findTool("edit");
  auto grepTool = findTool("grep");
  auto findFsTool = findTool("find");
  auto lsTool = findTool("ls");
  auto bashTool = findTool("bash");
  CHECK(readTool && writeTool && editTool && grepTool && findFsTool && lsTool && bashTool);
  if (!(readTool && writeTool && editTool && grepTool && findFsTool && lsTool && bashTool)) {
    return;
  }

  CancelToken token;
  ToolExecutionContext context;
  context.cwd = other.path;
  auto readResult = readTool->execute("ctx-read", Json::parse(R"({"path":"ctx.txt"})"), token, {}, context);
  CHECK_CONTAINS(textOf(readResult), "ctx content");

  writeTool->execute("ctx-write",
                    Json::parse(R"({"path":"written.txt","content":"written ctx"})"),
                    token, {}, context);
  CHECK(fs::exists(other.path / "written.txt"));
  CHECK(!fs::exists(base.path / "written.txt"));

  editTool->execute("ctx-edit",
                    Json::parse(R"({"path":"ctx.txt","edits":[{"oldText":"ctx content","newText":"edited ctx"}]})"),
                    token, {}, context);
  CHECK_CONTAINS(readRaw(other.path / "ctx.txt"), "edited ctx\n");

  auto grepResult = grepTool->execute(
      "ctx-grep", Json::parse(R"({"pattern":"edited","path":"."})"), token, {}, context);
  CHECK_CONTAINS(textOf(grepResult), "ctx.txt");
  auto findResult = findFsTool->execute(
      "ctx-find", Json::parse(R"({"pattern":"*.txt","path":"."})"), token, {}, context);
  CHECK_CONTAINS(textOf(findResult), "ctx.txt");
  auto lsResult = lsTool->execute(
      "ctx-ls", Json::parse(R"({"path":"."})"), token, {}, context);
  CHECK_CONTAINS(textOf(lsResult), "ctx.txt");
  auto bashResult = bashTool->execute(
      "ctx-bash", Json::parse(R"({"command":"pwd"})"), token, {}, context);
  CHECK_CONTAINS(textOf(bashResult), other.path.string());

  // Image/capability context for read.
  const std::string tinyPngBase64 =
      "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACAQMAAABIeJ9nAAAAIGNIUk0AAHomAACAhAAA+gAAAIDoAAB1MAAA6mAAADqYAAAXcJy6UTwAAAAGUExURf8AAP///0EdNBEAAAABYktHRAH/Ai3eAAAAB3RJTUUH6gEOADM5Ddoh/wAAAAxJREFUCNdjYGBgAAAABAABJzQnCgAAACV0RVh0ZGF0ZTpjcmVhdGUAMjAyNi0wMS0xNFQwMDo1MTo1NyswMDowMOnKzHgAAAAldEVYdGRhdGU6bW9kaWZ5ADIwMjYtMDEtMTRUMDA6NTE6NTcrMDA6MDCYl3TEAAAAKHRFWHRkYXRlOnRpbWVzdGFtcAAyMDI2LTAxLTE0VDAwOjUxOjU3KzAwOjAwz4JVGwAAAABJRU5ErkJggg==";
  std::string png;
  CHECK(pi::ai::imageBase64Decode(tinyPngBase64, &png));
  writeRaw(other.path / "pic.png", png);
  pi::ai::Model textOnly;
  textOnly.id = "text-only-model";
  textOnly.input = {"text"};
  context.model = &textOnly;
  auto imageResult = readTool->execute(
      "ctx-image", Json::parse(R"({"path":"pic.png"})"), token, {}, context);
  CHECK_EQ(imageResult.content.size(), static_cast<size_t>(2));
  const Json* unsupported =
      imageResult.details.isObject() ? imageResult.details.find("imageUnsupportedByModel") : nullptr;
  CHECK(unsupported && unsupported->isString() &&
        unsupported->asString() == "text-only-model");
  CHECK(imageResult.structuredContent.has_value() &&
        imageResult.structuredContent->isObject() &&
        imageResult.structuredContent->stringOr("type") == "image");
  pi::ai::Model vision;
  vision.id = "vision-model";
  vision.input = {"text", "image"};
  context.model = &vision;
  auto visionResult = readTool->execute(
      "ctx-vision", Json::parse(R"({"path":"pic.png"})"), token, {}, context);
  CHECK(!visionResult.details.isObject() ||
        visionResult.details.find("imageUnsupportedByModel") == nullptr);

  // Failed image read returns the note as structuredContent string.
  writeRaw(other.path / "broken.png", "not an image");
  auto brokenResult = readTool->execute(
      "ctx-broken", Json::parse(R"({"path":"broken.png"})"), token, {}, context);
  CHECK_EQ(brokenResult.content.size(), static_cast<size_t>(1));
  CHECK(brokenResult.structuredContent.has_value() &&
        brokenResult.structuredContent->isString());
  CHECK_CONTAINS(brokenResult.structuredContent.has_value()
                     ? brokenResult.structuredContent->asString()
                     : std::string(),
                 "Read image file broken.png");
}

void testDefaultTools() {
  TempDir temp;
  auto tools = createDefaultTools(temp.path);
  std::set<std::string> names;
  for (const auto& tool : tools) names.insert(tool->name());
  CHECK_EQ(names.size(), static_cast<size_t>(7));
  CHECK(names.count("read") == 1);
  CHECK(names.count("write") == 1);
  CHECK(names.count("edit") == 1);
  CHECK(names.count("bash") == 1);
  CHECK(names.count("grep") == 1);
  CHECK(names.count("find") == 1);
  CHECK(names.count("ls") == 1);
}

}  // namespace

int main() {
  testTruncateAndFormat();
  testBashResolution();
  testReadWriteEdit();
  testBashExecution();
  testGrepFindLs();
  testNativeSearchBackends();
  testImageProcessing();
  testToolExecutionContext();
  testDefaultTools();
  if (failures == 0) {
    std::cout << "tools tests passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
