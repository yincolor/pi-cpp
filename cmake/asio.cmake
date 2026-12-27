# Fetch standalone Asio (header-only include tree + src/asio.cpp).
#
# Pinned to asio-1-39-0 (1.39.0). Fetched by CMake FetchContent at configure
# time and cached under build/_deps; offline builds can reuse the cache with
# -DFETCHCONTENT_FULLY_DISCONNECTED=ON.
include(FetchContent)

set(_pi_asio_url
  "https://codeload.github.com/chriskohlhoff/asio/tar.gz/refs/tags/asio-1-39-0"
)
set(_pi_asio_sha256
  "cc27087fad4b6d85c6b8e4c896c57144b417cfc5a5eab9e204565f51adaec1de"
)

set(_pi_asio_timestamp_args "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24")
  set(_pi_asio_timestamp_args DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

if(POLICY CMP0169)
  cmake_policy(PUSH)
  cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Declare(pi_asio_external
  URL ${_pi_asio_url}
  URL_HASH SHA256=${_pi_asio_sha256}
  ${_pi_asio_timestamp_args}
)
FetchContent_GetProperties(pi_asio_external)
if(NOT pi_asio_external_POPULATED)
  FetchContent_Populate(pi_asio_external)
endif()
if(POLICY CMP0169)
  cmake_policy(POP)
endif()

add_library(pi_asio STATIC
  "${pi_asio_external_SOURCE_DIR}/src/asio.cpp"
)
target_include_directories(pi_asio PUBLIC
  "${pi_asio_external_SOURCE_DIR}/include"
)
target_compile_definitions(pi_asio PUBLIC
  ASIO_STANDALONE
  ASIO_NO_DEPRECATED
  ASIO_SEPARATE_COMPILATION
)
target_link_libraries(pi_asio PUBLIC Threads::Threads)
target_compile_options(pi_asio PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-w>
  $<$<CXX_COMPILER_ID:MSVC>:/w>
)
