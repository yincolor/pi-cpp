#include "packages_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>

#ifndef _WIN32
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <cstdio>
#endif

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

std::string trimAscii(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string lowerAscii(std::string value) {
  for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

std::string readTextFile(const fs::path& path, bool* ok = nullptr) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (ok) *ok = false;
    return {};
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  if (ok) *ok = true;
  return buffer.str();
}

bool writeTextFile(const fs::path& path, const std::string& text, std::string* error) {
  std::error_code ec;
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
  if (ec) {
    if (error) *error = "cannot create directory " + path.parent_path().string() + ": " + ec.message();
    return false;
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write " + path.string();
    return false;
  }
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (!out) {
    if (error) *error = "failed writing " + path.string();
    return false;
  }
  return true;
}

bool readSettingsObject(const fs::path& path, Json* out, bool* existed, std::string* error) {
  *out = Json::object();
  if (existed) *existed = false;
  bool ok = false;
  std::string text = readTextFile(path, &ok);
  if (!ok) return true;
  if (existed) *existed = true;
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  const std::string trimmed = trimAscii(text);
  if (trimmed.empty()) return true;
  std::string parseError;
  Json parsed = Json::parse(text, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) {
      *error = "invalid settings at " + path.string() + ": " +
               (parseError.empty() ? std::string("expected object") : parseError);
    }
    return false;
  }
  *out = std::move(parsed);
  return true;
}

bool writeSettingsObject(const fs::path& path, const Json& value, std::string* error) {
  return writeTextFile(path, value.dump() + "\n", error);
}

std::string homeDir() {
  const char* home = std::getenv("HOME");
  if (!home) home = std::getenv("USERPROFILE");
  return home ? std::string(home) : std::string();
}

std::string expandHome(const std::string& raw) {
  if (raw == "~" || raw.rfind("~/", 0) == 0 || raw.rfind("~\\", 0) == 0) {
    const std::string home = homeDir();
    if (!home.empty()) return home + raw.substr(1);
  }
  return raw;
}

fs::path normalizeAbsolute(const fs::path& path, const fs::path& base) {
  fs::path result = path.is_absolute() ? path : base / path;
  std::error_code ec;
  fs::path canonical = fs::weakly_canonical(result, ec);
  if (!ec) return canonical;
  return result.lexically_normal();
}

fs::path resolveLocalPath(const std::string& raw, const fs::path& base) {
  return normalizeAbsolute(fs::path(expandHome(trimAscii(raw))), base);
}

bool pathInside(const fs::path& parent, const fs::path& child) {
  const std::string p = parent.lexically_normal().generic_string();
  const std::string c = child.lexically_normal().generic_string();
  if (c == p) return true;
  if (c.size() <= p.size()) return false;
  if (c.compare(0, p.size(), p) != 0) return false;
  return c[p.size()] == '/';
}

std::string pathToPosix(std::string value) {
  for (char& c : value) {
    if (c == '\\') c = '/';
  }
  return value;
}

bool isExactNpmVersion(const std::string& version) {
  if (version.empty()) return false;
  for (char c : version) {
    if (c == '^' || c == '~' || c == '*' || c == '>' || c == '<' || c == '=' || c == '|' ||
        std::isspace(static_cast<unsigned char>(c))) {
      return false;
    }
  }
  return true;
}

