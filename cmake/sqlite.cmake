# Fetch the official SQLite amalgamation (public domain) for durable storage.
#
# Pinned to SQLite 3.50.4 (amalgamation 3500400). Fetched by CMake FetchContent
# at configure time and cached under build/_deps; offline builds can reuse the
# cache with -DFETCHCONTENT_FULLY_DISCONNECTED=ON.
include(FetchContent)

set(_pi_sqlite_url
  "https://sqlite.org/2025/sqlite-amalgamation-3500400.zip"
)
set(_pi_sqlite_sha256
  "1d3049dd0f830a025a53105fc79fd2ab9431aea99e137809d064d8ee8356b032"
)

set(_pi_sqlite_timestamp_args "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24")
  set(_pi_sqlite_timestamp_args DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

if(POLICY CMP0169)
  cmake_policy(PUSH)
  cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Declare(pi_sqlite_external
  URL ${_pi_sqlite_url}
  URL_HASH SHA256=${_pi_sqlite_sha256}
  ${_pi_sqlite_timestamp_args}
)
FetchContent_GetProperties(pi_sqlite_external)
if(NOT pi_sqlite_external_POPULATED)
  FetchContent_Populate(pi_sqlite_external)
endif()
if(POLICY CMP0169)
  cmake_policy(POP)
endif()

add_library(pi_sqlite3 STATIC "${pi_sqlite_external_SOURCE_DIR}/sqlite3.c")
target_include_directories(pi_sqlite3 PUBLIC "${pi_sqlite_external_SOURCE_DIR}")
target_compile_definitions(pi_sqlite3 PUBLIC
  SQLITE_THREADSAFE=1
  SQLITE_OMIT_LOAD_EXTENSION=1
  SQLITE_DQS=0
  SQLITE_DEFAULT_FOREIGN_KEYS=1
  SQLITE_OMIT_DEPRECATED=1
)
if(MSVC)
  target_compile_options(pi_sqlite3 PRIVATE /w)
else()
  target_compile_options(pi_sqlite3 PRIVATE -w)
endif()
target_link_libraries(pi_sqlite3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
