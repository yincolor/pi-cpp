# Third-party / derived notices for resources/pi_ext_js

- `unsupported.js`: compatibility matrices adapted from pi-rust
  (`crates/pi-js/src/unsupported.rs`, `crates/pi-js/src/resolve`, `crates/pi-js/src/node/builtins.rs`),
  MIT License, Copyright pi-rust contributors. Rewritten for pi-cpp's QuickJS host.
- Node built-in and pi-agent virtual module JS snippets in
  `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp` are original pi-cpp reimplementations,
  informed by Node.js stdlib behavior (MIT) and pi 1.11 / pi-rust source (MIT).
- `quickjs-ng` (MIT): fetched by CMake FetchContent at configure time (`cmake/quickjs.cmake`, v0.16.2, SHA256 pinned); upstream unpatched source, license included in the fetched tree.
