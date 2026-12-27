#pragma once

#include <string>

#include "config.hpp"

namespace pi::runtime::detail {

// Minimal interactive FTXUI client. Bridges an existing `--mode rpc` child
// process, reusing session persistence, agent events, slash commands,
// extension commands/UI, and MCP/packages through the RPC protocol.
int runTui(const CliOptions& options, const std::string& executablePath);

}  // namespace pi::runtime::detail
