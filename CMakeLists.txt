cmake_minimum_required(VERSION 3.15)

set(PI_CPP_PACKAGE_VERSION "0.1.0" CACHE STRING "pi-cpp package/release version")
project(pi_cpp VERSION ${PI_CPP_PACKAGE_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(PI_CPP_BUILD_TESTS "Build pi-cpp tests" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

include(GNUInstallDirs)
find_package(Threads REQUIRED)
find_package(CURL REQUIRED)

if(MSVC)
  # Keep Windows SDK min/max macros from breaking std::min/std::max and avoid
  # noisy CRT deprecation warnings while preserving standard C++17 behavior.
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# ---------------------------------------------------------------------------
# Third-party dependencies
#   - simdjson / Asio / FTXUI / SQLite: fetched via CMake FetchContent (see cmake/)
#   - reproc / ts-strip / node-js / ...: vendored under third_party/
# ---------------------------------------------------------------------------

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/simdjson.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/asio.cmake)

# reproc (C) + reproc++ (C++)
set(REPROC++ ON CACHE BOOL "" FORCE)
set(REPROC_TEST OFF CACHE BOOL "" FORCE)
set(REPROC_EXAMPLES OFF CACHE BOOL "" FORCE)
set(REPROC_INSTALL OFF CACHE BOOL "" FORCE)
set(REPROC_WARNINGS OFF CACHE BOOL "" FORCE)
set(REPROC_TIDY OFF CACHE BOOL "" FORCE)
set(REPROC_SANITIZERS OFF CACHE BOOL "" FORCE)
set(REPROC_OBJECT_LIBRARIES OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/reproc EXCLUDE_FROM_ALL)

# quickjs-ng (MIT) - embedded JavaScript engine for pi-agent extensions
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/quickjs.cmake)

# SQLite amalgamation (public domain) - durable extension storage
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/sqlite.cmake)

# ts-strip: C++17 TypeScript type stripper (pi-cpp-js type translation)
add_subdirectory(third_party/ts-strip)

