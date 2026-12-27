#pragma once

#include <string>

#include "js_module.hpp"

namespace pi::runtime::detail {

// Registers the virtual modules and host JS bootstrap used by the QuickJS
// pi-agent extension host (typebox, pi-ai/pi-agent-core/pi-tui/pi-coding-agent,
// Node built-in subset and aliases).
void registerPiExtVirtualModules(js::VirtualModules& modules);

// Source of the host bootstrap evaluated after piHost is installed. It defines
// globalThis.__pi_create_api and helper functions used by PiExtHost.
const std::string& piExtBootstrapSource();

}  // namespace pi::runtime::detail
