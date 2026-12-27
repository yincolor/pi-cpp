#pragma once

#include <string>
#include <vector>

namespace pi::runtime {

// P0-5 CLI + `--mode rpc`.
std::string layerVersion();

int runCli(int argc, char** argv);

struct RpcRunOptions {
  std::string agentDir;
  std::string provider;
  std::string model;
  std::string cwd;
  bool noSession = false;
  bool noExtensions = false;
  bool noMcp = false;
};

int runRpcMode(const RpcRunOptions& options);

}  // namespace pi::runtime
