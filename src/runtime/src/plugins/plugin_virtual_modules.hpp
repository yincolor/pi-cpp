#pragma once

#include <string>

#include "js_module.hpp"

namespace pi::runtime::detail {

// Registers the virtual modules used by the QuickJS plugin host (`pi-cpp`).
void registerPluginVirtualModules(js::VirtualModules& modules);

// Source of the standard runtime prelude evaluated before the host bootstrap
// (curated TextEncoder/TextDecoder, URL, AbortController, console, timers,
// structuredClone, btoa/atob and Intl fallback for the QuickJS context).
const std::string& pluginRuntimePreludeSource();

// Source of the host bootstrap evaluated after pluginHost is installed. It
// defines the internal dispatch/call helpers used by PluginHost and PiCpp.js.
const std::string& pluginHostBootstrapSource();

}  // namespace pi::runtime::detail
