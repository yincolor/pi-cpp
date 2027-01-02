#include "plugin_virtual_modules.hpp"

#include <string>

namespace pi::runtime::detail {

namespace {

// Embedded plugin JS sources (generated from resources/plugins).
#include "plugin_js_sources.hpp"

}  // namespace

const std::string& pluginRuntimePreludeSource() {
  static const std::string source(kRuntimePrelude);
  return source;
}

const std::string& pluginHostBootstrapSource() {
  static const std::string source(kBootstrap);
  return source;
}

void registerPluginVirtualModules(js::VirtualModules& modules) {
  // pi-cpp native plugin API (own contract; independent of pi compatibility).
  modules.addSource("pi-cpp", kPiCpp);
}

}  // namespace pi::runtime::detail
