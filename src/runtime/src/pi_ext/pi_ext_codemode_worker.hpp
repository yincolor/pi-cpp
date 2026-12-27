#pragma once

namespace pi::runtime::detail {

// JavaScript source evaluated in an isolated QuickJS runtime for codemode jobs.
// It provides globalThis.__pi_run_codemode_job(input), which executes user code
// with a restricted tool proxy and returns { value, hasValue, logs, toolCalls }.
const char* piExtCodemodeWorkerSource();

}  // namespace pi::runtime::detail
