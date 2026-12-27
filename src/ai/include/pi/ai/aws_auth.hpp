#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace pi::ai {

// Resolved AWS credentials. `expirationMs` is 0 for non-expiring credentials.
struct AwsCredentials {
  std::string accessKeyId;
  std::string secretAccessKey;
  std::string sessionToken;
  int64_t expirationMs = 0;

  bool expiresWithin(int64_t nowMs, int64_t marginMs) const;
};

// Clear the in-process temporary credentials cache (tests/config reload).
void clearAwsCredentialCache();

// Resolve credentials following the AWS SDK default provider chain used by pi:
// explicit profile / AWS_PROFILE -> shared config and credentials profiles
// (static keys, assume-role via source_profile / credential_source, web identity,
// credential_process, login_session, SSO cache), environment keys, web identity
// token file, ECS container credentials, then EC2 IMDSv2.
//
// `env` is a provider-scoped environment overlay (e.g. credential.env), with
// process environment used as fallback.
bool resolveAwsCredentials(const std::map<std::string, std::string>& env,
                           const std::string& explicitProfile, const std::string& region,
                           AwsCredentials* out, std::string* error);

// Region lookup: explicit argument > AWS_REGION > AWS_DEFAULT_REGION >
// shared config profile region > default fallback.
std::string resolveAwsRegion(const std::map<std::string, std::string>& env,
                             const std::string& explicitProfile,
                             const std::string& explicitRegion = "");
std::string resolveAwsProfileRegion(const std::string& profile,
                                    const std::map<std::string, std::string>& env);

// Sign a request with AWS Signature Version 4. Returns the complete header list
// ready to send (includes Host, x-amz-date, optional x-amz-security-token, and
// Authorization). Existing Authorization / x-amz-* signing headers are replaced.
std::vector<std::pair<std::string, std::string>> signAwsRequest(
    const std::string& method, const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers,
    const std::string& body, const AwsCredentials& credentials, const std::string& region,
    const std::string& service);

// Parse an RFC 3339 timestamp into Unix milliseconds; 0 when invalid.
int64_t parseAwsTimestampMs(const std::string& text);

}  // namespace pi::ai
