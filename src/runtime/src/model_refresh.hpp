#pragma once

#include <map>
#include <string>
#include <vector>

namespace pi::runtime::detail {

struct ModelCatalogRefreshResult {
  bool ok = false;
  std::string error;
  int refreshed = 0;
  std::vector<std::string> warnings;
  std::map<std::string, std::string> errors;
};

// Refresh remote pi.dev model catalogs for configured built-in providers and
// merge the result into <agentDir>/models-store.json (ETag/Last-Modified
// aware). Network failures for one provider do not abort other providers.
ModelCatalogRefreshResult refreshModelCatalogs(const std::string& agentDir,
                                               const std::string& cwd,
                                               int timeoutMs = 15000);

}  // namespace pi::runtime::detail
