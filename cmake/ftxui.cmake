# Fetch FTXUI 7.0.3 for the interactive TUI.
#
# FTXUI is compiled as a subdirectory (EXCLUDE_FROM_ALL avoids examples/tests).
# pi-cpp carries a small overlay for Kitty/iTerm2 raw escape slots, bracketed
# paste, and Enter/Ctrl+J + Shift+Enter handling; the overlay files are copied
# over the fetched tree after extraction so no external patch/git tool is
# required at configure time.
include(FetchContent)

set(_pi_ftxui_url
  "https://codeload.github.com/ArthurSonzogni/FTXUI/tar.gz/refs/tags/v7.0.3"
)
set(_pi_ftxui_sha256
  "e7c62ffe19009759821b4f0f8df7f2a6fb83784c3a9f1477d81f56d3ee723c88"
)

set(_pi_ftxui_timestamp_args "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24")
  set(_pi_ftxui_timestamp_args DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

if(POLICY CMP0169)
  cmake_policy(PUSH)
  cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Declare(pi_ftxui_external
  URL ${_pi_ftxui_url}
  URL_HASH SHA256=${_pi_ftxui_sha256}
  ${_pi_ftxui_timestamp_args}
)
FetchContent_GetProperties(pi_ftxui_external)
if(NOT pi_ftxui_external_POPULATED)
  FetchContent_Populate(pi_ftxui_external)
endif()
if(POLICY CMP0169)
  cmake_policy(POP)
endif()

set(_pi_ftxui_overlay_files
  "include/ftxui/screen/screen.hpp"
  "src/ftxui/screen/screen.cpp"
  "src/ftxui/component/app.cpp"
  "src/ftxui/component/terminal_input_parser.cpp"
  "src/ftxui/component/terminal_input_parser.hpp"
)
foreach(_pi_ftxui_rel IN LISTS _pi_ftxui_overlay_files)
  configure_file(
    "${CMAKE_CURRENT_LIST_DIR}/patches/ftxui/${_pi_ftxui_rel}"
    "${pi_ftxui_external_SOURCE_DIR}/${_pi_ftxui_rel}"
    COPYONLY
  )
endforeach()

set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(
  "${pi_ftxui_external_SOURCE_DIR}"
  "${pi_ftxui_external_BINARY_DIR}"
  EXCLUDE_FROM_ALL
)
if(MSVC)
  foreach(_pi_ftxui_target ftxui-component ftxui-dom ftxui-screen)
    if(TARGET ${_pi_ftxui_target})
      target_compile_options(${_pi_ftxui_target} PRIVATE /wd4005)
    endif()
  endforeach()
endif()
set(PI_CPP_HAVE_FTXUI TRUE)
message(STATUS "FTXUI TUI sources enabled (Phase 5)")