bool startsWith(const std::string& value, const std::string& prefix) {
  return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

bool endsWith(const std::string& value, const std::string& suffix) {
  return value.size() >= suffix.size() &&
         value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct ParsedNpm {
  std::string spec;
  std::string name;
  std::string version;
  bool pinned = false;
};

ParsedNpm parseNpmSpec(const std::string& specInput) {
  ParsedNpm result;
  result.spec = trimAscii(specInput);
  if (result.spec.empty()) throw std::runtime_error("Invalid npm package source: empty spec");
  size_t at = std::string::npos;
  if (!result.spec.empty() && result.spec[0] == '@') {
    const size_t slash = result.spec.find('/');
    if (slash != std::string::npos) at = result.spec.find('@', slash + 1);
  } else {
    at = result.spec.find('@');
  }
  if (at == std::string::npos) {
    result.name = result.spec;
  } else {
    result.name = result.spec.substr(0, at);
    result.version = result.spec.substr(at + 1);
  }
  if (result.name.empty()) throw std::runtime_error("Invalid npm package source: " + specInput);
  result.pinned = isExactNpmVersion(result.version);
  return result;
}

enum class SourceKind { Local, Npm, Git };

struct ParsedSource {
  SourceKind kind = SourceKind::Local;
  std::string raw;
  std::string localPath;
  ParsedNpm npm;
  std::string repo;
  std::string host;
  std::string path;
  std::string ref;
  bool pinned = false;
};

bool isLocalPathValue(const std::string& source) {
  const std::string value = trimAscii(source);
  if (value.empty()) return true;
  const char* nonLocalPrefixes[] = {"npm:", "git:", "git+", "github:", "http:", "https:",
                                    "ssh:", "builtin:"};
  for (const char* prefix : nonLocalPrefixes) {
    if (startsWith(lowerAscii(value), prefix)) return false;
  }
  return true;
}

bool hasUnsafeGitPart(const std::string& value, bool allowSlash) {
  if (value.empty() || value[0] == '/' || value.find('\\') != std::string::npos ||
      value.find('\0') != std::string::npos) {
    return true;
  }
  if (!allowSlash && value.find('/') != std::string::npos) return true;
  size_t start = 0;
  while (start <= value.size()) {
    const size_t slash = value.find('/', start);
    const std::string part = slash == std::string::npos ? value.substr(start)
                                                         : value.substr(start, slash - start);
    if (part == "..") return true;
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return false;
}

bool buildGitSource(ParsedSource* source, std::string repo, std::string host, std::string path,
                    std::string ref) {
  if (!path.empty() && path[0] == '/') return false;
  if (endsWith(path, ".git")) path = path.substr(0, path.size() - 4);
  while (!path.empty() && path[0] == '/') path.erase(0, 1);
  if (host.empty() || path.empty()) return false;
  size_t slashCount = 0;
  for (char c : path) {
    if (c == '/') ++slashCount;
  }
  if (slashCount < 1) return false;
  if (hasUnsafeGitPart(host, false) || hasUnsafeGitPart(path, true)) return false;
  // Strip surrounding whitespace.
  host = trimAscii(host);
  path = trimAscii(path);
  repo = trimAscii(repo);
  if (repo.empty()) return false;
  source->kind = SourceKind::Git;
  source->repo = repo;
  source->host = host;
  source->path = path;
  source->ref = ref;
  source->pinned = !ref.empty();
  return true;
}

void splitGitRef(const std::string& input, std::string* repoOut, std::string* refOut) {
  *repoOut = input;
  refOut->clear();
  // scp-like: git@host:path@ref
  if (startsWith(input, "git@")) {
    const size_t colon = input.find(':');
    if (colon != std::string::npos) {
      const size_t at = input.find('@', colon + 1);
      if (at != std::string::npos && at + 1 < input.size()) {
        *repoOut = input.substr(0, at);
        *refOut = input.substr(at + 1);
        return;
      }
    }
  }
  const size_t hash = input.find('#');
  if (hash != std::string::npos && hash + 1 < input.size()) {
    *repoOut = input.substr(0, hash);
    *refOut = input.substr(hash + 1);
    return;
  }
  if (input.find("://") != std::string::npos) {
    const size_t schemeEnd = input.find("://") + 3;
    const size_t slash = input.find('/', schemeEnd);
    if (slash != std::string::npos) {
      const size_t at = input.find('@', slash + 1);
      if (at != std::string::npos && at + 1 < input.size()) {
        *repoOut = input.substr(0, at);
        *refOut = input.substr(at + 1);
      }
    }
    return;
  }
  // Generic shorthand host/path@ref
  const size_t slash = input.find('/');
  if (slash != std::string::npos) {
    const size_t at = input.find('@', slash + 1);
    if (at != std::string::npos && at + 1 < input.size()) {
      *repoOut = input.substr(0, at);
      *refOut = input.substr(at + 1);
    }
  }
}

bool parseGitUrl(const std::string& sourceInput, ParsedSource* out, std::string* error) {
  std::string source = trimAscii(sourceInput);
  bool hasGitPrefix = startsWith(lowerAscii(source), "git:") || startsWith(lowerAscii(source), "git+");
  if (startsWith(lowerAscii(source), "git+")) {
    source = source.substr(4);
    hasGitPrefix = true;
  } else if (startsWith(lowerAscii(source), "git:")) {
    source = trimAscii(source.substr(4));
    hasGitPrefix = true;
  } else if (startsWith(lowerAscii(source), "github:")) {
    const std::string rest = source.substr(7);
    std::string repo, ref;
    splitGitRef(rest, &repo, &ref);
    if (buildGitSource(out, "https://github.com/" + repo, "github.com", repo, ref)) return true;
    if (error) *error = "Invalid git source: " + sourceInput;
    return false;
  }
  const std::string lower = lowerAscii(source);
  if (!hasGitPrefix) {
    const bool explicitProtocol = startsWith(lower, "https://") || startsWith(lower, "http://") ||
                                  startsWith(lower, "ssh://") || startsWith(lower, "git://");
    if (!explicitProtocol) return false;
  }
  if (source.empty()) {
    if (error) *error = "Invalid git source: " + sourceInput;
    return false;
  }
  // pi-cpp convenience: git:file://... and git:<existing local directory>.
  if (startsWith(lowerAscii(source), "file://")) {
    std::string repo, ref;
    splitGitRef(source, &repo, &ref);
    std::string rawPath = repo.substr(7);
    fs::path p = fs::path(rawPath);
    const std::string filename = p.filename().string();
    if (filename.empty()) return false;
    return buildGitSource(out, repo, "local", filename, ref);
  }
  if (hasGitPrefix && !source.empty() &&
      (startsWith(source, "/") || startsWith(source, "./") || startsWith(source, "../") ||
       startsWith(source, "~") )) {
    const fs::path resolved = resolveLocalPath(source, fs::current_path());
    const std::string filename = resolved.filename().string();
    if (filename.empty()) return false;
    return buildGitSource(out, resolved.string(), "local", filename, "");
  }
  std::string repo;
  std::string ref;
  splitGitRef(source, &repo, &ref);
  std::string host;
  std::string path;
  const std::string repoLower = lowerAscii(repo);
  if (startsWith(repoLower, "https://") || startsWith(repoLower, "http://") ||
      startsWith(repoLower, "ssh://") || startsWith(repoLower, "git://")) {
    const size_t schemeEnd = repo.find("://") + 3;
    size_t slash = repo.find('/', schemeEnd);
    std::string authority = slash == std::string::npos ? repo.substr(schemeEnd)
                                                        : repo.substr(schemeEnd, slash - schemeEnd);
    const size_t at = authority.rfind('@');
    if (at != std::string::npos && startsWith(repoLower, "ssh://")) {
      authority = authority.substr(at + 1);
    }
    host = authority;
    path = slash == std::string::npos ? std::string() : repo.substr(slash + 1);
  } else if (startsWith(repo, "git@")) {
    const size_t colon = repo.find(':');
    if (colon == std::string::npos) return false;
    host = repo.substr(4, colon - 4);
    path = repo.substr(colon + 1);
  } else if (hasGitPrefix) {
    const size_t slash = repo.find('/');
    if (slash == std::string::npos) {
      if (error) *error = "Invalid git source: " + sourceInput;
      return false;
    }
    host = repo.substr(0, slash);
    path = repo.substr(slash + 1);
    if (host.find('.') == std::string::npos && host != "localhost") {
      if (error) *error = "Invalid git source: " + sourceInput;
      return false;
    }
    if (repo.find("://") == std::string::npos) repo = "https://" + repo;
  } else {
    return false;
  }
  if (!buildGitSource(out, repo, host, path, ref)) {
    if (error) *error = "Invalid git source: " + sourceInput;
    return false;
  }
  return true;
}

ParsedSource parseSource(const std::string& sourceInput, std::string* error = nullptr) {
  const std::string source = trimAscii(sourceInput);
  ParsedSource out;
  out.raw = source;
  const std::string lower = lowerAscii(source);
  if (startsWith(lower, "npm:")) {
    out.kind = SourceKind::Npm;
    out.npm = parseNpmSpec(trimAscii(source.substr(4)));
    return out;
  }
  if (isLocalPathValue(source)) {
    out.kind = SourceKind::Local;
    out.localPath = source;
    return out;
  }
  ParsedSource git;
  if (parseGitUrl(source, &git, error)) {
    git.raw = source;
    return git;
  }
  if (error && error->empty()) *error = "Invalid package source: " + sourceInput;
  return out;  // caller should check error if non-empty
}

std::string sourceIdentity(const std::string& source, const fs::path& localBase) {
  std::string parseError;
  ParsedSource parsed = parseSource(source, &parseError);
  if (!parseError.empty()) return "invalid:" + source;
  if (parsed.kind == SourceKind::Npm) return "npm:" + parsed.npm.name;
  if (parsed.kind == SourceKind::Git) return "git:" + parsed.host + "/" + parsed.path;
  const fs::path resolved = resolveLocalPath(parsed.localPath, localBase);
  return "local:" + resolved.generic_string();
}

struct ProcessResult {
  int exitCode = -1;
  std::string output;
  bool launched = false;
  bool timedOut = false;
};

std::string tailString(const std::string& value, size_t maxChars) {
  if (value.size() <= maxChars) return value;
  return value.substr(value.size() - maxChars);
}

void appendBounded(std::string* target, const char* data, size_t size) {
  constexpr size_t kMax = 512 * 1024;
  target->append(data, size);
  if (target->size() > kMax) target->erase(0, target->size() - kMax);
}

ProcessResult runCommand(const std::vector<std::string>& command, const fs::path& cwd,
                         const std::map<std::string, std::string>& env, int timeoutMs) {
  ProcessResult result;
  if (command.empty()) {
    result.output = "empty command";
    return result;
  }
#ifdef _WIN32
  (void)env;
  (void)timeoutMs;
  std::string line;
  if (!cwd.empty()) {
    line += "cd /d \"" + cwd.string() + "\" && ";
  }
  for (size_t i = 0; i < command.size(); ++i) {
    if (i) line += " ";
    line += "\"" + command[i] + "\"";
  }
  line += " 2>&1";
  FILE* pipe = _popen(line.c_str(), "r");
  if (!pipe) {
    result.output = "failed to launch " + command[0];
    return result;
  }
  result.launched = true;
  char buffer[4096];
  while (true) {
    const size_t n = std::fread(buffer, 1, sizeof(buffer), pipe);
    if (n > 0) appendBounded(&result.output, buffer, n);
    if (n < sizeof(buffer)) break;
  }
  result.exitCode = _pclose(pipe);
  result.output = tailString(result.output, 8000);
  return result;
#else
  int outPipe[2];
  int errPipe[2];
  if (pipe(outPipe) != 0 || pipe(errPipe) != 0) {
    result.output = "pipe() failed: " + std::string(std::strerror(errno));
    return result;
  }
  std::vector<char*> argv;
  std::vector<std::string> commandCopy = command;
  for (auto& arg : commandCopy) argv.push_back(const_cast<char*>(arg.c_str()));
  argv.push_back(nullptr);

  const pid_t pid = fork();
  if (pid == 0) {
    ::setpgid(0, 0);
    ::close(outPipe[0]);
    ::close(errPipe[0]);
    ::dup2(outPipe[1], STDOUT_FILENO);
    ::dup2(errPipe[1], STDERR_FILENO);
    ::close(outPipe[1]);
    ::close(errPipe[1]);
    if (!cwd.empty()) {
      if (::chdir(cwd.c_str()) != 0) {
        const std::string msg = "cannot chdir to " + cwd.string() + "\n";
        (void)::write(STDERR_FILENO, msg.data(), msg.size());
        ::_exit(127);
      }
    }
    for (const auto& kv : env) ::setenv(kv.first.c_str(), kv.second.c_str(), 1);
    ::execvp(argv[0], argv.data());
    const std::string msg = "failed to execute " + command[0] + ": " + std::strerror(errno) + "\n";
    (void)::write(STDERR_FILENO, msg.data(), msg.size());
    ::_exit(127);
  }
  ::close(outPipe[1]);
  ::close(errPipe[1]);
  if (pid < 0) {
    ::close(outPipe[0]);
    ::close(errPipe[0]);
    result.output = "fork() failed: " + std::string(std::strerror(errno));
    return result;
  }
  result.launched = true;
  const auto deadline = timeoutMs > 0
                            ? std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(timeoutMs)
                            : std::chrono::steady_clock::time_point::max();
  bool outOpen = true;
  bool errOpen = true;
  bool timedOut = false;
  int status = 0;
  bool reaped = false;
  char buffer[4096];
  while (outOpen || errOpen || !reaped) {
    if (!timedOut && timeoutMs > 0 && std::chrono::steady_clock::now() >= deadline) {
      timedOut = true;
      ::kill(-pid, SIGKILL);
      ::kill(pid, SIGKILL);
    }
    pollfd fds[2];
    nfds_t count = 0;
    if (outOpen) fds[count++] = {outPipe[0], POLLIN, 0};
    if (errOpen) fds[count++] = {errPipe[0], POLLIN, 0};
    if (count > 0) {
      const int pollResult = ::poll(fds, count, 50);
      if (pollResult > 0) {
        for (nfds_t i = 0; i < count; ++i) {
          if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
          const bool isOut = fds[i].fd == outPipe[0];
          const ssize_t n = ::read(fds[i].fd, buffer, sizeof(buffer));
          if (n > 0) {
            appendBounded(&result.output, buffer, static_cast<size_t>(n));
          } else if (n == 0) {
            if (isOut) outOpen = false;
            else errOpen = false;
          }
        }
      }
    } else {
      ::usleep(10000);
    }
    if (!reaped) {
      const pid_t w = ::waitpid(pid, &status, WNOHANG);
      if (w == pid) reaped = true;
    }
  }
  ::close(outPipe[0]);
  ::close(errPipe[0]);
  if (!reaped) {
    ::waitpid(pid, &status, 0);
  }
  result.timedOut = timedOut;
  if (timedOut) {
    result.exitCode = 124;
    result.output += "\ncommand timed out";
  } else if (WIFEXITED(status)) {
    result.exitCode = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exitCode = 128 + WTERMSIG(status);
  }
  result.output = tailString(result.output, 8000);
  return result;
#endif
}

std::string processFailure(const std::string& action, const std::vector<std::string>& command,
                           const ProcessResult& result) {
  std::string message = action + " failed";
  if (result.exitCode >= 0) message += " (exit " + std::to_string(result.exitCode) + ")";
  const std::string output = trimAscii(result.output);
  if (!output.empty()) message += ": " + tailString(output, 2000);
  (void)command;
  return message;
}

std::vector<std::string> getNpmCommand(const PackageManagerOptions& options) {
  std::vector<std::string> command;
  auto readFrom = [&](const fs::path& settingsPath) {
    Json settings;
    std::string error;
    if (!readSettingsObject(settingsPath, &settings, nullptr, &error)) return;
    const Json* npm = settings.find("npmCommand");
    if (!npm || !npm->isArray()) return;
    std::vector<std::string> parsed;
    for (const auto& item : npm->asArray()) {
      if (!item.isString() || item.asString().empty()) continue;
      parsed.push_back(item.asString());
    }
    if (!parsed.empty()) command = parsed;
  };
  readFrom(options.userDir / "settings.json");
  if (options.projectTrusted) readFrom(options.cwd / ".pi" / "settings.json");
  if (command.empty()) {
    // Also read legacy settings path used by older pi-cpp projects.
    if (options.projectTrusted) readFrom(options.cwd / ".pi-cpp" / "settings.json");
  }
  if (command.empty()) command = {"npm"};
  return command;
}

std::string packageManagerName(const std::vector<std::string>& npmCommand) {
  auto normalize = [](std::string value) {
    const size_t slash = value.find_last_of("/\\");
    if (slash != std::string::npos) value = value.substr(slash + 1);
    const std::string lower = lowerAscii(value);
    if (endsWith(lower, ".cmd") || endsWith(lower, ".exe") || endsWith(lower, ".bat")) {
      return lower.substr(0, lower.size() - 4);
    }
    return lower;
  };
  if (npmCommand.empty()) return "npm";
  std::string direct = normalize(npmCommand[0]);
  if (direct == "npm" || direct == "pnpm" || direct == "bun") return direct;
  size_t sep = std::string::npos;
  for (size_t i = 0; i < npmCommand.size(); ++i) {
    if (npmCommand[i] == "--") sep = i;
  }
  if (sep != std::string::npos && sep + 1 < npmCommand.size()) {
    const std::string wrapped = normalize(npmCommand[sep + 1]);
    if (wrapped == "npm" || wrapped == "pnpm" || wrapped == "bun") return wrapped;
  }
  for (size_t i = 1; i < npmCommand.size(); ++i) {
    const std::string candidate = normalize(npmCommand[i]);
    if (candidate == "pnpm" || candidate == "bun" || candidate == "npm") return candidate;
  }
  return "npm";
}

fs::path npmInstallRoot(const PackageManagerOptions& options, bool projectScope) {
  return projectScope ? options.cwd / ".pi" / "npm" : options.userDir / "npm";
}

fs::path gitInstallRoot(const PackageManagerOptions& options, bool projectScope) {
  return projectScope ? options.cwd / ".pi" / "git" : options.userDir / "git";
}

fs::path scopeBaseDir(const PackageManagerOptions& options, bool projectScope) {
  return projectScope ? options.cwd / ".pi" : options.userDir;
}

void ensureNpmProject(const fs::path& root) {
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path gitignore = root / ".gitignore";
  if (!fs::exists(gitignore, ec)) {
    std::string error;
    writeTextFile(gitignore, "*\n!.gitignore\n", &error);
  }
  const fs::path packageJson = root / "package.json";
  if (!fs::exists(packageJson, ec)) {
    std::string error;
    writeTextFile(packageJson, "{\"name\":\"pi-extensions\",\"private\":true}\n", &error);
  }
}

bool ensureGitRoot(const fs::path& root, std::string* error) {
  std::error_code ec;
  fs::create_directories(root, ec);
  if (ec) {
    if (error) *error = "cannot create git package root " + root.string() + ": " + ec.message();
    return false;
  }
  const fs::path gitignore = root / ".gitignore";
  if (!fs::exists(gitignore, ec)) {
    // Only ignore installed checkouts, keep .gitignore itself.
    writeTextFile(gitignore, "*\n!.gitignore\n", error);
  }
  return true;
}

std::vector<std::string> npmInstallArgs(const std::vector<std::string>& npmCommand,
                                        const std::string& spec, const fs::path& root,
                                        const std::string& manager) {
  std::vector<std::string> args = npmCommand;
  std::error_code ec;
  const fs::path realRoot = fs::weakly_canonical(root, ec) == fs::path()
                                ? root
                                : fs::weakly_canonical(root, ec);
  if (manager == "bun") {
    args.insert(args.end(), {"install", spec, "--cwd", realRoot.string(), "--omit=peer",
                             "--ignore-scripts"});
  } else if (manager == "pnpm") {
    args.insert(args.end(),
                {"install", spec, "--prefix", realRoot.string(),
                 "--config.auto-install-peers=false", "--config.strict-peer-dependencies=false",
                 "--config.strict-dep-builds=false", "--ignore-scripts"});
  } else {
    args.insert(args.end(), {"install", spec, "--prefix", realRoot.string(),
                             "--legacy-peer-deps", "--no-audit", "--no-fund",
                             "--ignore-scripts"});
  }
  return args;
}

std::vector<std::string> npmUninstallArgs(const std::vector<std::string>& npmCommand,
                                          const std::string& name, const fs::path& root,
                                          const std::string& manager) {
  std::vector<std::string> args = npmCommand;
  std::error_code ec;
  fs::path realRoot = fs::weakly_canonical(root, ec);
  if (ec || realRoot.empty()) realRoot = root;
  if (manager == "bun") {
    args.insert(args.end(), {"uninstall", name, "--cwd", realRoot.string(), "--ignore-scripts"});
  } else if (manager == "pnpm") {
    args.insert(args.end(), {"uninstall", name, "--prefix", realRoot.string(), "--ignore-scripts"});
  } else {
    args.insert(args.end(), {"uninstall", name, "--prefix", realRoot.string(),
                             "--legacy-peer-deps", "--no-audit", "--no-fund",
                             "--ignore-scripts"});
  }
  return args;
}

std::vector<std::string> gitDependencyInstallArgs(const std::vector<std::string>& npmCommand,
                                                  const std::string& manager) {
  std::vector<std::string> args = npmCommand;
  if (manager == "bun") {
    args.insert(args.end(), {"install", "--omit=dev", "--omit=peer", "--ignore-scripts"});
  } else if (manager == "pnpm") {
    args.insert(args.end(),
                {"install", "--prod", "--config.auto-install-peers=false",
                 "--config.strict-peer-dependencies=false", "--config.strict-dep-builds=false",
                 "--ignore-scripts"});
  } else {
    args.insert(args.end(),
                {"install", "--omit=dev", "--legacy-peer-deps", "--no-audit", "--no-fund",
                 "--ignore-scripts"});
  }
  return args;
}

bool runChecked(const std::vector<std::string>& command, const fs::path& cwd,
                const std::map<std::string, std::string>& env, int timeoutMs,
                const std::string& action, std::string* error) {
  ProcessResult result = runCommand(command, cwd, env, timeoutMs);
  if (!result.launched || result.exitCode != 0) {
    if (error) *error = processFailure(action, command, result);
    return false;
  }
  return true;
}

std::map<std::string, std::string> gitEnvironment() {
  std::map<std::string, std::string> env;
  env["GIT_TERMINAL_PROMPT"] = "0";
  const char* ssh = std::getenv("GIT_SSH_COMMAND");
  env["GIT_SSH_COMMAND"] = (ssh && *ssh) ? ssh : "ssh -o BatchMode=yes";
  return env;
}

bool installNpmSource(const ParsedSource& source, const PackageManagerOptions& options,
                      bool projectScope, std::string* error) {
  const fs::path root = npmInstallRoot(options, projectScope);
  ensureNpmProject(root);
  const auto npmCommand = getNpmCommand(options);
  const std::string manager = packageManagerName(npmCommand);
  const auto args = npmInstallArgs(npmCommand, source.npm.spec, root, manager);
  return runChecked(args, options.cwd, {}, 600000, "npm install " + source.npm.spec, error);
}

bool prepareGitDependencies(const fs::path& target, const PackageManagerOptions& options,
                            std::string* error) {
  std::error_code ec;
  if (!fs::is_regular_file(target / "package.json", ec)) return true;
  const auto npmCommand = getNpmCommand(options);
  const std::string manager = packageManagerName(npmCommand);
  return runChecked(gitDependencyInstallArgs(npmCommand, manager), target, {}, 600000,
                    "install git package dependencies", error);
}

bool checkoutGitRef(const fs::path& target, const std::string& ref, std::string* error) {
  if (ref.empty()) return true;
  return runChecked({"git", "checkout", ref}, target, gitEnvironment(), 600000,
                    "git checkout " + ref, error);
}

bool installGitSource(const ParsedSource& source, const PackageManagerOptions& options,
                      bool projectScope, std::string* error) {
  const fs::path root = gitInstallRoot(options, projectScope);
  if (!ensureGitRoot(root, error)) return false;
  const fs::path target = root / source.host / source.path;
  std::error_code ec;
  if (fs::exists(target, ec)) {
    if (source.pinned) {
      return checkoutGitRef(target, source.ref, error);
    }
    return true;
  }
  fs::create_directories(target.parent_path(), ec);
  if (ec) {
    if (error) *error = "cannot create git package directory: " + ec.message();
    return false;
  }
  if (!runChecked({"git", "clone", source.repo, target.string()}, options.cwd, gitEnvironment(),
                  600000, "git clone " + source.repo, error)) {
    fs::remove_all(target, ec);
    return false;
  }
  if (!checkoutGitRef(target, source.ref, error)) {
    fs::remove_all(target, ec);
    return false;
  }
  if (!prepareGitDependencies(target, options, error)) {
    fs::remove_all(target, ec);
    return false;
  }
  return true;
}

std::string gitHead(const fs::path& target) {
  ProcessResult result = runCommand({"git", "rev-parse", "HEAD"}, target, gitEnvironment(), 30000);
  if (result.exitCode != 0) return {};
  return trimAscii(result.output);
}

bool updateGitSource(const ParsedSource& source, const PackageManagerOptions& options,
                     bool projectScope, bool* changed, std::string* error) {
  const fs::path root = gitInstallRoot(options, projectScope);
  const fs::path target = root / source.host / source.path;
  std::error_code ec;
  if (!fs::exists(target, ec)) {
    if (error) *error = "Git package is not installed: " + source.raw;
    return false;
  }
  const std::string before = gitHead(target);
  if (source.pinned) {
    if (!runChecked({"git", "fetch", "origin", source.ref}, target, gitEnvironment(), 600000,
                    "git fetch " + source.ref, error)) {
      return false;
    }
    if (!runChecked({"git", "checkout", "FETCH_HEAD"}, target, gitEnvironment(), 600000,
                    "git checkout FETCH_HEAD", error)) {
      return false;
    }
  } else {
    if (!runChecked({"git", "fetch", "--prune", "origin"}, target, gitEnvironment(), 600000,
                    "git fetch origin", error)) {
      return false;
    }
    // Determine the remote default branch, then reset to it.
    bool updated = false;
    if (source.host != "local") {
      ProcessResult sym = runCommand({"git", "symbolic-ref", "--short", "refs/remotes/origin/HEAD"},
                                     target, gitEnvironment(), 30000);
      std::string remoteRef = trimAscii(sym.output);
      if (sym.exitCode == 0 && !remoteRef.empty()) {
        if (runChecked({"git", "reset", "--hard", remoteRef}, target, gitEnvironment(), 600000,
                       "git reset " + remoteRef, error)) {
          updated = true;
        } else {
          return false;
        }
      }
    }
    if (!updated) {
      ProcessResult branch =
          runCommand({"git", "rev-parse", "--abbrev-ref", "HEAD"}, target, gitEnvironment(), 30000);
      std::string name = trimAscii(branch.output);
      if (branch.exitCode == 0 && !name.empty() && name != "HEAD") {
        const std::string remote = "origin/" + name;
        if (!runChecked({"git", "reset", "--hard", remote}, target, gitEnvironment(), 600000,
                        "git reset " + remote, error)) {
          return false;
        }
        updated = true;
      }
    }
    if (!updated) {
      if (!runChecked({"git", "pull", "--ff-only"}, target, gitEnvironment(), 600000,
                      "git pull", error)) {
        return false;
      }
    }
  }
  if (!prepareGitDependencies(target, options, error)) return false;
  const std::string after = gitHead(target);
  if (changed) *changed = before.empty() || after.empty() || before != after;
  return true;
}

bool removeGitSource(const ParsedSource& source, const PackageManagerOptions& options,
                     bool projectScope, std::string* error) {
  const fs::path target = gitInstallRoot(options, projectScope) / source.host / source.path;
  std::error_code ec;
  fs::remove_all(target, ec);
  if (ec) {
    if (error) *error = "failed to remove git package directory " + target.string() + ": " +
                        ec.message();
    return false;
  }
  return true;
}

bool removeNpmSource(const ParsedSource& source, const PackageManagerOptions& options,
                     bool projectScope, std::string* error) {
  const fs::path root = npmInstallRoot(options, projectScope);
  std::error_code ec;
  if (!fs::exists(root, ec)) return true;
  const auto npmCommand = getNpmCommand(options);
  const std::string manager = packageManagerName(npmCommand);
  const auto args = npmUninstallArgs(npmCommand, source.npm.name, root, manager);
  if (!runChecked(args, options.cwd, {}, 600000, "npm uninstall " + source.npm.name, error)) {
    return false;
  }
  // Also ensure the installed directory is gone even if the package manager did
  // not remove it (or used a custom wrapper).
  const fs::path installed = root / "node_modules" / fs::path(source.npm.name);
  fs::remove_all(installed, ec);
  return true;
}

std::string getInstalledPathForParsed(const ParsedSource& parsed, bool projectScope,
                                      const PackageManagerOptions& options) {
  if (parsed.kind == SourceKind::Npm) {
    return (npmInstallRoot(options, projectScope) / "node_modules" / fs::path(parsed.npm.name))
        .string();
  }
  if (parsed.kind == SourceKind::Git) {
    return (gitInstallRoot(options, projectScope) / parsed.host / parsed.path).string();
  }
  return resolveLocalPath(parsed.localPath, scopeBaseDir(options, projectScope)).string();
}

std::optional<std::vector<std::string>> parsePatternArray(const Json* object, const char* key,
                                                          bool* hasKey) {
  *hasKey = false;
  if (!object || !object->isObject()) return std::nullopt;
  const Json* field = object->find(key);
  if (!field) return std::nullopt;
  *hasKey = true;
  if (!field->isArray()) return std::vector<std::string>{};
  std::vector<std::string> values;
  for (const auto& item : field->asArray()) {
    if (item.isString() && !item.asString().empty()) values.push_back(item.asString());
  }
  return values;
}

bool readPiManifest(const fs::path& root, Json* piManifest, bool* found) {
  *found = false;
  if (piManifest) *piManifest = Json::object();
  const fs::path packageJson = root / "package.json";
  bool ok = false;
  std::string text = readTextFile(packageJson, &ok);
  if (!ok || text.empty()) return false;
  std::string parseError;
  Json parsed = Json::parse(text, &parseError);
  if (!parseError.empty() || !parsed.isObject()) return false;
  const Json* pi = parsed.find("pi");
  if (!pi || !pi->isObject()) return false;
  *found = true;
  if (piManifest) *piManifest = *pi;
  return true;
}

bool hasManifestResourceFields(const Json& manifest, bool found) {
  if (!found) return false;
  for (const char* key : {"extensions", "skills", "prompts", "themes"}) {
    if (manifest.find(key)) return true;
  }
  return false;
}

bool wildcardMatch(const std::string& pattern, const std::string& text) {
  size_t p = 0, t = 0, star = std::string::npos, match = 0;
  while (t < text.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      match = t;
    } else if (star != std::string::npos) {
      p = star + 1;
      t = ++match;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

std::string normalizePattern(std::string pattern) {
  pattern = pathToPosix(trimAscii(pattern));
  while (startsWith(pattern, "./")) pattern.erase(0, 2);
  return pattern;
}

bool matchesPattern(const fs::path& file, const std::string& patternRaw, const fs::path& root) {
  const std::string pattern = normalizePattern(patternRaw);
  if (pattern.empty()) return false;
  std::error_code ec;
  fs::path relPath = fs::relative(file, root, ec);
  if (ec) relPath = file.lexically_relative(root);
  const std::string rel = pathToPosix(relPath.generic_string());
  const std::string name = file.filename().string();
  const bool isSkill = name == "SKILL.md";
  const fs::path parent = file.parent_path();
  fs::path parentRelPath = fs::relative(parent, root, ec);
  if (ec) parentRelPath = parent.lexically_relative(root);
  const std::string parentRel = pathToPosix(parentRelPath.generic_string());
  const std::string parentName = parent.filename().string();
  auto matchOne = [&](const std::string& target) {
    if (target.empty()) return false;
    if (wildcardMatch(pattern, target) || wildcardMatch(pattern, "/" + target)) return true;
    // Directory pattern (non-glob) also matches descendants.
    if (pattern.find('*') == std::string::npos && pattern.find('?') == std::string::npos) {
      std::string clean = pattern;
      while (!clean.empty() && clean.back() == '/') clean.pop_back();
      if (target == clean) return true;
      if (startsWith(target, clean + "/")) return true;
      if (startsWith(target, "/" + clean + "/")) return true;
    }
    return false;
  };
  if (matchOne(rel) || matchOne(name)) return true;
  if (isSkill && (matchOne(parentRel) || matchOne(parentName))) return true;
  return false;
}

bool matchesAny(const fs::path& file, const std::vector<std::string>& patterns,
                const fs::path& root) {
  for (const auto& pattern : patterns) {
    if (matchesPattern(file, pattern, root)) return true;
  }
  return false;
}

std::vector<std::string> applyPatterns(const std::vector<std::string>& allPaths,
                                       const std::vector<std::string>& patterns,
                                       const fs::path& root) {
  std::vector<std::string> includes, excludes, forceIncludes, forceExcludes;
  for (const auto& raw : patterns) {
    std::string p = normalizePattern(raw);
    if (p.empty()) continue;
    if (p[0] == '+') forceIncludes.push_back(p.substr(1));
    else if (p[0] == '-') forceExcludes.push_back(p.substr(1));
    else if (p[0] == '!') excludes.push_back(p.substr(1));
    else includes.push_back(p);
  }
  std::vector<std::string> result;
  for (const auto& pathStr : allPaths) {
    const fs::path file(pathStr);
    if (includes.empty()) result.push_back(pathStr);
    else if (matchesAny(file, includes, root)) result.push_back(pathStr);
  }
  if (!excludes.empty()) {
    result.erase(std::remove_if(result.begin(), result.end(),
                                [&](const std::string& pathStr) {
                                  return matchesAny(fs::path(pathStr), excludes, root);
                                }),
                 result.end());
  }
  if (!forceIncludes.empty()) {
    for (const auto& pathStr : allPaths) {
      if (std::find(result.begin(), result.end(), pathStr) == result.end() &&
          matchesAny(fs::path(pathStr), forceIncludes, root)) {
        result.push_back(pathStr);
      }
    }
  }
  if (!forceExcludes.empty()) {
    result.erase(std::remove_if(result.begin(), result.end(),
                                [&](const std::string& pathStr) {
                                  return matchesAny(fs::path(pathStr), forceExcludes, root);
                                }),
                 result.end());
  }
  return result;
}

std::vector<std::string> applyDeltaPatterns(const std::vector<std::string>& allPaths,
                                            const std::vector<std::string>& patterns,
                                            const fs::path& root) {
  if (patterns.empty()) return allPaths;
  std::map<std::string, bool> enabled;
  for (const auto& pathStr : allPaths) enabled[pathStr] = true;
  for (const auto& raw : patterns) {
    std::string pattern = normalizePattern(raw);
    if (pattern.empty()) continue;
    const bool on = pattern[0] != '-' && pattern[0] != '!';
    if (pattern[0] == '+' || pattern[0] == '-' || pattern[0] == '!') pattern.erase(0, 1);
    if (pattern.empty()) continue;
    for (const auto& pathStr : allPaths) {
      if (matchesPattern(fs::path(pathStr), pattern, root)) enabled[pathStr] = on;
    }
  }
  std::vector<std::string> result;
  for (const auto& pathStr : allPaths) {
    if (enabled[pathStr]) result.push_back(pathStr);
  }
  return result;
}

bool isExtensionFile(const fs::path& path) {
  const std::string ext = lowerAscii(path.extension().string());
  return ext == ".ts" || ext == ".js" || ext == ".mts" || ext == ".cts" || ext == ".mjs" ||
         ext == ".cjs";
}

void collectFilesByType(const fs::path& dir, const fs::path& /*root*/, const std::string& type,
                        std::vector<std::string>* out) {
  std::error_code ec;
  if (!fs::exists(dir, ec)) return;
  if (fs::is_regular_file(dir, ec)) {
    if (type == "extensions" && isExtensionFile(dir)) out->push_back(dir.string());
    else if (type == "skills" && dir.filename() == "SKILL.md") out->push_back(dir.string());
    else if (type == "prompts" && lowerAscii(dir.extension().string()) == ".md")
      out->push_back(dir.string());
    return;
  }
  if (!fs::is_directory(dir, ec)) return;
  for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec),
       end;
       !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name == "node_modules") {
      it.disable_recursion_pending();
      continue;
    }
    if (!name.empty() && name[0] == '.') {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file(ec)) continue;
    const fs::path file = it->path();
    if (type == "extensions") {
      if (isExtensionFile(file)) out->push_back(file.string());
    } else if (type == "skills") {
      if (name == "SKILL.md") out->push_back(file.string());
      else if (lowerAscii(file.extension().string()) == ".md" &&
               fs::weakly_canonical(file.parent_path(), ec) ==
                   fs::weakly_canonical(dir, ec)) {
        out->push_back(file.string());
      }
    } else if (type == "prompts") {
      if (lowerAscii(file.extension().string()) == ".md") out->push_back(file.string());
    } else if (type == "themes") {
      if (lowerAscii(file.extension().string()) == ".json") out->push_back(file.string());
    }
  }
}

void collectAllRelativePaths(const fs::path& root, std::vector<fs::path>* out) {
  std::error_code ec;
  for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec),
       end;
       !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name == "node_modules") {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (!name.empty() && name[0] == '.') {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    out->push_back(it->path());
  }
}

void expandManifestEntry(const std::string& rawEntry, const std::string& type, const fs::path& root,
                         std::vector<std::string>* out) {
  const std::string entry = normalizePattern(rawEntry);
  if (entry.empty() || entry[0] == '+' || entry[0] == '-' || entry[0] == '!') return;
  if (entry.find('*') != std::string::npos || entry.find('?') != std::string::npos) {
    std::vector<fs::path> all;
    collectAllRelativePaths(root, &all);
    std::vector<std::string> matched;
    for (const auto& path : all) {
      std::error_code ec;
      fs::path relPath = fs::relative(path, root, ec);
      const std::string rel = pathToPosix(relPath.generic_string());
      if (!wildcardMatch(entry, rel)) continue;
      if (fs::is_directory(path, ec)) {
        collectFilesByType(path, root, type, out);
      } else if (fs::is_regular_file(path, ec)) {
        collectFilesByType(path, root, type, out);
      }
    }
    return;
  }
  const fs::path target = (root / entry).lexically_normal();
  if (!pathInside(root.lexically_normal(), target)) return;
  std::error_code ec;
  if (fs::exists(target, ec)) collectFilesByType(target, root, type, out);
}

std::vector<std::string> collectCandidates(const fs::path& root, const std::string& type,
                                           const Json& manifest, bool manifestFound) {
  std::vector<std::string> files;
  const bool hasFields = hasManifestResourceFields(manifest, manifestFound);
  if (hasFields) {
    const Json* field = manifest.find(type);
    if (!field || !field->isArray()) return files;
    std::vector<std::string> entries;
    for (const auto& item : field->asArray()) {
      if (item.isString() && !item.asString().empty()) entries.push_back(item.asString());
    }
    if (entries.empty()) return files;
    for (const auto& entry : entries) expandManifestEntry(entry, type, root, &files);
    // Apply manifest override patterns (plain entries already include plain
    // matched files; override patterns filter the collected set).
    std::vector<std::string> overrides;
    for (const auto& entry : entries) {
      if (!entry.empty() && (entry[0] == '!' || entry[0] == '+' || entry[0] == '-')) {
        overrides.push_back(entry);
      }
    }
    if (!overrides.empty()) files = applyPatterns(files, overrides, root);
  } else {
    collectFilesByType(root / type, root, type, &files);
  }
  std::sort(files.begin(), files.end());
  files.erase(std::unique(files.begin(), files.end()), files.end());
  return files;
}

const std::optional<std::vector<std::string>>* filterFieldFor(const PackageSourceConfig& filter,
                                                              const std::string& type) {
  if (type == "extensions") return &filter.extensions;
  if (type == "skills") return &filter.skills;
  if (type == "prompts") return &filter.prompts;
  if (type == "themes") return &filter.themes;
  return nullptr;
}

std::vector<std::string> collectResourcesForType(const fs::path& root, const std::string& type,
                                                 const PackageSourceConfig* filter,
                                                 bool deltaMode,
                                                 const Json& manifest, bool manifestFound) {
  std::vector<std::string> candidates = collectCandidates(root, type, manifest, manifestFound);
  if (!filter) return candidates;
  const auto* field = filterFieldFor(*filter, type);
  if (!field) return candidates;
  if (filter->hasFilter && !filter->autoload) {
    if (!field->has_value()) return candidates;
    if (deltaMode) {
      return applyDeltaPatterns(candidates, **field, root);
    }
    // Standalone autoload=false entry: only explicit enable patterns activate
    // resources.
    std::vector<std::string> enabled;
    for (const auto& rawPattern : **field) {
      std::string pattern = normalizePattern(rawPattern);
      if (pattern.empty()) continue;
      const bool on = pattern[0] != '-' && pattern[0] != '!';
      if (pattern[0] == '+' || pattern[0] == '-' || pattern[0] == '!') pattern.erase(0, 1);
      if (!on) continue;
      for (const auto& file : candidates) {
        if (matchesPattern(fs::path(file), pattern, root) &&
            std::find(enabled.begin(), enabled.end(), file) == enabled.end()) {
          enabled.push_back(file);
        }
      }
    }
    return enabled;
  }
  if (!field->has_value()) return candidates;
  if (field->value().empty()) return {};
  return applyPatterns(candidates, field->value(), root);
}

void collectPackageResources(const fs::path& root, const PackageSourceConfig* filter, bool deltaMode,
                             PackageManagerResolution* resolution) {
  Json manifest = Json::object();
  bool manifestFound = false;
  readPiManifest(root, &manifest, &manifestFound);
  const struct {
    const char* type;
    std::vector<std::string>* target;
  } kinds[] = {{"extensions", &resolution->extensionPaths},
               {"skills", &resolution->skillPaths},
               {"prompts", &resolution->promptPaths}};
  for (const auto& kind : kinds) {
    const auto files = collectResourcesForType(root, kind.type, filter, deltaMode, manifest,
                                               manifestFound);
    for (const auto& file : files) kind.target->push_back(file);
  }
}

Json readPackageJsonObject(const fs::path& root, bool* ok) {
  *ok = false;
  bool readOk = false;
  std::string text = readTextFile(root / "package.json", &readOk);
  if (!readOk || text.empty()) return Json::object();
  std::string parseError;
  Json parsed = Json::parse(text, &parseError);
  if (!parseError.empty() || !parsed.isObject()) return Json::object();
  *ok = true;
  return parsed;
}

}  // namespace

