# Changelog

## [Unreleased]

### Added

- pi-cpp native plugin API v0.1 (virtual module `pi-cpp`, `definePlugin({name, setup(api)})`) for the embedded QuickJS runtime, with explicit host capabilities on `ctx`: `fs` (readText/writeText/exists/readdir), `env.get`, `exec` and `http.fetch` (asynchronous host calls, see below), `ui` (notify/confirm/select/input/editor/status/widget/editor text/working state), `session` (entries/usage/name/label), logging and event mapping. Includes a lightweight `schema` JSON Schema builder (replacing TypeBox), tool `exposure`/`namespace`/prompt metadata, full lifecycle hook semantics (tool before/after, message/input/context, provider request/headers/response, resources discover, turn boundary), flags, provider/MCP registration, `sendMessage`/`sendUserMessage`, and session usage recording. Plugins load from `.pi-cpp/plugins/`, `<agentDir>/plugins/` (project trust gated), explicit `-e` paths and packages. See `docs/plugins.md`.
- Asynchronous host call protocol: `pluginHost.callAsync(kind, op, params) -> Promise` (internal bridge) runs blocking host operations (`plugin.exec`, `plugin.http.request`) on a host worker thread and settles the promise on the loop thread via `JsLoop::PromiseResolver`. `ctx.exec` and `ctx.http.fetch` now use it, so awaiting I/O no longer blocks plugin timers or callbacks; the execution watchdog budget pauses while a promise is awaited and resumes afterwards.
- Plugin load profiling: `PI_CPP_PLUGIN_PROFILE=1` prints a per-stage timing breakdown (discover/setup/bootstrap/import/apply/snapshots, TS transpile and QuickJS bytecode cache stats, and the five slowest plugins) to stderr.
- Plugin execution watchdog (`PI_CPP_PLUGIN_TIMEOUT_MS`, default 30000 ms, `0` disables, max 3600000): module load/factory, tool/command calls, hook/event dispatch and UI/render callbacks are interrupted on timeout with `JavaScript execution timed out after N ms (possible infinite loop)`; microtask/timer pumps and late promise continuations are bounded too, and the runtime stays usable after an interrupted callback.
- OAuth device-code notifications gained optional `verificationUriComplete` (`pi/runtime/auth.hpp`): the Radius device flow validates and carries `verification_uri_complete` while keeping `verificationUri` as the plain address; the CLI/TUI open the complete URL when present.
- Bash tool timeout now reports a shell that exited before the deadline when background processes kept writing output: `Command timed out after N seconds. The shell exited with code X after Y seconds, but background processes it started kept writing output until the timeout.` (POSIX watches the shell pid with `waitid(..., WNOWAIT)`).

### Changed

- Scope frozen as a self-owned lean C++ harness (`docs/scope.md`): RPC is the primary external API, pi 1.12 is a historical reference only; all providers/OAuth, MCP, context files, packages/codemode/tool_search and the pi-cpp plugin API stay.
- Single config root replaces the previous split: `$XDG_CONFIG_HOME/pi-cpp` (default `~/.config/pi-cpp`) on Unix and `%APPDATA%\pi-cpp` on Windows, overridable via `PI_CPP_AGENT_DIR`; `~/.pi/agent`, `~/.config/.pi-cpp` and `PI_CODING_AGENT_DIR` are no longer read. The session-dir environment variable is now `PI_CPP_SESSION_DIR`; project-local configuration/resources live only under `.pi-cpp/` (project `.pi/` is no longer scanned).
- Internal plugin subsystem naming is fully pi-cpp-owned: `src/runtime/src/pi_ext/` → `src/runtime/src/plugins/` (`PluginHost`, `plugin_host.*`, `plugin_codemode_worker.*`, `plugin_sqlite.*`, `plugin_virtual_modules.*`), test `ctest` name `pi_ext` → `plugins` (`tests/test_plugins.cpp`, target `pi-cpp-test-plugins`), embedded resource header `plugin_js_sources.hpp`, cache directory `<agentDir>/cache/plugins/`, session custom entry types `pi-cpp.tool-search-loaded` / `pi-cpp.virtual-model-state`, and JS bridge globals `pluginHost` / `__pi_cpp_*`.
- Plugin resources moved to `resources/plugins/host_bootstrap.js` + `resources/plugins/modules/PiCpp.js`, embedded by `cmake/generate_plugin_js_header.cmake` into `plugin_js_sources.hpp` (`kBootstrap` / `kPiCpp`); this restores the host bootstrap resource required for clean builds.
- Package manifests use pi-cpp-owned fields: `package.json` declares `"pi-cpp": {"plugins": [...], "skills": [...], "prompts": [...]}` (legacy `"pi"` object rejected with a migration diagnostic; default discovery uses `plugins/`); settings `packages[]` filters use `plugins`/`skills`/`prompts` and `pi-cpp config` manages package plugin resources from `plugins/`; the native package CLI reads `pi-cpp-package.json` with `resources.plugins` (legacy `pi-package.json` and `resources.extensions` rejected). Example packages migrated to the new manifest and plugin API.
- Default User-Agent is now `pi-cpp/0.1.0`; emulated package versions stay `1.12.0` for protocol compatibility (provider mandated UAs unchanged).
- Google AI Ultra sign-in error text is now "Please sign in again."; Google manual redirect parsing shares `authorizationCodeFromRedirect()`.
- CLI/settings terminology unified on `plugins`: `--plugin <path|builtin:name>` / `--no-plugins` replace `--extension`/`-e` and `--no-extensions`/`-ne`; `pi-cpp plugins list|info|validate` replaces the `extensions` subcommand; settings resource list `extensions` → `plugins` (legacy key emits a migration diagnostic and is ignored); `pi config` resource types/writes, `warnings` default key, verbose `plugins=` output, plugin diagnostics (`pi-cpp: plugins:` / `plugin-profile:`) and packages resource/filter types now use `plugins`. Legacy flags/subcommand exit with explicit migration errors. RPC event names (`extension_ui_request` etc.) remain unchanged.
- README/docs rewritten around the current architecture, plugin API, package formats and acceptance flow; obsolete parity runbooks/gap pages replaced with current capability/limitation docs.

