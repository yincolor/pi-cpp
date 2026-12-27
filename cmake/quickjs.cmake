# Fetch upstream quickjs-ng (unpatched) for the embedded extension runtime.
#
# Pinned to quickjs-ng v0.16.2. Fetched by CMake FetchContent at configure time
# and cached under build/_deps; offline builds can reuse the cache with
# -DFETCHCONTENT_FULLY_DISCONNECTED=ON. Upstream ships its own CMakeLists.txt,
# so it is added as an EXCLUDE_FROM_ALL subdirectory building the static `qjs`
# target (CLI/examples/install rules disabled).
include(FetchContent)

set(_pi_quickjs_url
  "https://codeload.github.com/quickjs-ng/quickjs/tar.gz/refs/tags/v0.16.2"
)
set(_pi_quickjs_sha256
  "97c80625b26775a4c7ca618c004d4ea24cf99cbf867e4eba78bd927a8b23d106"
)

set(_pi_quickjs_timestamp_args "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24")
  set(_pi_quickjs_timestamp_args DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

if(POLICY CMP0169)
  cmake_policy(PUSH)
  cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Declare(pi_quickjs_external
  URL ${_pi_quickjs_url}
  URL_HASH SHA256=${_pi_quickjs_sha256}
  ${_pi_quickjs_timestamp_args}
)
FetchContent_GetProperties(pi_quickjs_external)
if(NOT pi_quickjs_external_POPULATED)
  FetchContent_Populate(pi_quickjs_external)
endif()
if(POLICY CMP0169)
  cmake_policy(POP)
endif()

set(QJS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_WERROR OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_CLI_STATIC OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_LIBC OFF CACHE BOOL "" FORCE)
add_subdirectory(
  "${pi_quickjs_external_SOURCE_DIR}"
  "${pi_quickjs_external_BINARY_DIR}"
  EXCLUDE_FROM_ALL
)