bool isOfflineModeEnabled() {
  const char* value = std::getenv("PI_OFFLINE");
  if (!value || !*value) return false;
  const std::string lower = lowerAscii(trimAscii(value));
  return std::string(value) == "1" || lower == "true" || lower == "yes";
}

void parsePackageSettings(const Json& settings, const std::string& scope,
                          std::vector<PackageSourceConfig>* out) {
  if (!out || !settings.isObject()) return;
  const Json* packages = settings.find("packages");
  if (!packages || !packages->isArray()) return;
  for (const auto& item : packages->asArray()) {
    PackageSourceConfig cfg;
    cfg.scope = scope;
    if (item.isString()) {
      cfg.source = trimAscii(item.asString());
      if (cfg.source.empty()) continue;
      out->push_back(std::move(cfg));
      continue;
    }
    if (!item.isObject()) continue;
    cfg.source = trimAscii(item.stringOr("source"));
    if (cfg.source.empty()) continue;
    cfg.hasFilter = true;
    cfg.autoload = item.boolOr("autoload", true);
    bool has = false;
    cfg.extensions = parsePatternArray(&item, "extensions", &has);
    cfg.skills = parsePatternArray(&item, "skills", &has);
    cfg.prompts = parsePatternArray(&item, "prompts", &has);
    cfg.themes = parsePatternArray(&item, "themes", &has);
    out->push_back(std::move(cfg));
  }
}