### Removed

- System Node.js extension backend removed: deleted `node_backend.*`, the `--extension-runtime quickjs|node|auto` option, `PI_EXTENSION_RUNTIME`, settings `extensionRuntime`, `PI_NODE_EXECUTABLE`, `pi.runtime == "node"` / `.node` addon detection and automatic Node fallback. QuickJS is the only plugin runtime; failing plugins are skipped with diagnostics.
- Legacy pi extension compatibility layer removed: all old virtual modules/resources (pi-ai/pi-agent-core/pi-coding-agent/pi-tui/pi-durable/pi-telemetry/pi-mcp/pi-images/pi-schema/typebox/codemode/RPC SDK, ~193 JS resources), `unsupported.js`, embedded `third_party/node-js` punycode/minimatch modules and their CMake generation blocks; `.pi-cpp/extensions` / `<agentDir>/extensions` discovery and the default-export function loader removed (plugins require `definePlugin` from `pi-cpp`).
- `packages` npm source handling removed (`npm:` returns an explicit error) along with git-package `npm install` dependency steps; only local directories and git sources remain.
- Upstream parity/validation tooling and historical docs removed as part of the scope freeze: `scripts/install_pi_baseline.sh`, `compare_rpc.py`, `check_rpc_schema.py`, `audit_pi_ext_exports.py`, `smoke_pi_examples.py`, `smoke_pi_mcp_runtime.py`, `smoke_pi_npm.py`, `real_provider_e2e.py`, `.github/workflows/real-provider.yml`, `tests/fixtures/rpc-baseline/`, `tests/fixtures/node-compat/`, `rpc_client_fixture.js`, old ctest entries (`rpc_upstream_parity`/`smoke_pi_examples`/`audit_pi_ext_exports`), `tests/rpc_test.py` cases tied to the removed APIs, and obsolete docs (`docs/parity-status-2026-12-29.md`, `docs/parity-audit-2026-12-28.md`, `GAPS.md`, `docs/plan-quickjs-extensions.md`, `Done.md`, `docs/pi-extensions.md`, `docs/node-compat.md`, `docs/extensions.md`, `docs/extension-events.md`); ctest count 23 → 20.

## [0.1.0] - 2026-12-31

### Added

- C++17 runtime for the pi coding agent with provider adapters, agent loop, sessions, compaction, retry, MCP, packages, and QuickJS/Node extension host.
- Built-in `fd` and `ripgrep` binaries with tool output snapshot tests and release packaging.
- Real-provider `--dry-run` and MCP runtime dry-run flows, terminal acceptance matrix, and acceptance runbook.
- pi-messages request diagnostics (`debug=1`) and request-level `onPayload` hooks.
- Structured tool result propagation and Node compatibility additions for `watch`, crypto, TLS, and child process runtime support.
- Crash recording (`pi/runtime/crash_log.hpp`, `agentDir/crashes.json`): `std::terminate` + fatal-signal handlers, next-start notice, and crash records included in `/bug` reports (secret-redacted).
- Installable C++ SDK: `cmake --install` exports five-layer public headers, the `ai/agent/tools/session` static libraries, vendored archives, a `find_package(pi-cpp)` package config and pkg-config file; `CMakePresets.json` presets (dev/release/ci).
- New tests: `catalog`/`config` unit tests, behavioral `evals` suite, `models_refresh`/`smoke_pi_examples`/`audit_pi_ext_exports` wired into CTest, and `mock_remote_mcp` protocol + end-to-end OAuth tests extracted from `tmp/mock-remote-mcp`.
- CI jobs: `sanitizer` (ASan+UBSan portable tests), `coverage` (gcov/lcov via `scripts/coverage.sh`), `benchmark` (baseline recording via `scripts/bench.py`, no thresholds).

### Changed

- Built-in model catalog parsing now processes each provider slice separately instead of building one full catalog DOM, and `Model.raw` stores only compact compatibility extensions; the canonical full model JSON is reconstructed via `modelToFullJson()`.
- `ModelRegistry` now shares immutable provider entries (`addSharedProvider`, copy-on-write replacement on mutation), and active runtime provider snapshots use `copyProviderMetadata()` to avoid copying model catalogs.
- Fixed an RPC startup deadlock: the `project_trust` extension event is now emitted after the synchronous `session_start` dispatch (startup and reload); handlers awaiting `ctx.ui.*` dialogs no longer stall the command loop.
- Model-level `headers` in models.json now support `null` to suppress existing default headers (upstream `ProviderHeaders`/Mistral `applyMistralHeaderOverrides` semantics).
- `scripts/smoke_pi_examples.py` now answers `extension_ui_request` dialogs so extensions using `ctx.ui.select` (e.g. the project-trust example) no longer hang the smoke run.