# ---------------------------------------------------------------------------
# Native search backends vendored from mtgrep / fnd (Linux only, AGPL-3.0)
# ---------------------------------------------------------------------------
set(PI_CPP_HAVE_NATIVE_SEARCH OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig QUIET)
  find_package(ZLIB QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(PI_MTGREP_PCRE2 QUIET IMPORTED_TARGET libpcre2-8)
    pkg_check_modules(PI_MTGREP_LZMA QUIET IMPORTED_TARGET liblzma)
    pkg_check_modules(PI_FND_URING QUIET IMPORTED_TARGET liburing)
    find_library(PI_JEMALLOC_LIB NAMES jemalloc)
    if(PI_MTGREP_PCRE2_FOUND AND PI_MTGREP_LZMA_FOUND AND ZLIB_FOUND AND
       PI_FND_URING_FOUND AND PI_JEMALLOC_LIB)
      set(PI_CPP_HAVE_NATIVE_SEARCH ON)
      add_library(pi_mtgrep_core STATIC
        third_party/mtgrep/src/util.c
        third_party/mtgrep/src/simd.c
        third_party/mtgrep/src/glob.c
        third_party/mtgrep/src/regex.c
        third_party/mtgrep/src/engine.c
        third_party/mtgrep/src/unicode_tables.c
        third_party/mtgrep/src/ignore.c
        third_party/mtgrep/src/output.c
        third_party/mtgrep/src/search.c
        third_party/mtgrep/src/cli.c
        third_party/mtgrep/src/traverse.c
      )
      set_target_properties(pi_mtgrep_core PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)
      target_include_directories(pi_mtgrep_core PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/src)
      target_compile_definitions(pi_mtgrep_core PUBLIC
        _GNU_SOURCE MTGREP_ENABLE_SIMD=1)
      target_compile_options(pi_mtgrep_core PRIVATE
        $<$<C_COMPILER_ID:GNU,Clang>:-w>)
      target_link_libraries(pi_mtgrep_core PUBLIC
        PkgConfig::PI_MTGREP_PCRE2 PkgConfig::PI_MTGREP_LZMA ZLIB::ZLIB
        Threads::Threads m ${CMAKE_DL_LIBS})

      set(MTGREP_EMBED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/mtgrep_embedded.h")
      add_custom_command(
        OUTPUT "${MTGREP_EMBED_HEADER}"
        COMMAND ${CMAKE_COMMAND}
                -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep
                -DOUTPUT=${MTGREP_EMBED_HEADER}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/cmake/EmbedFiles.cmake
        DEPENDS
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/cmake/EmbedFiles.cmake
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/docs/mtgrep.1
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/completions/mtgrep.bash
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/completions/_mtgrep
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party/mtgrep/completions/mtgrep.fish
        VERBATIM)
      add_custom_target(pi_mtgrep_embed DEPENDS "${MTGREP_EMBED_HEADER}")
      add_executable(mtgrep third_party/mtgrep/src/main.c)
      add_dependencies(mtgrep pi_mtgrep_embed)
      set_target_properties(mtgrep PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
      target_include_directories(mtgrep PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
      target_compile_options(mtgrep PRIVATE
        $<$<C_COMPILER_ID:GNU,Clang>:-w>)
      target_link_libraries(mtgrep PRIVATE pi_mtgrep_core)

      add_library(pi_fnd_core STATIC
        third_party/fnd/src/util.c
        third_party/fnd/src/fastscan.c
        third_party/fnd/src/glob.c
        third_party/fnd/src/regex.c
        third_party/fnd/src/expr.c
        third_party/fnd/src/cli.c
        third_party/fnd/src/ignore.c
        third_party/fnd/src/queue.c
        third_party/fnd/src/output.c
        third_party/fnd/src/uring.c
        third_party/fnd/src/traverse.c
      )
      set_target_properties(pi_fnd_core PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)
      target_include_directories(pi_fnd_core PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fnd/src)
      target_compile_definitions(pi_fnd_core PUBLIC _GNU_SOURCE FND_ENABLE_SIMD=1)
      target_compile_options(pi_fnd_core PRIVATE
        $<$<C_COMPILER_ID:GNU,Clang>:-w>)
      target_link_libraries(pi_fnd_core PUBLIC
        PkgConfig::PI_FND_URING PkgConfig::PI_MTGREP_PCRE2 Threads::Threads
        ${PI_JEMALLOC_LIB})

      add_executable(fnd third_party/fnd/src/main.c)
      set_target_properties(fnd PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
      target_compile_options(fnd PRIVATE
        $<$<C_COMPILER_ID:GNU,Clang>:-w>)
      target_link_libraries(fnd PRIVATE pi_fnd_core)
      install(TARGETS mtgrep fnd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    else()
      message(STATUS "Native search backends disabled: missing pcre2/lzma/zlib/liburing/jemalloc")
    endif()
  endif()
endif()

# ---------------------------------------------------------------------------
# pi-cpp libraries. Dependency direction:
#   runtime -> session -> agent -> ai
#   tools -> agent
# ---------------------------------------------------------------------------

# Optional zstd support (Codex SSE request compression; falls back to raw JSON)
find_path(PI_ZSTD_INCLUDE_DIR NAMES zstd.h)
find_library(PI_ZSTD_LIBRARY NAMES zstd)
if(PI_ZSTD_INCLUDE_DIR AND PI_ZSTD_LIBRARY)
  set(PI_CPP_HAS_ZSTD ON)
endif()

add_library(pi-cpp-ai STATIC
  src/ai/src/json.cpp
  src/ai/src/sse.cpp
  src/ai/src/http.cpp
  src/ai/src/schema_resolver.cpp
  src/ai/src/types.cpp
  src/ai/src/adapter.cpp
  src/ai/src/constrained_sampling.cpp
  src/ai/src/openai_completions.cpp
  src/ai/src/anthropic_messages.cpp
  src/ai/src/google.cpp
  src/ai/src/google_interactions.cpp
  src/ai/src/google_vertex_auth.cpp
  src/ai/src/openai_responses.cpp
  src/ai/src/sha256.cpp
  src/ai/src/cloudflare.cpp
  src/ai/src/azure.cpp
  src/ai/src/oauth.cpp
  src/ai/src/image.cpp
  src/ai/src/tool_schema.cpp
  src/ai/src/strict_tool_rejections.cpp
  src/ai/src/retry.cpp
  src/ai/src/overflow.cpp
  src/ai/src/aws_auth.cpp
  src/ai/src/config_value.cpp
  src/ai/src/p256.cpp
  src/ai/src/mistral.cpp
  src/ai/src/pi_messages.cpp
  src/ai/src/image_generation.cpp
  src/ai/src/classifier.cpp
  src/ai/src/llama_cpp.cpp
  src/ai/src/bedrock.cpp
  src/ai/src/stream_client.cpp
  src/ai/src/websocket.cpp
  src/ai/src/zstd.cpp
  src/ai/src/identity.cpp
)
target_include_directories(pi-cpp-ai PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/ai/include)
find_package(OpenSSL QUIET)
target_link_libraries(pi-cpp-ai
  PUBLIC pi_simdjson pi_asio reproc reproc++ CURL::libcurl Threads::Threads
)
if(OpenSSL_FOUND)
  target_compile_definitions(pi-cpp-ai PRIVATE PI_CPP_HAS_OPENSSL=1)
  target_link_libraries(pi-cpp-ai PRIVATE OpenSSL::Crypto)
endif()
if(PI_CPP_HAS_ZSTD)
  target_compile_definitions(pi-cpp-ai PRIVATE PI_CPP_HAS_ZSTD=1)
  target_include_directories(pi-cpp-ai PRIVATE ${PI_ZSTD_INCLUDE_DIR})
  target_link_libraries(pi-cpp-ai PUBLIC ${PI_ZSTD_LIBRARY})
endif()
find_package(PNG QUIET)
if(PNG_FOUND)
  target_compile_definitions(pi-cpp-ai PRIVATE PI_CPP_HAS_LIBPNG=1)
  target_link_libraries(pi-cpp-ai PUBLIC PNG::PNG)
endif()
find_package(JPEG QUIET)
if(JPEG_FOUND)
  target_compile_definitions(pi-cpp-ai PRIVATE PI_CPP_HAS_LIBJPEG=1)
  target_link_libraries(pi-cpp-ai PUBLIC JPEG::JPEG)
endif()
find_path(PI_WEBP_INCLUDE_DIR webp/decode.h)
find_library(PI_WEBP_LIBRARY NAMES webp)
if(PI_WEBP_INCLUDE_DIR AND PI_WEBP_LIBRARY)
  target_compile_definitions(pi-cpp-ai PRIVATE PI_CPP_HAS_LIBWEBP=1)
  target_include_directories(pi-cpp-ai PRIVATE ${PI_WEBP_INCLUDE_DIR})
  target_link_libraries(pi-cpp-ai PUBLIC ${PI_WEBP_LIBRARY})
endif()

# Generate the embedded Node compatibility table header from resources.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/resources/pi_ext_js/unsupported.js" PI_UNSUPPORTED_JS)
file(WRITE "${CMAKE_BINARY_DIR}/pi_ext_unsupported_js.hpp"
  "// Generated from resources/pi_ext_js/unsupported.js\n#pragma once\nstatic const char* const kUnsupportedTableJs = R\"PIJS(\n${PI_UNSUPPORTED_JS}\n)PIJS\";\n")

# Embed vendored Node compatibility JS libraries (original punycode/minimatch
# and their runtime dependencies) into the binary so installed pi-cpp does not
# depend on third_party paths or network access at runtime.
set(PI_NODE_JS_FILES
  "node:internal/nodejs/punycode/punycode.js|third_party/node-js/punycode/punycode.js"
  "node:internal/nodejs/minimatch/index.min.js|third_party/node-js/minimatch/dist/commonjs/index.min.js"
  "node:internal/nodejs/minimatch/escape.js|third_party/node-js/minimatch/dist/commonjs/escape.js"
  "node:internal/nodejs/minimatch/unescape.js|third_party/node-js/minimatch/dist/commonjs/unescape.js"
  "node:internal/nodejs/minimatch/assert-valid-pattern.js|third_party/node-js/minimatch/dist/commonjs/assert-valid-pattern.js"
  "node:internal/nodejs/brace-expansion/dist/commonjs/index.js|third_party/node-js/brace-expansion/dist/commonjs/index.js"
  "node:internal/nodejs/balanced-match/dist/commonjs/index.js|third_party/node-js/balanced-match/dist/commonjs/index.js"
  "node:internal/nodejs/nonrecursive-glob-match/dist/commonjs/index.min.js|third_party/node-js/nonrecursive-glob-match/dist/commonjs/index.min.js"
)
file(WRITE "${CMAKE_BINARY_DIR}/pi_ext_node_vendor_js.hpp"
  "// Generated from third_party/node-js\n#pragma once\n#include <cstddef>\nnamespace pi::runtime::detail {\nstruct EmbeddedNodeJsFile { const char* key; const char* source; };\nstatic const EmbeddedNodeJsFile kEmbeddedNodeJsFiles[] = {\n")
foreach(PI_NODE_VENDOR_ENTRY IN LISTS PI_NODE_JS_FILES)
  string(REPLACE "|" ";" PI_NODE_VENDOR_PARTS "${PI_NODE_VENDOR_ENTRY}")
  list(GET PI_NODE_VENDOR_PARTS 0 PI_NODE_VENDOR_KEY)
  list(GET PI_NODE_VENDOR_PARTS 1 PI_NODE_VENDOR_REL)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${PI_NODE_VENDOR_REL}" PI_NODE_VENDOR_SOURCE)
  file(APPEND "${CMAKE_BINARY_DIR}/pi_ext_node_vendor_js.hpp"
    "  {\"${PI_NODE_VENDOR_KEY}\", R\"PI_NODE_JS(\n${PI_NODE_VENDOR_SOURCE}\n)PI_NODE_JS\"},\n")
endforeach()
file(APPEND "${CMAKE_BINARY_DIR}/pi_ext_node_vendor_js.hpp"
  "};\nstatic constexpr size_t kEmbeddedNodeJsFileCount = sizeof(kEmbeddedNodeJsFiles) / sizeof(kEmbeddedNodeJsFiles[0]);\n}  // namespace pi::runtime::detail\n")

# Embedded JavaScript runtime layer (QuickJS RAII wrapper, used by pi-agent
# extension host; M0 of docs/plan-quickjs-extensions.md).
add_library(pi-cpp-js STATIC
  src/runtime/src/js/js_runtime.cpp
  src/runtime/src/js/js_ts_transpile.cpp
  src/runtime/src/js/js_loop.cpp
  src/runtime/src/js/js_module.cpp
)
target_include_directories(pi-cpp-js PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/src/js)
target_link_libraries(pi-cpp-js PUBLIC pi-cpp-ai qjs pi-ts-strip)

# P0-1 skeletons. They expose the layer boundary; implementations land in
# later Phase 0 / Phase 1 items (P0-3..P0-5, session).
add_library(pi-cpp-agent STATIC
  src/agent/src/cancel.cpp
  src/agent/src/types.cpp
  src/agent/src/nested_tool_calls.cpp
  src/agent/src/agent.cpp
)
target_include_directories(pi-cpp-agent PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/agent/include)
target_link_libraries(pi-cpp-agent PUBLIC pi-cpp-ai)

add_library(pi-cpp-tools STATIC
  src/tools/src/truncate.cpp
  src/tools/src/path_utils.cpp
  src/tools/src/read.cpp
  src/tools/src/write.cpp
  src/tools/src/edit.cpp
  src/tools/src/bash.cpp
  src/tools/src/bash_command.cpp
  src/tools/src/search.cpp
)
target_include_directories(pi-cpp-tools PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/tools/include)
target_link_libraries(pi-cpp-tools PUBLIC pi-cpp-agent reproc reproc++)

add_library(pi-cpp-session STATIC
  src/session/src/session.cpp
  src/session/src/usage_totals.cpp
  src/session/src/compaction.cpp
  src/session/src/skills.cpp
  src/session/src/prompt_templates.cpp
  src/session/src/prompt_history.cpp
)
target_include_directories(pi-cpp-session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/session/include)
target_link_libraries(pi-cpp-session PUBLIC pi-cpp-agent)

# ---------------------------------------------------------------------------
# TUI (Phase 5) - FTXUI fetched via FetchContent; built only when enabled
# ---------------------------------------------------------------------------
option(PI_CPP_ENABLE_TUI "Enable FTXUI sources for the interactive TUI" ON)
if(PI_CPP_ENABLE_TUI)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ftxui.cmake)
else()
  set(PI_CPP_HAVE_FTXUI FALSE)
endif()

add_library(pi-cpp-runtime STATIC
  src/runtime/src/auth.cpp
  src/runtime/src/oauth_flows.cpp
  src/runtime/src/auth_cli.cpp
  src/runtime/src/clipboard.cpp
  src/runtime/src/config_cli.cpp
  src/runtime/src/zip_writer.cpp
  src/runtime/src/config.cpp
  src/runtime/src/builtin_catalog.cpp
  src/runtime/src/model_refresh.cpp
  src/runtime/src/pi_ext/pi_ext_host.cpp
  src/runtime/src/pi_ext/pi_ext_sqlite.cpp
  src/runtime/src/pi_ext/pi_ext_codemode_worker.cpp
  src/runtime/src/pi_ext/node_backend.cpp
  src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp
  src/runtime/src/mcp.cpp
  src/runtime/src/mcp_oauth.cpp
  src/runtime/src/mcp_cli.cpp
  src/runtime/src/ecosystem_cli.cpp
  src/runtime/src/packages.cpp
  src/runtime/src/packages_manager.cpp
  src/runtime/src/packages_cli.cpp
  src/runtime/src/prompt_history_store.cpp
  src/runtime/src/media_tools.cpp
  src/runtime/src/file_args.cpp
  src/runtime/src/session_resolve.cpp
  src/runtime/src/keybindings.cpp
  src/runtime/src/tool_search.cpp
  src/runtime/src/trust.cpp
  src/runtime/src/stdio_json.cpp
  src/runtime/src/rpc.cpp
  src/runtime/src/tui.cpp
)
target_include_directories(pi-cpp-runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/src ${CMAKE_BINARY_DIR})
target_link_libraries(pi-cpp-runtime PUBLIC pi-cpp-session pi-cpp-tools pi-cpp-js pi-cpp-ai)
target_link_libraries(pi-cpp-runtime PRIVATE pi_sqlite3)
if(PI_CPP_HAVE_FTXUI)
  target_compile_definitions(pi-cpp-runtime PRIVATE PI_CPP_HAVE_FTXUI=1)
  target_link_libraries(pi-cpp-runtime PRIVATE ftxui::component ftxui::dom ftxui::screen)
endif()
if(ZLIB_FOUND)
  target_link_libraries(pi-cpp-runtime PRIVATE ZLIB::ZLIB)
  target_compile_definitions(pi-cpp-runtime PRIVATE PI_CPP_HAS_ZLIB=1)
endif()
if(OpenSSL_FOUND)
  target_link_libraries(pi-cpp-runtime PRIVATE OpenSSL::Crypto OpenSSL::SSL)
  target_compile_definitions(pi-cpp-runtime PRIVATE PI_CPP_HAS_OPENSSL=1 PI_CPP_HAS_OPENSSL_SSL=1)
endif()

add_executable(pi-cpp src/runtime/src/main.cpp)
target_link_libraries(pi-cpp PRIVATE pi-cpp-runtime)
if(PI_CPP_HAVE_NATIVE_SEARCH)
  add_dependencies(pi-cpp mtgrep fnd)
endif()
add_custom_command(TARGET pi-cpp POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:pi-cpp> ${CMAKE_BINARY_DIR}/pi-cpp-runtime
  COMMENT "Copying pi-cpp binary to pi-cpp-runtime alias"
)
install(TARGETS pi-cpp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(PROGRAMS scripts/install.sh DESTINATION ${CMAKE_INSTALL_DATADIR}/pi-cpp)
set(PI_CPP_LICENSE_DIR ${CMAKE_INSTALL_DATADIR}/doc/pi-cpp/licenses)
install(FILES third_party/mtgrep/LICENSE DESTINATION ${PI_CPP_LICENSE_DIR} RENAME mtgrep-LICENSE)
install(FILES third_party/fnd/LICENSE DESTINATION ${PI_CPP_LICENSE_DIR} RENAME fnd-LICENSE)
install(FILES third_party/reproc/LICENSE DESTINATION ${PI_CPP_LICENSE_DIR} RENAME reproc-LICENSE)
install(FILES third_party/node-js/punycode/LICENSE-MIT.txt DESTINATION ${PI_CPP_LICENSE_DIR} RENAME node-punycode-LICENSE-MIT.txt)
install(FILES third_party/node-js/minimatch/LICENSE.md DESTINATION ${PI_CPP_LICENSE_DIR} RENAME node-minimatch-LICENSE.md)
install(FILES third_party/node-js/balanced-match/LICENSE.md DESTINATION ${PI_CPP_LICENSE_DIR} RENAME node-balanced-match-LICENSE.md)
install(FILES third_party/node-js/brace-expansion/LICENSE DESTINATION ${PI_CPP_LICENSE_DIR} RENAME node-brace-expansion-LICENSE)
install(FILES third_party/node-js/nonrecursive-glob-match/LICENSE.md DESTINATION ${PI_CPP_LICENSE_DIR} RENAME node-nonrecursive-glob-match-LICENSE.md)
install(FILES "${pi_simdjson_external_SOURCE_DIR}/LICENSE" DESTINATION ${PI_CPP_LICENSE_DIR} RENAME simdjson-LICENSE)
install(FILES "${pi_simdjson_external_SOURCE_DIR}/LICENSE-MIT" DESTINATION ${PI_CPP_LICENSE_DIR} RENAME simdjson-LICENSE-MIT)
install(FILES "${pi_asio_external_SOURCE_DIR}/COPYING" DESTINATION ${PI_CPP_LICENSE_DIR} RENAME asio-COPYING)
install(FILES "${pi_asio_external_SOURCE_DIR}/LICENSE_1_0.txt" DESTINATION ${PI_CPP_LICENSE_DIR} RENAME asio-LICENSE_1_0.txt)
install(FILES "${pi_ftxui_external_SOURCE_DIR}/LICENSE" DESTINATION ${PI_CPP_LICENSE_DIR} RENAME ftxui-LICENSE)
install(FILES "${pi_quickjs_external_SOURCE_DIR}/LICENSE" DESTINATION ${PI_CPP_LICENSE_DIR} RENAME quickjs-ng-LICENSE)
install(FILES resources/pi_ext_js/LICENSES.md DESTINATION ${PI_CPP_LICENSE_DIR})
install(FILES resources/sqlite3-NOTICE.txt DESTINATION ${PI_CPP_LICENSE_DIR} RENAME sqlite3-NOTICE.txt)


foreach(target pi-cpp-ai pi-cpp-js pi-ts-strip pi-cpp-agent pi-cpp-tools pi-cpp-session pi-cpp-runtime)
  target_compile_options(${target} PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
  )
endforeach()
target_compile_options(pi-cpp PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
  $<$<CXX_COMPILER_ID:MSVC>:/W4>
)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(PI_CPP_BUILD_TESTS)
  enable_testing()

  add_executable(pi-cpp-test-sse tests/test_sse.cpp)
  target_link_libraries(pi-cpp-test-sse PRIVATE pi-cpp-ai)
  add_test(NAME sse COMMAND pi-cpp-test-sse)

  add_executable(pi-cpp-test-js-module tests/test_js_module.cpp)
  target_link_libraries(pi-cpp-test-js-module PRIVATE pi-cpp-js)
  add_test(NAME js_module COMMAND pi-cpp-test-js-module)

  add_executable(pi-cpp-test-js-loop tests/test_js_loop.cpp)
  target_link_libraries(pi-cpp-test-js-loop PRIVATE pi-cpp-js)
  add_test(NAME js_loop COMMAND pi-cpp-test-js-loop)

  add_executable(pi-cpp-test-ts-strip tests/test_ts_strip.cpp)
  target_link_libraries(pi-cpp-test-ts-strip PRIVATE pi-ts-strip)
  add_test(NAME ts_strip COMMAND pi-cpp-test-ts-strip
               ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ts-strip
               ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ts-strip-codegen)

  add_executable(pi-cpp-test-keybindings tests/test_keybindings.cpp)
  target_include_directories(pi-cpp-test-keybindings PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/src)
  target_link_libraries(pi-cpp-test-keybindings PRIVATE pi-cpp-runtime)
  add_test(NAME keybindings COMMAND pi-cpp-test-keybindings)

  add_executable(pi-cpp-test-pi-ext tests/test_pi_ext_host.cpp)
  target_include_directories(pi-cpp-test-pi-ext PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/src)
  target_link_libraries(pi-cpp-test-pi-ext PRIVATE pi-cpp-runtime)
  add_test(NAME pi_ext COMMAND pi-cpp-test-pi-ext ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/node-compat)

  add_executable(pi-cpp-test-js tests/test_js_runtime.cpp)
  target_link_libraries(pi-cpp-test-js PRIVATE pi-cpp-js)
  add_test(NAME js_runtime COMMAND pi-cpp-test-js)

  add_executable(pi-cpp-test-core tests/test_core.cpp)
  target_link_libraries(pi-cpp-test-core PRIVATE pi-cpp-ai pi-cpp-agent pi-cpp-tools pi-cpp-session pi-cpp-runtime pi_asio)
  add_test(NAME core COMMAND pi-cpp-test-core)

  add_executable(pi-cpp-test-ai-client tests/test_ai_client.cpp)
  target_link_libraries(pi-cpp-test-ai-client PRIVATE pi-cpp-ai)

  add_executable(pi-cpp-test-agent tests/test_agent.cpp)
  target_link_libraries(pi-cpp-test-agent PRIVATE pi-cpp-agent)
  add_test(NAME agent COMMAND pi-cpp-test-agent)

  add_executable(pi-cpp-test-agent-http tests/test_agent_http.cpp)
  target_link_libraries(pi-cpp-test-agent-http PRIVATE pi-cpp-agent)

  add_executable(pi-cpp-test-tools tests/test_tools.cpp)
  target_link_libraries(pi-cpp-test-tools PRIVATE pi-cpp-tools)
  if(PI_CPP_HAVE_NATIVE_SEARCH)
    add_dependencies(pi-cpp-test-tools mtgrep fnd)
  endif()
  add_test(NAME tools COMMAND pi-cpp-test-tools)

  add_executable(pi-cpp-test-session tests/test_session.cpp)
  target_link_libraries(pi-cpp-test-session PRIVATE pi-cpp-session)
  add_test(NAME session COMMAND pi-cpp-test-session)

  set_tests_properties(sse js_module js_loop ts_strip keybindings js_runtime agent session core
    PROPERTIES LABELS "portable")

  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME ai_mock_sse
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mock_http_test.py
              $<TARGET_FILE:pi-cpp-test-ai-client>
              $<TARGET_FILE:pi-cpp-test-agent-http>)
    set_tests_properties(ai_mock_sse PROPERTIES LABELS "portable")
    add_test(NAME rpc
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/rpc_test.py
              $<TARGET_FILE:pi-cpp>)
    add_test(NAME rpc_conformance
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/rpc_conformance.py
              --binary $<TARGET_FILE:pi-cpp>)
    # Upstream pi RPC parity gate. Runs against the recorded upstream baseline so
    # it needs no network and no upstream `pi` executable.
    add_test(NAME rpc_upstream_parity
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/compare_rpc.py
              --baseline ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/rpc-baseline/default.json
              --pi-cpp-bin $<TARGET_FILE:pi-cpp>)
    set_tests_properties(rpc_upstream_parity PROPERTIES LABELS "portable")
  else()
    message(WARNING "Python3 not found; skipping mock SSE integration test")
  endif()
endif()

# ---------------------------------------------------------------------------
# Packaging (deb/rpm on Linux, tar.gz elsewhere)
# ---------------------------------------------------------------------------
set(CPACK_PACKAGE_NAME "pi-cpp")
set(CPACK_PACKAGE_VENDOR "yincolor")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "C++17 reimplementation of the pi coding agent")
set(CPACK_PACKAGE_DESCRIPTION "pi-cpp is a C++17 reimplementation of the pi coding agent with provider adapters, agent runtime, session storage, QuickJS extension host and MCP support.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/yincolor/pi-cpp")
set(CPACK_PACKAGE_CONTACT "yincolor <yincolor@users.noreply.github.com>")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_EXECUTABLES "pi-cpp;pi-cpp")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(CPACK_GENERATOR "DEB;RPM")
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
  set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "ca-certificates")
  set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
  set(CPACK_RPM_PACKAGE_SUMMARY "${CPACK_PACKAGE_DESCRIPTION_SUMMARY}")
  set(CPACK_RPM_PACKAGE_DESCRIPTION "${CPACK_PACKAGE_DESCRIPTION}")
  set(CPACK_RPM_PACKAGE_LICENSE "AGPL-3.0-or-later AND MIT")
  set(CPACK_RPM_PACKAGE_GROUP "Applications/System")
  set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
  set(CPACK_RPM_PACKAGE_AUTOREQ ON)
  set(CPACK_RPM_PACKAGE_AUTOPROV ON)
else()
  set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