bool readSettingsPackages(const fs::path& settingsPath, const std::string& scope,
                          std::vector<PackageSourceConfig>* out, std::string* error) {
  if (!out) return false;
  Json settings;
  if (!readSettingsObject(settingsPath, &settings, nullptr, error)) return false;
  parsePackageSettings(settings, scope, out);
  return true;
}

std::string normalizePackageSourceForSettings(const std::string& source,
                                              const fs::path& scopeBaseDir,
                                              const fs::path& cwd) {
  std::string parseError;
  ParsedSource parsed = parseSource(source, &parseError);
  if (!parseError.empty()) return trimAscii(source);
  if (parsed.kind != SourceKind::Local) return parsed.raw;
  const fs::path resolved = resolveLocalPath(parsed.localPath, cwd);
  std::error_code ec;
  fs::path rel = fs::relative(resolved, normalizeAbsolute(scopeBaseDir, scopeBaseDir), ec);
  if (ec) return resolved.generic_string();
  std::string text = rel.generic_string();
  if (text.empty()) text = ".";
  return text;
}

std::string packageIdentity(const std::string& source, const fs::path& cwd,
                            const fs::path& scopeBaseDir) {
  (void)cwd;
  return sourceIdentity(source, scopeBaseDir);
}

bool addPackageSourceToSettings(const fs::path& settingsPath, const fs::path& scopeBaseDir,
                                const fs::path& cwd, const std::string& source,
                                std::string* error) {
  Json settings;
  bool existed = false;
  if (!readSettingsObject(settingsPath, &settings, &existed, error)) return false;
  const std::string normalized = normalizePackageSourceForSettings(source, scopeBaseDir, cwd);
  const std::string newIdentity = sourceIdentity(source, cwd);
  Json packages = Json::array();
  if (const Json* existing = settings.find("packages"); existing && existing->isArray()) {
    packages = *existing;
  }
  bool changed = false;
  bool found = false;
  for (auto& item : packages.asArray()) {
    std::string itemSource;
    if (item.isString()) itemSource = item.asString();
    else if (item.isObject()) itemSource = item.stringOr("source");
    if (itemSource.empty()) continue;
    // Existing local sources are stored relative to scopeBaseDir; compare
    // their resolved absolute identities with the argument resolved from cwd.
    const std::string existingIdentity = sourceIdentity(itemSource, scopeBaseDir);
    // Local argument identity uses cwd; resolve both against cwd when existing
    // is local (a relative stored path is relative to scopeBaseDir though).
    bool matches = false;
    std::string argError;
    ParsedSource argParsed = parseSource(source, &argError);
    std::string exError;
    ParsedSource exParsed = parseSource(itemSource, &exError);
    if (argError.empty() && exError.empty() && argParsed.kind == SourceKind::Local &&
        exParsed.kind == SourceKind::Local) {
      matches = resolveLocalPath(argParsed.localPath, cwd) ==
                resolveLocalPath(exParsed.localPath, scopeBaseDir);
    } else {
      matches = existingIdentity == newIdentity;
    }
    if (!matches) continue;
    found = true;
    if (itemSource != normalized) {
      if (item.isObject()) item.set("source", Json(normalized));
      else item = Json(normalized);
      changed = true;
    }
    break;
  }
  if (!found) {
    packages.push(Json(normalized));
    changed = true;
  }
  if (!changed) return true;
  settings.set("packages", std::move(packages));
  return writeSettingsObject(settingsPath, settings, error);
}

