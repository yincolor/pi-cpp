#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace pi::ai {

// A Google Cloud access token plus the quota/billing project to send in
// `x-goog-user-project`, if any.
struct GoogleVertexToken {
  std::string accessToken;
  std::string quotaProject;
};

// True when the credential file exists (explicit GOOGLE_APPLICATION_CREDENTIALS
// or the gcloud well-known location). Mirrors upstream hasVertexAdcCredentials.
bool hasGoogleVertexAdcCredentials(const std::map<std::string, std::string>& env,
                                   std::string* resolvedPath = nullptr);

// Resolve an access token from Application Default Credentials:
// GOOGLE_APPLICATION_CREDENTIALS, the gcloud well-known file, or the GCE
// metadata server. Supports authorized_user and service_account JSON files.
// Results are cached in-process until shortly before expiry.
bool fetchGoogleVertexToken(const std::map<std::string, std::string>& env,
                            GoogleVertexToken* out, std::string* error);

// Exposed for tests: clear the in-process ADC token cache.
void clearGoogleVertexTokenCache();

}  // namespace pi::ai
