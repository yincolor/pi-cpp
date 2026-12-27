#pragma once

namespace pi::runtime::detail {

// Entry point for `pi-cpp mcp ...` (argv[1] == "mcp").
int runMcpCli(int argc, char** argv);

}  // namespace pi::runtime::detail