bool removePackageSourceFromSettings(const fs::path& settingsPath, const fs::path& scopeBaseDir,
                                     const fs::path& cwd, const std::string& source,
                                     bool* changed, std::string* error) {
  if (changed) *changed = false;
  Json settings;
  bool existed = false;
  if (!readSettingsObject(settingsPath, &settings, &existed, error)) return false;
  if (!existed) return true;
  const Json* existing = settings.find("packages");
  if (!existing || !existing->isArray()) return true;
  std::string argError;
  ParsedSource argParsed = parseSource(source, &argError);
  const std::string newIdentity = sourceIdentity(source, cwd);
  Json packages = Json::array();
  bool removed = false;
  for (const auto& item : existing->asArray()) {
    std::string itemSource;
    if (item.isString()) itemSource = item.asString();
    else if (item.isObject()) itemSource = item.stringOr("source");
    if (itemSource.empty()) continue;
    bool matches = false;
    std::string exError;
    ParsedSource exParsed = parseSource(itemSource, &exError);
    if (argError.empty() && exError.empty() && argParsed.kind == SourceKind::Local &&
        exParsed.kind == SourceKind::Local) {
      matches = resolveLocalPath(argParsed.localPath, cwd) ==
                resolveLocalPath(exParsed.localPath, scopeBaseDir);
    } else {
      matches = sourceIdentity(itemSource, scopeBaseDir) == newIdentity;
    }
    if (matches) {
      removed = true;
      continue;
    }
    packages.push(item);
  }
  if (!removed) return true;
  settings.set("packages", std::move(packages));
  if (changed) *changed = true;
  return writeSettingsObject(settingsPath, settings, error);
}

