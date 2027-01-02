# Changelog

## [Unreleased]

### Added

- QuickJS extension compatibility: `@earendil-works/chord` (and legacy `@mariozechner/chord` alias) public subpaths now resolve to placeholder virtual modules that throw `ERR_PI_UNSUPPORTED` with structured `api`/`packageName`/`hint` diagnostics pointing to `--extension-runtime node`; `pi:unsupported` exports `UNSUPPORTED_PACKAGES` and documents the chord boundary.

### Changed

- Kept `pi-durable`/`pi-telemetry` virtual-export shims (no native durable engine or telemetry metrics store); documented chord as intentionally unsupported in QuickJS.
- Kept the existing QuickJS/Node-auto extension runtime strategy after evaluating a full Node + per-plugin `vm` migration; no runtime behavior change.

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
