#pragma once

#include <string>

#include "pi/ai/adapter.hpp"
#include "pi/ai/http.hpp"

namespace pi::ai {

class StreamClient {
 public:
  StreamClient() = default;

  struct Result {
    bool ok = false;
    AssistantMessage message;
    std::string error;
  };

  struct RequestHooks {
    // Called with the built HTTP request before it is sent. May rewrite
    // `body`/`headers`/`url`; throwing aborts the request with an error.
    std::function<void(PreparedRequest&)> beforeSend;
    // Called when response headers arrive (before body processing); throwing
    // aborts the request.
    std::function<void(long status, const std::vector<std::pair<std::string, std::string>>& headers)> onHeaders;
  };

  // Runs one streaming request synchronously. Events are delivered on the
  // calling thread while the SSE stream is consumed.
  Result stream(const ProviderConfig& provider, const Model& model, const StreamRequest& request,
                const StreamEventSink& sink = {}, const HttpOptions& httpOptions = HttpOptions(),
                const RequestHooks& hooks = RequestHooks());

  // Cancel support: if the sink throws a CancelException, the transfer aborts
  // and Result.ok is false with error "aborted".
  struct CancelException {};
};

}  // namespace pi::ai