std::vector<PackageListEntry> listConfiguredPackages(
    const std::vector<PackageSourceConfig>& configured, const PackageManagerOptions& options) {
  std::vector<PackageListEntry> result;
  for (const auto& cfg : configured) {
    const bool projectScope = cfg.scope == "project";
    if (projectScope && !options.projectTrusted) {
      // Read-only listing still shows configured project entries; resolution
      // refuses to access project storage when untrusted.
    }
    PackageListEntry entry;
    entry.source = cfg.source;
    entry.scope = cfg.scope.empty() ? "user" : cfg.scope;
    entry.filtered = cfg.hasFilter;
    entry.identity = sourceIdentity(cfg.source, scopeBaseDir(options, projectScope));
    std::string parseError;
    ParsedSource parsed = parseSource(cfg.source, &parseError);
    if (!parseError.empty()) {
      result.push_back(std::move(entry));
      continue;
    }
    const std::string installedPath = getInstalledPathForParsed(parsed, projectScope, options);
    entry.installedPath = installedPath;
    std::error_code ec;
    entry.installed = !installedPath.empty() && fs::exists(installedPath, ec);
    if (entry.installed) {
      bool pkgOk = false;
      Json pkg = readPackageJsonObject(fs::path(installedPath), &pkgOk);
      if (pkgOk) {
        entry.name = pkg.stringOr("name");
        entry.version = pkg.stringOr("version");
      }
    }
    result.push_back(std::move(entry));
  }
  return result;
}

