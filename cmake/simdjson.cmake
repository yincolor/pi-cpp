# Fetch simdjson single-header sources instead of vendoring the full repository.
#
# Pinned to simdjson v5.5.0. The tarball is fetched by CMake FetchContent at
# configure time and cached under build/_deps. Offline builds can reuse the
# populated source directory with -DFETCHCONTENT_FULLY_DISCONNECTED=ON.
include(FetchContent)

set(_pi_simdjson_url
  "https://codeload.github.com/simdjson/simdjson/tar.gz/refs/tags/v5.5.0"
)
set(_pi_simdjson_sha256
  "303efabe8349b54ff0cb01e2b90d95a5df818680aaa203961d71b0d99a4673ea"
)

set(_pi_simdjson_timestamp_args "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24")
  set(_pi_simdjson_timestamp_args DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

if(POLICY CMP0169)
  cmake_policy(PUSH)
  cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Declare(pi_simdjson_external
  URL ${_pi_simdjson_url}
  URL_HASH SHA256=${_pi_simdjson_sha256}
  ${_pi_simdjson_timestamp_args}
)
FetchContent_GetProperties(pi_simdjson_external)
if(NOT pi_simdjson_external_POPULATED)
  FetchContent_Populate(pi_simdjson_external)
endif()
if(POLICY CMP0169)
  cmake_policy(POP)
endif()

add_library(pi_simdjson STATIC
  "${pi_simdjson_external_SOURCE_DIR}/singleheader/simdjson.cpp"
)
target_include_directories(pi_simdjson SYSTEM PUBLIC
  "${pi_simdjson_external_SOURCE_DIR}/singleheader"
)
target_compile_options(pi_simdjson PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-w>
  $<$<CXX_COMPILER_ID:MSVC>:/w>
)