std::vector<PackageResourceStatus> listPackageResources(
    const PackageSourceConfig& cfg, const PackageManagerOptions& options) {
  std::vector<PackageResourceStatus> result;
  const auto entries = listConfiguredPackages({cfg}, options);
  if (entries.empty() || !entries.front().installed ||
      entries.front().installedPath.empty()) {
    return result;
  }
  const fs::path root(entries.front().installedPath);
  Json manifest = Json::object();
  bool manifestFound = false;
  readPiManifest(root, &manifest, &manifestFound);
  const PackageSourceConfig* filter = cfg.hasFilter ? &cfg : nullptr;
  for (const auto& type : {std::string("extensions"), std::string("skills"),
                           std::string("prompts"), std::string("themes")}) {
    const auto candidates = collectCandidates(root, type, manifest, manifestFound);
    const auto enabled = collectResourcesForType(root, type, filter, false, manifest, manifestFound);
    for (const auto& file : candidates) {
      PackageResourceStatus status;
      status.type = type;
      status.path = file;
      std::error_code relEc;
      fs::path relPath = fs::relative(fs::path(file), root, relEc);
      status.relativePath = relEc ? fs::path(file).filename().generic_string()
                                  : relPath.generic_string();
      const fs::path filePath(file);
      if (type == "skills" && filePath.filename() == "SKILL.md") {
        status.display = filePath.parent_path().filename().string();
      } else {
        status.display = filePath.filename().string();
      }
      status.enabled = std::find(enabled.begin(), enabled.end(), file) != enabled.end();
      result.push_back(std::move(status));
    }
  }
  return result;
}

bool setPackageResourceEnabled(const fs::path& settingsPath, const std::string& source,
                               const std::string& type,
                               const std::string& resourceRelativePath, bool enabled,
                               std::string* error) {
  Json settings;
  bool existed = false;
  if (!readSettingsObject(settingsPath, &settings, &existed, error)) return false;
  const Json* packagesPtr = settings.find("packages");
  if (!packagesPtr || !packagesPtr->isArray()) {
    if (error) *error = "packages entry not found in settings";
    return false;
  }
  Json packages = *packagesPtr;
  const std::string rel = normalizePattern(resourceRelativePath);
  if (rel.empty()) {
    if (error) *error = "empty resource path";
    return false;
  }
  bool changed = false;
  for (auto& item : packages.asArray()) {
    std::string itemSource;
    if (item.isString()) itemSource = item.asString();
    else if (item.isObject()) itemSource = item.stringOr("source");
    if (trimAscii(itemSource) != trimAscii(source)) continue;
    Json obj = item.isObject() ? item : Json::object();
    obj.set("source", itemSource);
    Json array = Json::array();
    if (const Json* existing = obj.find(type); existing && existing->isArray()) {
      for (const auto& entry : existing->asArray()) {
        if (!entry.isString()) continue;
        std::string pattern = normalizePattern(entry.asString());
        std::string stripped = pattern;
        if (!stripped.empty() && (stripped[0] == '+' || stripped[0] == '-' || stripped[0] == '!')) {
          stripped.erase(0, 1);
        }
        if (stripped == rel) continue;
        array.push(entry.asString());
      }
    }
    array.push(std::string(enabled ? "+" : "-") + rel);
    obj.set(type, std::move(array));
    item = std::move(obj);
    changed = true;
    break;
  }
  if (!changed) {
    if (error) *error = "packages entry not found for " + source;
    return false;
  }
  settings.set("packages", std::move(packages));
  return writeSettingsObject(settingsPath, settings, error);
}

PackageManagerResolution resolveConfiguredPackages(
    const std::vector<PackageSourceConfig>& configured, const PackageManagerOptions& options) {
  PackageManagerResolution resolution;
  const bool offline = options.offline || isOfflineModeEnabled();
  PackageManagerOptions effective = options;
  effective.offline = offline;

  std::vector<PackageSourceConfig> projectConfigs;
  std::vector<PackageSourceConfig> userConfigs;
  for (const auto& cfg : configured) {
    if (cfg.scope == "project") projectConfigs.push_back(cfg);
    else userConfigs.push_back(cfg);
  }

  std::map<std::string, PackageSourceConfig> projectByIdentity;
  std::vector<std::string> projectOrder;
  for (const auto& cfg : projectConfigs) {
    const std::string id = sourceIdentity(cfg.source, scopeBaseDir(effective, true));
    if (projectByIdentity.find(id) == projectByIdentity.end()) {
      projectByIdentity[id] = cfg;
      projectOrder.push_back(id);
    }
  }
  std::map<std::string, PackageSourceConfig> userByIdentity;
  std::vector<std::string> userOrder;
  for (const auto& cfg : userConfigs) {
    const std::string id = sourceIdentity(cfg.source, scopeBaseDir(effective, false));
    if (userByIdentity.find(id) == userByIdentity.end()) {
      userByIdentity[id] = cfg;
      userOrder.push_back(id);
    }
  }

  struct ResolutionItem {
    PackageSourceConfig cfg;
    bool projectScope = false;
    const PackageSourceConfig* deltaFilter = nullptr;
  };
  std::vector<ResolutionItem> items;
  std::set<std::string> consumedUser;
  for (const auto& id : projectOrder) {
    const auto& projectCfg = projectByIdentity[id];
    if (projectCfg.hasFilter && !projectCfg.autoload &&
        userByIdentity.find(id) != userByIdentity.end()) {
      // Project autoload=false is a delta filter over the user package.
      ResolutionItem item;
      item.cfg = userByIdentity[id];
      item.projectScope = false;
      item.deltaFilter = &projectCfg;
      items.push_back(item);
      consumedUser.insert(id);
      continue;
    }
    ResolutionItem item;
    item.cfg = projectCfg;
    item.projectScope = true;
    items.push_back(item);
  }
  for (const auto& id : userOrder) {
    if (consumedUser.count(id) || projectByIdentity.find(id) != projectByIdentity.end()) continue;
    ResolutionItem item;
    item.cfg = userByIdentity[id];
    item.projectScope = false;
    items.push_back(item);
  }

  for (const auto& item : items) {
    const bool projectScope = item.projectScope;
    if (projectScope && !options.projectTrusted) {
      resolution.diagnostics.push_back("Project is not trusted; ignoring configured project package " +
                                       item.cfg.source);
      continue;
    }
    std::string parseError;
    ParsedSource parsed = parseSource(item.cfg.source, &parseError);
    if (!parseError.empty()) {
      resolution.diagnostics.push_back("Invalid package source " + item.cfg.source + ": " +
                                       parseError);
      continue;
    }
    const fs::path base = scopeBaseDir(effective, projectScope);
    std::string installedPath;
    if (parsed.kind == SourceKind::Local) {
      installedPath = resolveLocalPath(parsed.localPath, base).string();
    } else if (parsed.kind == SourceKind::Npm) {
      installedPath =
          (npmInstallRoot(effective, projectScope) / "node_modules" / fs::path(parsed.npm.name))
              .string();
    } else {
      installedPath =
          (gitInstallRoot(effective, projectScope) / parsed.host / parsed.path).string();
    }

    std::error_code ec;
    bool exists = !installedPath.empty() && fs::exists(installedPath, ec);
    if (!exists && parsed.kind != SourceKind::Local && !offline && options.autoInstall) {
      std::string installError;
      PackageManagerOptions installOptions = effective;
      bool ok = false;
      if (parsed.kind == SourceKind::Npm) {
        ok = installNpmSource(parsed, installOptions, projectScope, &installError);
      } else {
        ok = installGitSource(parsed, installOptions, projectScope, &installError);
      }
      if (!ok) {
        resolution.diagnostics.push_back("Failed to install package " + item.cfg.source + ": " +
                                         installError);
        PackageListEntry entry;
        entry.source = item.cfg.source;
        entry.scope = projectScope ? "project" : "user";
        entry.filtered = item.cfg.hasFilter;
        entry.identity = sourceIdentity(item.cfg.source, base);
        resolution.packages.push_back(std::move(entry));
        continue;
      }
      exists = fs::exists(installedPath, ec);
    } else if (!exists && parsed.kind == SourceKind::Local) {
      resolution.diagnostics.push_back("Package source not found: " + item.cfg.source);
      PackageListEntry entry;
      entry.source = item.cfg.source;
      entry.scope = projectScope ? "project" : "user";
      entry.filtered = item.cfg.hasFilter;
      entry.identity = sourceIdentity(item.cfg.source, base);
      entry.installedPath = installedPath;
      resolution.packages.push_back(std::move(entry));
      continue;
    }
    PackageListEntry entry;
    entry.source = item.cfg.source;
    entry.scope = projectScope ? "project" : "user";
    entry.filtered = item.cfg.hasFilter;
    entry.identity = sourceIdentity(item.cfg.source, base);
    entry.installedPath = installedPath;
    entry.installed = exists;
    if (exists) {
      bool pkgOk = false;
      Json pkg = readPackageJsonObject(fs::path(installedPath), &pkgOk);
      if (pkgOk) {
        entry.name = pkg.stringOr("name");
        entry.version = pkg.stringOr("version");
      }
      const size_t extensionCountBefore = resolution.extensionPaths.size();
      const PackageSourceConfig* filter = item.cfg.hasFilter ? &item.cfg : nullptr;
      if (item.deltaFilter) {
        // Collect base resources using the user entry filter (if any), then
        // apply the project delta patterns.
        collectPackageResources(fs::path(installedPath), filter, false, &resolution);
        Json manifest = Json::object();
        bool manifestFound = false;
        readPiManifest(fs::path(installedPath), &manifest, &manifestFound);
        for (const auto& kind : {std::string("extensions"), std::string("skills"),
                                 std::string("prompts")}) {
          std::vector<std::string>* target = kind == "extensions"
                                                  ? &resolution.extensionPaths
                                                  : (kind == "skills" ? &resolution.skillPaths
                                                                      : &resolution.promptPaths);
          const auto* field = filterFieldFor(*item.deltaFilter, kind);
          if (!field || !field->has_value()) continue;
          std::vector<std::string> filtered = applyDeltaPatterns(*target, **field,
                                                                 fs::path(installedPath));
          *target = std::move(filtered);
        }
      } else {
        collectPackageResources(fs::path(installedPath), filter, false, &resolution);
      }
      std::error_code changelogEc;
      const fs::path changelogPath = fs::path(installedPath) / "CHANGELOG.md";
      if (resolution.extensionPaths.size() > extensionCountBefore &&
          fs::is_regular_file(changelogPath, changelogEc)) {
        PackageChangelogEntry changelog;
        changelog.key = entry.name.empty() ? entry.identity : entry.name;
        changelog.name = entry.name.empty() ? item.cfg.source : entry.name;
        changelog.version = entry.version;
        changelog.changelogPath = changelogPath.string();
        resolution.changelogs.push_back(std::move(changelog));
      }
    }
    resolution.packages.push_back(std::move(entry));
  }
  return resolution;
}

bool installPackageSource(const std::string& source, bool localScope,
                          const PackageManagerOptions& options, std::string* error) {
  if (localScope && !options.projectTrusted) {
    if (error) *error = "Project is not trusted; refusing to access project package storage";
    return false;
  }
  std::string parseError;
  ParsedSource parsed = parseSource(source, &parseError);
  if (!parseError.empty()) {
    if (error) *error = parseError;
    return false;
  }
  try {
    if (parsed.kind == SourceKind::Local) {
      const fs::path resolved = resolveLocalPath(parsed.localPath, options.cwd);
      std::error_code ec;
      if (!fs::exists(resolved, ec)) {
        if (error) *error = "Path does not exist: " + resolved.string();
        return false;
      }
      return true;
    }
    if (parsed.kind == SourceKind::Npm) {
      return installNpmSource(parsed, options, localScope, error);
    }
    return installGitSource(parsed, options, localScope, error);
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

bool removePackageSource(const std::string& source, bool localScope,
                         const PackageManagerOptions& options, bool* removed,
                         std::string* error) {
  if (removed) *removed = false;
  if (localScope && !options.projectTrusted) {
    if (error) *error = "Project is not trusted; refusing to access project package storage";
    return false;
  }
  std::string parseError;
  ParsedSource parsed = parseSource(source, &parseError);
  if (!parseError.empty()) {
    if (error) *error = parseError;
    return false;
  }
  try {
    if (parsed.kind == SourceKind::Local) {
      if (removed) *removed = true;
      return true;
    }
    if (parsed.kind == SourceKind::Npm) {
      if (!removeNpmSource(parsed, options, localScope, error)) return false;
      if (removed) *removed = true;
      return true;
    }
    if (!removeGitSource(parsed, options, localScope, error)) return false;
    if (removed) *removed = true;
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

bool updateConfiguredPackages(const std::optional<std::string>& source,
                              const PackageManagerOptions& options,
                              std::vector<std::string>* updated,
                              std::vector<std::string>* diagnostics, std::string* error) {
  PackageManagerOptions effective = options;
  effective.offline = options.offline || isOfflineModeEnabled();
  // Load configured packages from settings files.
  std::vector<PackageSourceConfig> configured;
  std::string readError;
  if (!readSettingsPackages(options.userDir / "settings.json", "user", &configured, &readError)) {
    if (error) *error = readError;
    return false;
  }
  if (options.projectTrusted) {
    std::vector<PackageSourceConfig> projectConfigured;
    if (!readSettingsPackages(options.cwd / ".pi" / "settings.json", "project", &projectConfigured,
                              &readError)) {
      if (error) *error = readError;
      return false;
    }
    configured.insert(configured.end(), projectConfigured.begin(), projectConfigured.end());
  }
  struct UpdateItem {
    PackageSourceConfig cfg;
    bool projectScope = false;
  };
  std::vector<UpdateItem> items;
  // Match source identity: argument resolved relative cwd, configured local
  // resolved relative its scope base.
  auto matchesArgument = [&](const PackageSourceConfig& cfg, bool projectScope) {
    if (!source.has_value()) return true;
    const std::string arg = *source;
    if (trimAscii(arg) == trimAscii(cfg.source)) return true;
    const std::string cfgId = sourceIdentity(cfg.source, scopeBaseDir(effective, projectScope));
    const std::string argId = sourceIdentity(arg, effective.cwd);
    return cfgId == argId;
  };
  for (const auto& cfg : configured) {
    const bool projectScope = cfg.scope == "project";
    if (projectScope && !options.projectTrusted) continue;
    if (!matchesArgument(cfg, projectScope)) continue;
    items.push_back({cfg, projectScope});
  }
  if (source.has_value() && items.empty()) {
    if (error) *error = "No matching package found for " + *source;
    return false;
  }
  for (const auto& item : items) {
    std::string parseError;
    ParsedSource parsed = parseSource(item.cfg.source, &parseError);
    if (!parseError.empty()) {
      if (diagnostics) diagnostics->push_back("Invalid package source " + item.cfg.source + ": " +
                                               parseError);
      continue;
    }
    if (parsed.kind == SourceKind::Local) {
      // Local sources have no remote update; still ensure the path exists.
      std::error_code ec;
      if (!fs::exists(resolveLocalPath(parsed.localPath,
                                       scopeBaseDir(effective, item.projectScope)),
                      ec)) {
        if (diagnostics) diagnostics->push_back("Package source not found: " + item.cfg.source);
      }
      continue;
    }
    if (effective.offline) continue;
    std::string updateError;
    bool changed = false;
    bool ok = false;
    if (parsed.kind == SourceKind::Npm) {
      if (parsed.npm.pinned) continue;
      const fs::path installed = npmInstallRoot(effective, item.projectScope) / "node_modules" /
                                 fs::path(parsed.npm.name);
      const bool existedBefore = fs::exists(installed);
      std::string beforeVersion;
      if (existedBefore) {
        bool pkOk = false;
        Json pkg = readPackageJsonObject(installed, &pkOk);
        if (pkOk) beforeVersion = pkg.stringOr("version");
      }
      std::string installSpec = parsed.npm.version.empty()
                                    ? parsed.npm.name + "@latest"
                                    : parsed.npm.spec;
      try {
        ParsedSource npmParsed = parsed;
        npmParsed.npm.spec = installSpec;
        ok = installNpmSource(npmParsed, effective, item.projectScope, &updateError);
      } catch (const std::exception& e) {
        ok = false;
        updateError = e.what();
      }
      if (ok) {
        std::string afterVersion;
        if (fs::exists(installed)) {
          bool pkOk = false;
          Json pkg = readPackageJsonObject(installed, &pkOk);
          if (pkOk) afterVersion = pkg.stringOr("version");
        }
        changed = !existedBefore || beforeVersion != afterVersion;
      }
    } else {
      ok = updateGitSource(parsed, effective, item.projectScope, &changed, &updateError);
    }
    if (!ok) {
      if (diagnostics) diagnostics->push_back("Failed to update " + item.cfg.source + ": " +
                                               updateError);
      continue;
    }
    if (changed) {
      if (updated) updated->push_back(item.cfg.source);
      if (diagnostics) diagnostics->push_back("Updated " + item.cfg.source);
    }
  }
  return true;
}

}  // namespace pi::runtime::detail
